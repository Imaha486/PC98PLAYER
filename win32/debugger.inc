// -----------------------------------------------------------------------------
//  debugger.inc  --  デバッガ（main.cpp から #include する）
//
//  INI の Debugger=1、または F11 の画面の「その他」→「G: デバッガ」で開く別ウインドウ。
//  ・左: 逆アセンブル。● = ブレークポイント、▶ = 今の CS:IP（止めているとき）。
//        クリックで選ぶ、ダブルクリックで書き換え（アセンブリの命令、または 16 進の機械語）。
//        命令が元より短くなったときは、残りを NOP（90h）で埋める。
//  ・右: レジスタ（ダブルクリックで値を書き換え。フラグは文字をクリックで反転）とスタック。
//  ・F5 実行 / F6 停止 / F7 ステップ / F8 ステップオーバー / F4 カーソルまで実行 / F2 ブレークポイント
//  ・デバッガの窓を閉じている間は、CPU は止める場所を確かめない（速さに影響しない）。
// -----------------------------------------------------------------------------

namespace dbgui {

static double s_k = 1.0;
static int S(int v) { return (int)(v * s_k + 0.5); }
static HWND s_wnd = nullptr, s_asm = nullptr, s_reg = nullptr, s_addr = nullptr, s_status = nullptr, s_edit = nullptr, s_follow = nullptr;
static HFONT s_font = nullptr, s_ui = nullptr;
static int s_cw = 8, s_ch = 16;
static WNDPROC s_edit_proc = nullptr, s_addr_proc = nullptr;
enum { ID_RUN = 201, ID_PAUSE, ID_STEP, ID_OVER, ID_CURSOR, ID_BP, ID_MEM, ID_GO, ID_FOLLOW, ID_TIMER = 2 };

// 逆アセンブルの表示
static uint16_t s_seg = 0;          // 表示しているセグメント（表示用の値）
static uint32_t s_base = 0;         // そのベース（線形アドレス）
static bool s_code32 = false;       // 32 ビットのコードとして読む
static uint32_t s_top = 0;          // 先頭の行のオフセット
static uint32_t s_sel = 0;          // 選んでいる行のオフセット
static std::vector<uint32_t> s_lines;   // 見えている行のオフセット（当たり判定）
// 書き換え中
static int s_edit_kind = 0;         // 0 = なし, 1 = 命令, 2 = レジスタ
static uint32_t s_edit_off = 0;
static int s_edit_reg = -1;
// レジスタ
static Cpu s_prev_cpu = {};         // 前に止めたときの値（変わったものを赤く）
static bool s_was_paused = false;
static std::wstring s_msg;          // 状態の表示に添える一言

static Machine* mach() { return (g_p && g_p->m) ? g_p->m : nullptr; }
static uint32_t ipmask() { return s_code32 ? 0xFFFFFFFFu : 0xFFFFu; }
static uint32_t lin_of(uint32_t off) { return s_base + off; }
static bool view_is_cs() { Machine* m = mach(); return m && s_seg == m->cpu.sr[CS_]; }

static void dis_at(uint32_t off, Disasm86* d) {
    Machine* m = mach(); uint8_t b[16] = {};
    if (m) dbgr_read(m, lin_of(off), b, 16);
    disasm86(b, 16, s_code32, off, d);
}
static int asm_rows() { RECT r; GetClientRect(s_asm, &r); return std::max(1, (int)(r.bottom / s_ch)); }

// 1 行前（可変長なので、1〜15 バイト前から読んでちょうど今の行に着く所を探す）
static uint32_t prev_line(uint32_t off) {
    for (int k = 1; k <= 15; k++) {
        uint32_t c = (off - (uint32_t)k) & ipmask();
        Disasm86 d; dis_at(c, &d);
        if (d.len == k) return c;
    }
    return (off - 1) & ipmask();
}
static void set_view(uint16_t seg, uint32_t base, bool c32, uint32_t off) {
    s_seg = seg; s_base = base; s_code32 = c32;
    // 少し上の行から見せる
    uint32_t t = off;
    for (int i = 0; i < 4; i++) t = prev_line(t);
    s_top = t; s_sel = off;
    if (s_asm) InvalidateRect(s_asm, nullptr, FALSE);
}
// CS:IP が見えていなければ、そこへ移る
static void follow_ip(bool force) {
    Machine* m = mach(); if (!m) return;
    uint16_t cs = m->cpu.sr[CS_];
    uint32_t base = dbgr_seg_base(m, CS_);
    bool c32 = dbgr_code32(m);
    uint32_t ip = m->cpu.ip;
    bool visible = false;
    if (!force && cs == s_seg && base == s_base) {
        uint32_t o = s_top; int rows = asm_rows();
        for (int i = 0; i < rows - 1; i++) { if (o == ip) { visible = true; break; } Disasm86 d; dis_at(o, &d); o = (o + (uint32_t)d.len) & ipmask(); }
    }
    if (visible) { s_sel = ip; InvalidateRect(s_asm, nullptr, FALSE); return; }
    set_view(cs, base, c32, ip);
}

static void set_status() {
    if (!s_status) return;
    Machine* m = mach();
    std::wstring t;
    if (!m) t = L"";
    else if (g_dbgr_paused) {
        wchar_t b[96]; swprintf(b, 96, L"停止中  %04X:%0*X", m->cpu.sr[CS_], dbgr_code32(m) ? 8 : 4, m->cpu.ip);
        t = b;
        if (m->cpu.halted) t += L"（HLT で割込み待ち）";
    } else t = L"実行中";
    wchar_t bb[48]; swprintf(bb, 48, L"　ブレークポイント %d 個", (int)dbgr_bp_list().size());
    t += bb;
    if (!s_msg.empty()) t += L"　" + s_msg;
    SetWindowTextW(s_status, t.c_str());
}
static void refresh_all() {
    if (!s_wnd) return;
    InvalidateRect(s_asm, nullptr, FALSE); InvalidateRect(s_reg, nullptr, FALSE); set_status();
}
// 止めたとき・ステップしたとき: 画面を描き直し、CS:IP へ移る
static void on_stopped() {
    if (g_p && g_p->m) { g_p->fb_h = video_render(g_p->m, g_p->fb); InvalidateRect(g_hwnd, nullptr, FALSE); }
    if (SendMessageW(s_follow, BM_GETCHECK, 0, 0) == BST_CHECKED) follow_ip(false);
    refresh_all();
    update_title();
}

// ---- 操作 -----------------------------------------------------------------------
static void do_run() { Machine* m = mach(); if (!m) return; s_msg.clear(); if (g_dbgr_paused) { memcpy(&s_prev_cpu, &m->cpu, sizeof(Cpu)); dbgr_resume(m); } refresh_all(); update_title(); }
static void do_pause() { if (!mach()) return; s_msg.clear(); dbgr_pause(); }
static void do_step(bool over) {
    Machine* m = mach(); if (!m) return;
    if (!g_dbgr_paused) { s_msg = L"先に止めてください（F6）"; set_status(); return; }
    s_msg.clear();
    memcpy(&s_prev_cpu, &m->cpu, sizeof(Cpu));
    if (over) dbgr_step_over(m); else dbgr_step_into(m);
    if (g_dbgr_paused) on_stopped(); else { refresh_all(); update_title(); }
}
static void do_cursor() {
    Machine* m = mach(); if (!m) return;
    if (!g_dbgr_paused) { s_msg = L"先に止めてください（F6）"; set_status(); return; }
    memcpy(&s_prev_cpu, &m->cpu, sizeof(Cpu));
    dbgr_run_to(m, lin_of(s_sel));
    refresh_all(); update_title();
}
static void do_bp() { dbgr_bp_toggle(lin_of(s_sel)); refresh_all(); }

// ---- 番地の入力（1234:5678 / 5678（今のセグメント）/ CS:IP / DS:SI などレジスタ名も可） ---------------------------
static bool parse_part(const std::wstring& s0, uint32_t* v, int* sreg) {
    std::wstring s; for (wchar_t c : s0) if (c != L' ') s += (wchar_t)towlower(c);
    if (s.empty()) return false;
    Machine* m = mach();
    static const wchar_t* const R16[8] = {L"ax", L"cx", L"dx", L"bx", L"sp", L"bp", L"si", L"di"};
    static const wchar_t* const SRN[6] = {L"es", L"cs", L"ss", L"ds", L"fs", L"gs"};
    if (m) {
        for (int i = 0; i < 8; i++) if (s == R16[i]) { *v = m->cpu.r[i] & 0xFFFF; return true; }
        for (int i = 0; i < 6; i++) if (s == SRN[i]) { *v = m->cpu.sr[i]; if (sreg) *sreg = i; return true; }
        if (s == L"ip" || s == L"eip") { *v = m->cpu.ip; return true; }
    }
    if (s.size() > 1 && s.back() == L'h') s.pop_back();
    if (s.empty() || s.size() > 8) return false;
    uint32_t r = 0;
    for (wchar_t c : s) {
        int d = (c >= L'0' && c <= L'9') ? c - L'0' : (c >= L'a' && c <= L'f') ? c - L'a' + 10 : -1;
        if (d < 0) return false;
        r = (r << 4) | (uint32_t)d;
    }
    *v = r; return true;
}
static void address_go() {
    wchar_t b[64] = L""; GetWindowTextW(s_addr, b, 64);
    std::wstring t = b;
    Machine* m = mach(); if (!m) return;
    size_t c = t.find(L':');
    uint32_t seg = s_seg, off = 0; int sreg = -1;
    bool ok;
    if (c != std::wstring::npos) ok = parse_part(t.substr(0, c), &seg, &sreg) && parse_part(t.substr(c + 1), &off, nullptr);
    else ok = parse_part(t, &off, nullptr);
    if (!ok) { s_msg = L"番地は 1234:5678 のように 16 進で（CS:IP などレジスタ名も可）"; set_status(); MessageBeep(MB_ICONWARNING); return; }
    uint32_t base; bool c32 = false;
    if (sreg >= 0) { base = dbgr_seg_base(m, sreg); c32 = sreg == CS_ && dbgr_code32(m); }
    else if (c == std::wstring::npos) { seg = s_seg; base = s_base; c32 = s_code32; }
    else { seg &= 0xFFFF; base = seg == m->cpu.sr[CS_] ? dbgr_seg_base(m, CS_) : seg << 4; c32 = seg == m->cpu.sr[CS_] && dbgr_code32(m); }
    set_view((uint16_t)seg, base, c32, off);
    s_msg.clear(); set_status();
    SetFocus(s_asm);
}

// ---- 書き換え（ダブルクリック） -------------------------------------------------------
static void edit_close() {
    if (!s_edit) return;
    HWND e = s_edit; int kind = s_edit_kind; s_edit = nullptr; s_edit_kind = 0;
    DestroyWindow(e);
    SetFocus(kind == 2 ? s_reg : s_asm);
}
static void apply_asm(const std::wstring& text) {
    Machine* m = mach(); if (!m) return;
    std::string s = U(text);
    uint8_t buf[32]; std::string err;
    int n = asm86(s, s_code32, s_edit_off, buf, 32, &err);
    if (n < 0) { s_msg = L"書けません: " + W(err); set_status(); MessageBeep(MB_ICONWARNING); return; }
    Disasm86 old; dis_at(s_edit_off, &old);
    // 16 進の機械語として打ったか（命令なら、元より短いぶんを NOP で埋める）
    bool raw = true; { std::string t; for (char ch : s) if (!isspace((unsigned char)ch) && ch != ',') t += ch; for (char ch : t) if (!isxdigit((unsigned char)ch)) raw = false; if (t.empty() || t.size() % 2) raw = false; }
    int total = n;
    if (!raw && n < old.len) { for (int i = n; i < old.len; i++) buf[i] = 0x90; total = old.len; }
    for (int i = 0; i < total; i++) dbgr_poke(m, lin_of(s_edit_off + (uint32_t)i), buf[i]);
    wchar_t b[128];
    if (!raw && n < old.len) swprintf(b, 128, L"%d バイト書きました（残りの %d バイトは NOP）", n, old.len - n);
    else if (n > old.len) swprintf(b, 128, L"%d バイト書きました（元の命令より %d バイト長く、次の命令にかかりました）", n, n - old.len);
    else swprintf(b, 128, L"%d バイト書きました", n);
    s_msg = b;
    // 次の行を選ぶ
    Disasm86 d; dis_at(s_edit_off, &d);
    s_sel = (s_edit_off + (uint32_t)d.len) & ipmask();
    refresh_all();
}
static void apply_reg(const std::wstring& text) {
    Machine* m = mach(); if (!m) return;
    uint32_t v;
    if (!parse_part(text, &v, nullptr)) { s_msg = L"値は 16 進で書きます"; set_status(); MessageBeep(MB_ICONWARNING); return; }
    int r = s_edit_reg;
    if (r >= 0 && r < 8) m->cpu.r[r] = v;
    else if (r >= 8 && r < 14) { m->cpu.sr[r - 8] = (uint16_t)v; if (r - 8 == CS_ && view_is_cs()) {} }
    else if (r == 14) m->cpu.ip = v & (dbgr_code32(m) ? 0xFFFFFFFFu : 0xFFFFu);
    else if (r == 15) m->cpu.fl = (m->cpu.fl & ~0x0FD5u) | (v & 0x0FD5u);
    s_msg.clear();
    if (r == 14 || r == 8 + CS_) follow_ip(false);
    refresh_all();
}
static LRESULT CALLBACK edit_sub(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        wchar_t b[256] = L""; GetWindowTextW(h, b, 256);
        int kind = s_edit_kind;
        edit_close();
        if (kind == 1) apply_asm(b); else if (kind == 2) apply_reg(b);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { edit_close(); return 0; }
    if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n' || wp == 27)) return 0;
    if (msg == WM_KILLFOCUS) { LRESULT r = CallWindowProcW(s_edit_proc, h, msg, wp, lp); PostMessageW(s_wnd, WM_APP + 1, 0, 0); return r; }
    return CallWindowProcW(s_edit_proc, h, msg, wp, lp);
}
static void edit_open(HWND parent, int x, int y, int w, const std::wstring& text, int kind) {
    edit_close();
    s_edit_kind = kind;
    s_edit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                             x, y, w, s_ch + S(4), parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(s_edit, WM_SETFONT, (WPARAM)s_font, TRUE);
    s_edit_proc = (WNDPROC)SetWindowLongPtrW(s_edit, GWLP_WNDPROC, (LONG_PTR)edit_sub);
    SetFocus(s_edit);
    SendMessageW(s_edit, EM_SETSEL, 0, -1);
}

// ---- 逆アセンブルの欄 ------------------------------------------------------------
//  列: [●▶] 1234:5678  バイト列（8 バイトまで）  命令
static const int COL_ADDR = 2;   // 番地の列（左の 2 文字は ● と ▶）
static int col_addr_w() { return s_code32 ? 13 : 9; }
static void paint_asm(HDC dc0, const RECT& rc) {
    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bm = CreateCompatibleBitmap(dc0, rc.right, rc.bottom);
    HGDIOBJ ob = SelectObject(dc, bm);
    const COLORREF BG = RGB(20, 22, 30);
    HBRUSH bg = CreateSolidBrush(BG); FillRect(dc, &rc, bg); DeleteObject(bg);
    SelectObject(dc, s_font);
    Machine* m = mach();
    s_lines.clear();
    if (m) {
        uint32_t cur_lin = dbgr_cs_lin(m);
        int rows = asm_rows();
        uint32_t off = s_top;
        int xb = (COL_ADDR + col_addr_w()) * s_cw, xt = xb + 18 * s_cw;
        for (int r = 0; r < rows; r++) {
            s_lines.push_back(off);
            Disasm86 d; dis_at(off, &d);
            int y = r * s_ch;
            uint32_t lin = lin_of(off);
            bool is_cur = g_dbgr_paused && lin == cur_lin;
            bool is_sel = off == s_sel;
            bool is_bp = dbgr_bp_has(lin);
            COLORREF bk = is_sel ? RGB(45, 75, 130) : is_cur ? RGB(90, 80, 20) : BG;
            if (is_sel && is_cur) bk = RGB(110, 100, 40);
            RECT lr = {0, y, rc.right, y + s_ch};
            HBRUSH lb = CreateSolidBrush(bk); FillRect(dc, &lr, lb); DeleteObject(lb);
            SetBkMode(dc, TRANSPARENT);
            if (is_bp) { SetTextColor(dc, RGB(255, 70, 70)); TextOutW(dc, 0, y, L"●", 1); }
            if (is_cur) { SetTextColor(dc, RGB(255, 230, 90)); TextOutW(dc, s_cw, y, L"▶", 1); }
            wchar_t ab[24];
            if (s_code32) swprintf(ab, 24, L"%04X:%08X", s_seg, off); else swprintf(ab, 24, L"%04X:%04X", s_seg, off & 0xFFFF);
            SetTextColor(dc, RGB(150, 200, 255)); TextOutW(dc, COL_ADDR * s_cw, y, ab, (int)wcslen(ab));
            std::wstring hb;
            uint8_t b[16]; dbgr_read(m, lin, b, 16);
            for (int i = 0; i < d.len && i < 8; i++) { wchar_t h2[4]; swprintf(h2, 4, L"%02X", b[i]); hb += h2; }
            if (d.len > 8) hb += L"+";
            SetTextColor(dc, RGB(150, 155, 170)); TextOutW(dc, xb, y, hb.c_str(), (int)hb.size());
            std::wstring tx = W(d.text);
            COLORREF tc = RGB(225, 228, 235);
            if (!strncmp(d.text, "call", 4) || !strncmp(d.text, "int", 3) || !strncmp(d.text, "hle", 3)) tc = RGB(120, 230, 150);
            else if (d.text[0] == 'j' || !strncmp(d.text, "loop", 4) || !strncmp(d.text, "ret", 3) || !strncmp(d.text, "iret", 4)) tc = RGB(255, 190, 110);
            else if (!strncmp(d.text, "db", 2)) tc = RGB(120, 125, 140);
            SetTextColor(dc, tc); TextOutW(dc, xt, y, tx.c_str(), (int)tx.size());
            off = (off + (uint32_t)d.len) & ipmask();
        }
    }
    BitBlt(dc0, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc);
}
static void scroll_lines(int n) {
    for (int i = 0; i < n; i++) { Disasm86 d; dis_at(s_top, &d); s_top = (s_top + (uint32_t)d.len) & ipmask(); }
    for (int i = 0; i < -n; i++) s_top = prev_line(s_top);
    InvalidateRect(s_asm, nullptr, FALSE);
}
static void move_sel(int n) {
    for (int i = 0; i < n; i++) { Disasm86 d; dis_at(s_sel, &d); s_sel = (s_sel + (uint32_t)d.len) & ipmask(); }
    for (int i = 0; i < -n; i++) s_sel = prev_line(s_sel);
    // 見えるように
    bool vis = false; uint32_t o = s_top; int rows = asm_rows();
    for (int i = 0; i < rows; i++) { if (o == s_sel) { vis = true; break; } Disasm86 d; dis_at(o, &d); o = (o + (uint32_t)d.len) & ipmask(); }
    if (!vis) { if (n < 0) s_top = s_sel; else { s_top = s_sel; for (int i = 0; i < rows - 1; i++) s_top = prev_line(s_top); } }
    InvalidateRect(s_asm, nullptr, FALSE);
}
static bool hotkey(WPARAM wp) {
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    switch (wp) {
    case VK_F5: do_run(); return true;
    case VK_F6: do_pause(); return true;
    case VK_F7: do_step(false); return true;
    case VK_F8: do_step(true); return true;
    case VK_F4: do_cursor(); return true;
    case VK_F2: do_bp(); return true;
    }
    (void)shift;
    return false;
}
static LRESULT CALLBACK asm_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc); paint_asm(dc, rc); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        SetFocus(h);
        int r = (short)HIWORD(lp) / s_ch, x = (short)LOWORD(lp);
        if (r < 0 || r >= (int)s_lines.size()) return 0;
        s_sel = s_lines[r];
        if (msg == WM_LBUTTONDOWN && x < COL_ADDR * s_cw) do_bp();   // 左端をクリック: ブレークポイント
        InvalidateRect(h, nullptr, FALSE);
        if (msg == WM_LBUTTONDBLCLK && x >= COL_ADDR * s_cw) {
            Disasm86 d; dis_at(s_sel, &d);
            s_edit_off = s_sel;
            int xt = (COL_ADDR + col_addr_w()) * s_cw;
            RECT rc; GetClientRect(h, &rc);
            edit_open(h, xt, r * s_ch - S(2), rc.right - xt - S(4), W(d.text), 1);
            s_msg = L"命令か 16 進の機械語（例 90 90）を打って Enter（Esc でやめる）"; set_status();
        }
        return 0; }
    case WM_MOUSEWHEEL: scroll_lines(-GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * 3); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_KEYDOWN:
        if (hotkey(wp)) return 0;
        switch (wp) {
        case VK_UP: move_sel(-1); return 0;
        case VK_DOWN: move_sel(1); return 0;
        case VK_PRIOR: scroll_lines(-asm_rows() + 1); s_sel = s_top; InvalidateRect(h, nullptr, FALSE); return 0;
        case VK_NEXT: scroll_lines(asm_rows() - 1); s_sel = s_top; InvalidateRect(h, nullptr, FALSE); return 0;
        case VK_RETURN: case VK_SPACE: {   // 書き換え（ダブルクリックと同じ）
            for (size_t r = 0; r < s_lines.size(); r++) if (s_lines[r] == s_sel) {
                Disasm86 d; dis_at(s_sel, &d); s_edit_off = s_sel;
                int xt = (COL_ADDR + col_addr_w()) * s_cw; RECT rc; GetClientRect(h, &rc);
                edit_open(h, xt, (int)r * s_ch - S(2), rc.right - xt - S(4), W(d.text), 1);
                break;
            }
            return 0; }
        case 'G': if (GetKeyState(VK_CONTROL) & 0x8000) { SetFocus(s_addr); SendMessageW(s_addr, EM_SETSEL, 0, -1); } return 0;
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---- レジスタの欄 ------------------------------------------------------------------
//  行: 0-7 汎用（EAX〜EDI の順に表示）、8-13 セグメント、14 EIP、15 フラグ、その後スタック
static const int REG_ORDER[8] = {EAX, EBX, ECX, EDX, ESI, EDI, EBP, ESP};
static const wchar_t* const RNAME[8] = {L"EAX", L"ECX", L"EDX", L"EBX", L"ESP", L"EBP", L"ESI", L"EDI"};
static const wchar_t* const SNAME[6] = {L"ES", L"CS", L"SS", L"DS", L"FS", L"GS"};
static const wchar_t FLN[9] = {L'O', L'D', L'I', L'T', L'S', L'Z', L'A', L'P', L'C'};
static const uint32_t FLB[9] = {FL_OF, FL_DF, FL_IF, FL_TF, FL_SF, FL_ZF, FL_AF, FL_PF, FL_CF};
static int reg_row_to_index(int row) {   // 行 → apply_reg の番号
    if (row < 8) return REG_ORDER[row];
    if (row < 14) { static const int so[6] = {CS_, DS_, ES_, SS_, FS_, GS_}; return 8 + so[row - 8]; }
    if (row == 14) return 14;
    if (row == 15) return 15;
    return -1;
}
static void paint_reg(HDC dc0, const RECT& rc) {
    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bm = CreateCompatibleBitmap(dc0, rc.right, rc.bottom);
    HGDIOBJ ob = SelectObject(dc, bm);
    const COLORREF BG = RGB(20, 22, 30);
    HBRUSH bg = CreateSolidBrush(BG); FillRect(dc, &rc, bg); DeleteObject(bg);
    SelectObject(dc, s_font); SetBkMode(dc, TRANSPARENT);
    Machine* m = mach();
    if (m) {
        const Cpu& c = m->cpu; const Cpu& p = s_prev_cpu;
        auto line = [&](int row, const wchar_t* name, const std::wstring& val, bool changed) {
            int y = row * s_ch;
            SetTextColor(dc, RGB(150, 200, 255)); TextOutW(dc, S(6), y, name, (int)wcslen(name));
            SetTextColor(dc, changed ? RGB(255, 100, 100) : RGB(225, 228, 235));
            TextOutW(dc, S(6) + 5 * s_cw, y, val.c_str(), (int)val.size());
        };
        wchar_t b[64];
        for (int i = 0; i < 8; i++) {
            int r = REG_ORDER[i];
            swprintf(b, 64, L"%08X  %04X", c.r[r], c.r[r] & 0xFFFF);
            line(i, RNAME[r], b, c.r[r] != p.r[r]);
        }
        static const int so[6] = {CS_, DS_, ES_, SS_, FS_, GS_};
        for (int i = 0; i < 6; i++) {
            int s = so[i];
            swprintf(b, 64, L"%04X  (%05X)", c.sr[s], cpu_seg_base(&c, s));
            line(8 + i, SNAME[s], b, c.sr[s] != p.sr[s]);
        }
        swprintf(b, 64, dbgr_code32(m) ? L"%08X" : L"%04X", c.ip); line(14, L"EIP", b, c.ip != p.ip);
        // フラグ（立っていれば大文字・明るく）
        {
            int y = 15 * s_ch;
            SetTextColor(dc, RGB(150, 200, 255)); TextOutW(dc, S(6), y, L"FL", 2);
            for (int i = 0; i < 9; i++) {
                bool on = (c.fl & FLB[i]) != 0, ch = ((c.fl ^ p.fl) & FLB[i]) != 0;
                wchar_t t = on ? FLN[i] : (wchar_t)towlower(FLN[i]);
                SetTextColor(dc, ch ? RGB(255, 100, 100) : on ? RGB(255, 255, 255) : RGB(95, 98, 110));
                TextOutW(dc, S(6) + (5 + i * 2) * s_cw, y, &t, 1);
            }
        }
        // スタック（SS:SP から 8 ワード）
        int y0 = 17 * s_ch;
        SetTextColor(dc, RGB(130, 140, 170)); TextOutW(dc, S(6), y0, L"スタック", 4);
        uint32_t sb = cpu_seg_base(&c, SS_);
        bool big = c.sr[SS_] == c.csel[SS_] && c.cbig[SS_];
        uint32_t sp = big ? c.r[ESP] : (c.r[ESP] & 0xFFFF);
        for (int i = 0; i < 8; i++) {
            uint32_t a = sp + (uint32_t)i * 2; if (!big) a &= 0xFFFF;
            uint8_t w2[2]; dbgr_read(m, sb + a, w2, 2);
            swprintf(b, 64, L"%04X: %04X", a & 0xFFFF, w2[0] | (w2[1] << 8));
            SetTextColor(dc, RGB(200, 205, 215)); TextOutW(dc, S(6) + s_cw, y0 + (i + 1) * s_ch, b, (int)wcslen(b));
        }
        if (c.halted) { SetTextColor(dc, RGB(255, 200, 90)); TextOutW(dc, S(6), y0 + 10 * s_ch, L"HLT（割込み待ち）", 10); }
    }
    BitBlt(dc0, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc);
}
static LRESULT CALLBACK reg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc); paint_reg(dc, rc); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        Machine* m = mach(); if (!m) return 0;
        int row = (short)HIWORD(lp) / s_ch, x = (short)LOWORD(lp);
        if (row == 15) {   // フラグ: 文字をクリックで反転
            int i = (x - S(6) - 5 * s_cw) / (2 * s_cw);
            if (i >= 0 && i < 9 && msg == WM_LBUTTONDOWN) { m->cpu.fl ^= FLB[i]; InvalidateRect(h, nullptr, FALSE); }
            return 0;
        }
        if (msg != WM_LBUTTONDBLCLK) return 0;
        int idx = reg_row_to_index(row);
        if (idx < 0) return 0;
        wchar_t b[16];
        if (idx < 8) swprintf(b, 16, L"%08X", m->cpu.r[idx]);
        else if (idx < 14) swprintf(b, 16, L"%04X", m->cpu.sr[idx - 8]);
        else swprintf(b, 16, dbgr_code32(m) ? L"%08X" : L"%04X", m->cpu.ip);
        s_edit_reg = idx;
        edit_open(h, S(6) + 5 * s_cw - S(2), row * s_ch - S(2), 10 * s_cw, b, 2);
        s_msg = L"16 進で打って Enter（Esc でやめる）"; set_status();
        return 0; }
    case WM_KEYDOWN: if (hotkey(wp)) return 0; break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK addr_sub(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { address_go(); return 0; }
    if (msg == WM_KEYDOWN && hotkey(wp)) return 0;
    if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n')) return 0;
    if (msg == WM_CHAR && wp == 1) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
    return CallWindowProcW(s_addr_proc, h, msg, wp, lp);
}

// ---- 窓 ----------------------------------------------------------------------
static int reg_w() { return 24 * s_cw + S(16); }
static void layout(int w, int h) {
    int top = S(76);
    int rw = reg_w();
    MoveWindow(s_asm, S(8), top, w - rw - S(24), h - top - S(8), TRUE);
    MoveWindow(s_reg, w - rw - S(8), top, rw, h - top - S(8), TRUE);
    MoveWindow(s_status, S(8), S(48), w - S(16), S(22), TRUE);
}
static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(860); mm->ptMinTrackSize.y = S(420); return 0; }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_RUN: do_run(); SetFocus(s_asm); return 0;
        case ID_PAUSE: do_pause(); SetFocus(s_asm); return 0;
        case ID_STEP: do_step(false); SetFocus(s_asm); return 0;
        case ID_OVER: do_step(true); SetFocus(s_asm); return 0;
        case ID_CURSOR: do_cursor(); SetFocus(s_asm); return 0;
        case ID_BP: do_bp(); SetFocus(s_asm); return 0;
        case ID_GO: address_go(); return 0;
        case ID_MEM: {   // メモリエディタを、選んでいる命令の番地で開く
            memedit::show(GetModuleHandleW(nullptr));
            uint32_t a = lin_of(s_sel);
            if (a < memedit::MEM_SIZE) memedit::go_to(a);
            return 0; }
        }
        break;
    case WM_APP + 1:   // 書き換えの欄から離れた: やめる
        if (s_edit && GetFocus() != s_edit) edit_close();
        return 0;
    case WM_TIMER: {
        if (!IsWindowVisible(h) || IsIconic(h)) return 0;
        bool p = g_dbgr_paused;
        if (p && !s_was_paused) { s_was_paused = true; on_stopped(); SetForegroundWindow(h); }
        else if (!p) {
            s_was_paused = false;
            if (!s_edit) refresh_all();   // 動いている間のようす
        }
        return 0; }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp; SetTextColor(dc, RGB(30, 30, 40)); SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE); }
    case WM_CLOSE:   // 閉じる: 止める場所を確かめなくなる（止めていれば動かす）
        edit_close();
        dbgr_open(false);
        s_was_paused = false;
        ShowWindow(h, SW_HIDE);
        update_title();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void create(HINSTANCE inst) {
    if (s_wnd) return;
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = wnd_proc; wc.hInstance = inst; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE); wc.lpszClassName = L"PC98PLAYER_DEBUGGER";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    WNDCLASSEXW ac = {sizeof(ac)};
    ac.lpfnWndProc = asm_proc; ac.style = CS_DBLCLKS; ac.hInstance = inst; ac.hCursor = LoadCursor(nullptr, IDC_ARROW); ac.lpszClassName = L"PC98PLAYER_DBGASM";
    RegisterClassExW(&ac);
    WNDCLASSEXW rc2 = {sizeof(rc2)};
    rc2.lpfnWndProc = reg_proc; rc2.style = CS_DBLCLKS; rc2.hInstance = inst; rc2.hCursor = LoadCursor(nullptr, IDC_ARROW); rc2.lpszClassName = L"PC98PLAYER_DBGREG";
    RegisterClassExW(&rc2);
    { HDC dc = GetDC(nullptr); s_k = GetDeviceCaps(dc, LOGPIXELSY) / 96.0; ReleaseDC(nullptr, dc); if (s_k < 1.0) s_k = 1.0; }
    s_font = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"ＭＳ ゴシック");
    s_ui = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, FF_DONTCARE, L"Yu Gothic UI");
    HDC sdc = GetDC(nullptr); HGDIOBJ of = SelectObject(sdc, s_font);
    TEXTMETRICW tm; GetTextMetricsW(sdc, &tm); s_cw = tm.tmAveCharWidth; s_ch = tm.tmHeight;
    SelectObject(sdc, of); ReleaseDC(nullptr, sdc);
    RECT wr = {0, 0, 66 * s_cw + reg_w() + S(32), 32 * s_ch + S(84)};
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    s_wnd = CreateWindowExW(0, L"PC98PLAYER_DEBUGGER", L"デバッガ - PC98PLAYER", WS_OVERLAPPEDWINDOW,
                            CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top, nullptr, nullptr, inst, nullptr);
    auto mk = [&](const wchar_t* cls, const wchar_t* t, DWORD st, int id, int x, int y, int w, int hh) {
        HWND c = CreateWindowExW(0, cls, t, WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(w), S(hh), s_wnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)s_ui, TRUE);
        return c;
    };
    mk(L"BUTTON", L"実行 F5", BS_PUSHBUTTON, ID_RUN, 8, 8, 76, 30);
    mk(L"BUTTON", L"停止 F6", BS_PUSHBUTTON, ID_PAUSE, 88, 8, 76, 30);
    mk(L"BUTTON", L"ステップ F7", BS_PUSHBUTTON, ID_STEP, 168, 8, 96, 30);
    mk(L"BUTTON", L"ステップオーバー F8", BS_PUSHBUTTON, ID_OVER, 268, 8, 140, 30);
    mk(L"BUTTON", L"カーソルまで F4", BS_PUSHBUTTON, ID_CURSOR, 412, 8, 118, 30);
    mk(L"BUTTON", L"ブレーク F2", BS_PUSHBUTTON, ID_BP, 534, 8, 96, 30);
    mk(L"BUTTON", L"メモリ", BS_PUSHBUTTON, ID_MEM, 634, 8, 64, 30);
    s_addr = mk(L"EDIT", L"CS:IP", WS_BORDER | ES_AUTOHSCROLL | ES_UPPERCASE, 0, 708, 10, 110, 26);
    mk(L"BUTTON", L"移動", BS_PUSHBUTTON, ID_GO, 822, 8, 52, 30);
    s_follow = mk(L"BUTTON", L"止めたら CS:IP を見せる", BS_AUTOCHECKBOX, ID_FOLLOW, 880, 12, 190, 22);
    SendMessageW(s_follow, BM_SETCHECK, BST_CHECKED, 0);
    s_status = mk(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, 8, 48, 600, 22);
    s_asm = CreateWindowExW(WS_EX_CLIENTEDGE, L"PC98PLAYER_DBGASM", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, 10, s_wnd, nullptr, inst, nullptr);
    s_reg = CreateWindowExW(WS_EX_CLIENTEDGE, L"PC98PLAYER_DBGREG", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, s_wnd, nullptr, inst, nullptr);
    s_addr_proc = (WNDPROC)SetWindowLongPtrW(s_addr, GWLP_WNDPROC, (LONG_PTR)addr_sub);
    { RECT cr; GetClientRect(s_wnd, &cr); if (cr.right < S(1080)) { RECT w2; GetWindowRect(s_wnd, &w2); SetWindowPos(s_wnd, nullptr, 0, 0, (w2.right - w2.left) + S(1080) - cr.right, w2.bottom - w2.top, SWP_NOMOVE | SWP_NOZORDER); } }
    RECT cr; GetClientRect(s_wnd, &cr); layout(cr.right, cr.bottom);
    SetTimer(s_wnd, ID_TIMER, 200, nullptr);
}
static void show(HINSTANCE inst) {
    create(inst);
    dbgr_open(true);
    if (Machine* m = mach()) { memcpy(&s_prev_cpu, &m->cpu, sizeof(Cpu)); follow_ip(true); }
    ShowWindow(s_wnd, SW_SHOW);
    SetForegroundWindow(s_wnd);
    refresh_all(); update_title();
}
static void on_reboot() {
    dbgr_on_reboot();
    if (s_wnd && IsWindowVisible(s_wnd)) { if (Machine* m = mach()) { memcpy(&s_prev_cpu, &m->cpu, sizeof(Cpu)); follow_ip(true); } refresh_all(); }
}
// 本体のメッセージループから: デバッガの窓にいるときの F キー
static bool pre_translate(const MSG& msg) {
    if (!s_wnd || msg.message != WM_KEYDOWN) return false;
    if (msg.hwnd != s_wnd && !IsChild(s_wnd, msg.hwnd)) return false;
    if (s_edit && msg.hwnd == s_edit) return false;
    if (msg.wParam != VK_F2 && msg.wParam != VK_F4 && msg.wParam != VK_F5 && msg.wParam != VK_F6 && msg.wParam != VK_F7 && msg.wParam != VK_F8) return false;
    return hotkey(msg.wParam);
}

}  // namespace dbgui
