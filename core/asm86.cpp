// SPDX-License-Identifier: MIT
// -----------------------------------------------------------------------------
//  asm86.cpp  --  1 行アセンブラ（デバッガで命令を書き換えるため）
//  表記は disasm86 が出すものと同じ（Intel 形式）。数値は 16 進（h は付けても付けなくてもよい）。
// -----------------------------------------------------------------------------
#include "disasm86.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace {

enum Kind { K_NONE, K_REG, K_SREG, K_MEM, K_IMM, K_FAR, K_CR, K_DR };

struct Opnd {
    Kind kind = K_NONE;
    int size = 0;            // 8/16/32（レジスタ・大きさの指定）。0 = 分からない
    int reg = 0;             // レジスタの番号
    // メモリ
    int seg = -1;
    int base = -1, index = -1, scale = 1;   // 16 ビットのアドレスでは bx=3 bp=5 si=6 di=7（レジスタ番号）
    int abits = 0;           // 16 / 32（使ったレジスタで決まる。レジスタ無しは 0）
    int64_t disp = 0; bool has_disp = false;
    // 即値
    int64_t imm = 0;
    uint16_t far_seg = 0;
    bool kw_short = false, kw_near = false, kw_far = false;
};

const char* const R8[8]  = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
const char* const R16[8] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
const char* const R32[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
const char* const SRN[6] = {"es", "cs", "ss", "ds", "fs", "gs"};
const uint8_t SEGPFX[6] = {0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65};

int find(const char* const* t, int n, const std::string& s) { for (int i = 0; i < n; i++) if (s == t[i]) return i; return -1; }

std::string trim(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    size_t i = 0; while (i < s.size() && isspace((unsigned char)s[i])) i++;
    return s.substr(i);
}
std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

// 数値（16 進。h 付き・0x 付き・h 無し。'A' の文字）。符号は呼び出し側
bool parse_num(const std::string& s0, int64_t* v) {
    std::string s = s0;
    if (s.empty()) return false;
    if (s.size() == 3 && s[0] == '\'' && s[2] == '\'') { *v = (unsigned char)s[1]; return true; }
    if (s.size() > 2 && s[0] == '0' && s[1] == 'x') s = s.substr(2);
    else if (s.back() == 'h') s.pop_back();
    while (s.size() > 1 && s[0] == '0') s.erase(0, 1);   // 先頭の 0（0FFFFh など）
    if (s.empty() || s.size() > 8) return false;
    int64_t r = 0;
    for (char c : s) {
        int d = isdigit((unsigned char)c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        r = r * 16 + d;
    }
    *v = r; return true;
}
bool parse_signed(const std::string& s, int64_t* v) {
    if (!s.empty() && (s[0] == '-' || s[0] == '+')) {
        if (!parse_num(trim(s.substr(1)), v)) return false;
        if (s[0] == '-') *v = -*v;
        return true;
    }
    return parse_num(s, v);
}

struct Asm {
    bool c32; uint32_t ip;
    std::vector<uint8_t> o;
    std::string err;
    bool fail(const std::string& e) { if (err.empty()) err = e; return false; }

    // ---- オペランドを読む --------------------------------------------------------
    bool parse_mem(std::string s, Opnd& op) {
        op.kind = K_MEM;
        // [es:...] / [...]
        if (s.size() < 2 || s.front() != '[' || s.back() != ']') return fail("メモリの書き方が違います: " + s);
        s = trim(s.substr(1, s.size() - 2));
        size_t c = s.find(':');
        if (c != std::string::npos) {
            int sg = find(SRN, 6, trim(s.substr(0, c)));
            if (sg < 0) return fail("セグメントの名前が違います: " + s);
            op.seg = sg; s = trim(s.substr(c + 1));
        }
        // + と - で区切る
        std::vector<std::pair<int, std::string>> terms;
        int sign = 1; std::string cur;
        for (size_t i = 0; i <= s.size(); i++) {
            char ch = i < s.size() ? s[i] : '+';
            if ((ch == '+' || ch == '-') && !trim(cur).empty()) { terms.push_back({sign, trim(cur)}); cur.clear(); sign = ch == '-' ? -1 : 1; }
            else if (ch == '+' || ch == '-') { if (ch == '-') sign = -sign; }
            else cur += ch;
        }
        for (auto& t : terms) {
            std::string x = t.second;
            int sc = 1;
            size_t st = x.find('*');
            if (st != std::string::npos) {
                std::string a = trim(x.substr(0, st)), b = trim(x.substr(st + 1));
                int64_t n;
                if (parse_num(b, &n) && find(R32, 8, a) >= 0) { x = a; sc = (int)n; }
                else if (parse_num(a, &n) && find(R32, 8, b) >= 0) { x = b; sc = (int)n; }
                else return fail("倍率の書き方が違います: " + t.second);
                if (sc != 1 && sc != 2 && sc != 4 && sc != 8) return fail("倍率は 1・2・4・8 です");
            }
            int r16 = find(R16, 8, x), r32 = find(R32, 8, x);
            if (r16 >= 0 || r32 >= 0) {
                if (t.first < 0) return fail("レジスタは引けません");
                int bits = r16 >= 0 ? 16 : 32, r = r16 >= 0 ? r16 : r32;
                if (op.abits && op.abits != bits) return fail("16 ビットと 32 ビットのレジスタを混ぜられません");
                op.abits = bits;
                if (sc != 1 || (op.base >= 0 && op.index < 0 && bits == 32 && sc == 1 && false)) {}
                if (sc != 1) { if (op.index >= 0) return fail("添字のレジスタが多すぎます"); op.index = r; op.scale = sc; }
                else if (op.base < 0) op.base = r;
                else if (op.index < 0) op.index = r;
                else return fail("レジスタが多すぎます");
            } else {
                int64_t n;
                if (!parse_num(x, &n)) return fail("読めない値です: " + x);
                op.disp += t.first * n; op.has_disp = true;
            }
        }
        return true;
    }

    bool parse_op(std::string s, Opnd& op) {
        s = trim(s);
        // 大きさ・距離の言葉
        for (;;) {
            size_t sp = s.find_first_of(" \t");
            std::string w = sp == std::string::npos ? s : s.substr(0, sp);
            if (w == "byte") op.size = 8;
            else if (w == "word") op.size = 16;
            else if (w == "dword") op.size = 32;
            else if (w == "fword") op.size = 48;
            else if (w == "qword") op.size = 64;
            else if (w == "ptr") {}
            else if (w == "short") op.kw_short = true;
            else if (w == "near") op.kw_near = true;
            else if (w == "far") op.kw_far = true;
            else break;
            if (sp == std::string::npos) { s.clear(); break; }
            s = trim(s.substr(sp));
        }
        if (s.empty()) return fail("オペランドがありません");
        // es:[...] → [es:...]
        if (s.size() > 3 && s[2] == ':' && find(SRN, 6, s.substr(0, 2)) >= 0 && s.find('[') != std::string::npos) {
            std::string sg = s.substr(0, 2), rest = trim(s.substr(3));
            if (rest.empty() || rest[0] != '[') return fail("メモリの書き方が違います");
            s = "[" + sg + ":" + rest.substr(1);
        }
        if (s[0] == '[') return parse_mem(s, op);
        int r;
        if ((r = find(R8, 8, s)) >= 0) { op.kind = K_REG; op.size = 8; op.reg = r; return true; }
        if ((r = find(R16, 8, s)) >= 0) { op.kind = K_REG; op.size = 16; op.reg = r; return true; }
        if ((r = find(R32, 8, s)) >= 0) { op.kind = K_REG; op.size = 32; op.reg = r; return true; }
        if ((r = find(SRN, 6, s)) >= 0) { op.kind = K_SREG; op.size = 16; op.reg = r; return true; }
        if (s.size() == 3 && s[0] == 's' && s[1] == 't' && isdigit((unsigned char)s[2])) { op.kind = K_NONE; op.reg = s[2] - '0'; return true; }
        if (s.size() == 3 && s[0] == 'c' && s[1] == 'r' && isdigit((unsigned char)s[2])) { op.kind = K_CR; op.reg = s[2] - '0'; return true; }
        if (s.size() == 3 && s[0] == 'd' && s[1] == 'r' && isdigit((unsigned char)s[2])) { op.kind = K_DR; op.reg = s[2] - '0'; return true; }
        size_t c = s.find(':');
        if (c != std::string::npos) {   // seg:off
            int64_t a, b;
            if (!parse_num(trim(s.substr(0, c)), &a) || !parse_num(trim(s.substr(c + 1)), &b)) return fail("seg:off の書き方が違います: " + s);
            op.kind = K_FAR; op.far_seg = (uint16_t)a; op.imm = b; return true;
        }
        int64_t v;
        if (!parse_signed(s, &v)) return fail("読めない値です: " + s);
        op.kind = K_IMM; op.imm = v;
        return true;
    }

    // ---- 書き出し ------------------------------------------------------------------
    void b(uint8_t x) { o.push_back(x); }
    void w16(uint32_t x) { b((uint8_t)x); b((uint8_t)(x >> 8)); }
    void w32(uint32_t x) { w16(x & 0xFFFF); w16(x >> 16); }
    void wimm(int64_t v, int sz) { if (sz == 8) b((uint8_t)v); else if (sz == 16) w16((uint32_t)v); else w32((uint32_t)v); }
    static bool fits8(int64_t v) { return v >= -128 && v <= 127; }
    static bool fitsz(int64_t v, int sz) {
        if (sz == 8) return v >= -128 && v <= 255;
        if (sz == 16) return v >= -32768 && v <= 65535;
        return v >= -2147483648LL && v <= 4294967295LL;
    }

    // オペランドの大きさの接頭辞（66）
    void opsize(int sz) { if ((sz == 32) != c32 && (sz == 16 || sz == 32)) b(0x66); }
    // メモリの接頭辞（セグメント・67）
    void mempfx(const Opnd& m) {
        if (m.kind != K_MEM) return;
        if (m.seg >= 0) b(SEGPFX[m.seg]);
        int ab = m.abits ? m.abits : (c32 ? 32 : 16);
        if ((ab == 32) != c32) b(0x67);
    }
    // ModR/M（＋SIB・変位）。reg は ModR/M の reg 欄
    bool modrm(const Opnd& m, int reg) {
        if (m.kind == K_REG) { b((uint8_t)(0xC0 | (reg << 3) | m.reg)); return true; }
        if (m.kind != K_MEM) return fail("レジスタかメモリを書いてください");
        int ab = m.abits ? m.abits : (c32 ? 32 : 16);
        int64_t d = m.disp;
        if (ab == 16) {
            // bx=3 bp=5 si=6 di=7
            int bse = m.base, idx = m.index;
            if (idx >= 0 && (bse == 6 || bse == 7)) std::swap(bse, idx);   // [si+bx] → [bx+si]
            int rm = -1;
            if (bse == 3 && idx == 6) rm = 0; else if (bse == 3 && idx == 7) rm = 1;
            else if (bse == 5 && idx == 6) rm = 2; else if (bse == 5 && idx == 7) rm = 3;
            else if (idx < 0 && bse == 6) rm = 4; else if (idx < 0 && bse == 7) rm = 5;
            else if (idx < 0 && bse == 5) rm = 6; else if (idx < 0 && bse == 3) rm = 7;
            else if (bse < 0 && idx < 0) { b((uint8_t)(0x00 | (reg << 3) | 6)); w16((uint32_t)d); return true; }
            else return fail("16 ビットのアドレスに使えないレジスタの組です");
            if (d == 0 && rm != 6) { b((uint8_t)((reg << 3) | rm)); return true; }
            if (fits8(d)) { b((uint8_t)(0x40 | (reg << 3) | rm)); b((uint8_t)d); return true; }
            b((uint8_t)(0x80 | (reg << 3) | rm)); w16((uint32_t)d); return true;
        }
        // 32 ビット
        int bse = m.base, idx = m.index, sc = m.scale;
        if (idx == 4 && sc == 1 && bse != 4) std::swap(bse, idx);   // [eax+esp] → [esp+eax]
        if (idx == 4) return fail("esp は添字に使えません");
        if (bse < 0 && idx < 0) { b((uint8_t)((reg << 3) | 5)); w32((uint32_t)d); return true; }
        int ss = sc == 1 ? 0 : sc == 2 ? 1 : sc == 4 ? 2 : 3;
        bool sib = idx >= 0 || bse == 4 || bse < 0;
        int mod;
        if (bse < 0) mod = 0;   // 基底なし（[idx*sc+disp32]）
        else if (d == 0 && bse != 5) mod = 0;
        else if (fits8(d)) mod = 1;
        else mod = 2;
        if (sib) {
            b((uint8_t)((mod << 6) | (reg << 3) | 4));
            b((uint8_t)((ss << 6) | ((idx >= 0 ? idx : 4) << 3) | (bse >= 0 ? bse : 5)));
            if (bse < 0) w32((uint32_t)d);
        } else b((uint8_t)((mod << 6) | (reg << 3) | bse));
        if (bse >= 0) { if (mod == 1) b((uint8_t)d); else if (mod == 2) w32((uint32_t)d); }
        return true;
    }
    // r/m と reg の命令（op8: 8 ビットの命令、+1 で 16/32 ビット）
    bool rm_reg(uint8_t op8, const Opnd& rm, const Opnd& rg, bool two_byte = false) {
        int sz = rg.size;
        if (rm.kind == K_REG && rm.size != sz) return fail("オペランドの大きさが合いません");
        if (rm.kind == K_MEM && rm.size && rm.size != sz) return fail("オペランドの大きさが合いません");
        if (sz != 8) opsize(sz);
        mempfx(rm);
        if (two_byte) b(0x0F);
        b((uint8_t)(op8 + (sz == 8 ? 0 : 1)));
        return modrm(rm, rg.reg);
    }
    int size_of(const Opnd& a, const Opnd* b2 = nullptr) {
        if (a.kind == K_REG) return a.size;
        if (a.size) return a.size;
        if (b2 && b2->kind == K_REG) return b2->size;
        return 0;
    }
    // r/m, 即値（グループの命令。op8 = 80h など。sx = 符号拡張の 8 ビット即値の命令（83h）が使えるとき）
    bool rm_imm_group(uint8_t op8, int ext, const Opnd& rm, int64_t v, int sz, uint8_t sxop) {
        if (!sz) return fail("大きさ（byte / word / dword）を付けてください");
        if (!fitsz(v, sz)) return fail("値が大きすぎます");
        if (sz != 8) opsize(sz);
        mempfx(rm);
        if (sz != 8 && sxop && fits8(v > 0x7FFFFFFF ? v - 0x100000000LL : (sz == 16 && v > 0x7FFF ? v - 0x10000 : v))) {
            int64_t sv = sz == 16 && v > 0x7FFF ? v - 0x10000 : (v > 0x7FFFFFFF ? v - 0x100000000LL : v);
            b(sxop); if (!modrm(rm, ext)) return false; b((uint8_t)sv); return true;
        }
        b((uint8_t)(op8 + (sz == 8 ? 0 : 1)));
        if (!modrm(rm, ext)) return false;
        wimm(v, sz);
        return true;
    }
    // 相対の分岐（short: rel8 だけの命令は near_op = -1）
    bool branch(const std::vector<uint8_t>& pfx_short, int short_op, const std::vector<uint8_t>& near_ops, const Opnd& t) {
        if (t.kind != K_IMM) return fail("行き先（オフセット）を書いてください");
        uint32_t tg = (uint32_t)t.imm;
        size_t start = o.size();
        if (short_op >= 0 && !t.kw_near) {
            int len = (int)(pfx_short.size() + 2);
            uint32_t nx0 = ip + (uint32_t)start + (uint32_t)len;
            int64_t rel = c32 ? (int64_t)(int32_t)(tg - nx0) : (int64_t)(int16_t)(uint16_t)((tg - nx0) & 0xFFFF);
            if (fits8(rel) || near_ops.empty()) {
                if (!fits8(rel)) return fail("行き先が遠すぎます（-128〜+127 バイト）");
                for (uint8_t x : pfx_short) b(x);
                b((uint8_t)short_op); b((uint8_t)rel); return true;
            }
            if (t.kw_short) return fail("行き先が遠すぎます（short）");
        }
        if (near_ops.empty()) return fail("この命令は近くにしか飛べません");
        int isz = c32 ? 4 : 2;
        int len = (int)(near_ops.size() + isz);
        uint32_t nx = ip + (uint32_t)start + (uint32_t)len;
        for (uint8_t x : near_ops) b(x);
        if (c32) w32(tg - nx); else w16((tg - nx) & 0xFFFF);
        return true;
    }
};

const char* const CCN[] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};
int cc_of(const std::string& s) {
    static const struct { const char* n; int c; } al[] = {
        {"c", 2}, {"nae", 2}, {"nb", 3}, {"nc", 3}, {"z", 4}, {"nz", 5}, {"na", 6}, {"nbe", 7},
        {"pe", 10}, {"po", 11}, {"nge", 12}, {"nl", 13}, {"ng", 14}, {"nle", 15}};
    for (int i = 0; i < 16; i++) if (s == CCN[i]) return i;
    for (auto& a : al) if (s == a.n) return a.c;
    return -1;
}

// 区切り（カンマ。[] の中は区切らない）
std::vector<std::string> split_ops(const std::string& s) {
    std::vector<std::string> v; std::string cur; int depth = 0; bool q = false;
    for (char c : s) {
        if (c == '\'') q = !q;
        if (!q && c == '[') depth++;
        if (!q && c == ']') depth--;
        if (!q && c == ',' && depth == 0) { v.push_back(trim(cur)); cur.clear(); continue; }
        cur += c;
    }
    if (!trim(cur).empty() || !v.empty()) v.push_back(trim(cur));
    return v;
}

}  // namespace

int asm86(const std::string& line_in, bool code32, uint32_t ip, uint8_t* out, int max, std::string* err) {
    std::string line = line_in;
    size_t sc = line.find(';'); if (sc != std::string::npos) line = line.substr(0, sc);   // 注釈
    line = trim(line);
    if (line.empty()) { if (err) *err = "空です"; return -1; }
    // 16 進のバイトの並び（2 桁ずつ）
    {
        bool hexonly = true; std::string tok; std::vector<std::string> toks;
        for (char c : line) {
            if (isspace((unsigned char)c) || c == ',') { if (!tok.empty()) toks.push_back(tok); tok.clear(); continue; }
            if (!isxdigit((unsigned char)c)) { hexonly = false; break; }
            tok += c;
        }
        if (!tok.empty()) toks.push_back(tok);
        if (hexonly && !toks.empty()) {
            bool even = true; for (auto& t : toks) if (t.size() % 2) even = false;
            if (even) {
                int n = 0;
                for (auto& t : toks) for (size_t i = 0; i < t.size(); i += 2) {
                    if (n >= max) { if (err) *err = "長すぎます"; return -1; }
                    out[n++] = (uint8_t)strtoul(t.substr(i, 2).c_str(), nullptr, 16);
                }
                return n;
            }
        }
    }
    Asm a; a.c32 = code32; a.ip = ip;
    std::string s = lower(line);
    // 接頭辞
    std::vector<uint8_t> pfx;
    bool a16 = false, a32 = false;
    for (;;) {
        size_t sp = s.find_first_of(" \t");
        std::string w = sp == std::string::npos ? s : s.substr(0, sp);
        uint8_t p = 0;
        if (w == "lock") p = 0xF0;
        else if (w == "rep" || w == "repe" || w == "repz") p = 0xF3;
        else if (w == "repne" || w == "repnz") p = 0xF2;
        else if (find(SRN, 6, w) >= 0 && sp != std::string::npos) p = SEGPFX[find(SRN, 6, w)];
        else if (w == "a16") { a16 = true; p = 1; }
        else if (w == "a32") { a32 = true; p = 1; }
        if (!p || sp == std::string::npos) break;
        if (p != 1) pfx.push_back(p);
        s = trim(s.substr(sp));
    }
    size_t sp = s.find_first_of(" \t");
    std::string mn = sp == std::string::npos ? s : s.substr(0, sp);
    std::string rest = sp == std::string::npos ? "" : trim(s.substr(sp));
    // jmp far / call far: 「far」は mnemonic の後ろの言葉として読む
    std::vector<std::string> ops_s = rest.empty() ? std::vector<std::string>() : split_ops(rest);
    std::vector<Opnd> ops(ops_s.size());
    if (mn != "db") for (size_t i = 0; i < ops_s.size(); i++) if (!a.parse_op(ops_s[i], ops[i])) { if (err) *err = a.err; return -1; }
    for (uint8_t p : pfx) a.b(p);
    if ((a16 && code32) || (a32 && !code32)) a.b(0x67);
    int n = (int)ops.size();
    bool ok = true;
    auto need = [&](int k) { if (n != k) { a.fail(k == 0 ? "オペランドは要りません" : k == 1 ? "オペランドは 1 つです" : k == 2 ? "オペランドは 2 つです" : "オペランドは 3 つです"); return false; } return true; };
    auto simple = [&](std::initializer_list<uint8_t> bytes, int osz = 0) {
        if (!need(0)) return;
        if (osz) a.opsize(osz);
        for (uint8_t x : bytes) a.b(x);
    };
    static const char* const ALU[8] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    static const char* const SHF[8] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};
    int alu = find(ALU, 8, mn), shf = find(SHF, 8, mn);
    int osz_def = code32 ? 32 : 16;

    if (mn == "db") {
        for (auto& t : ops_s) {
            int64_t v;
            if (t.size() >= 2 && t[0] == '\'' && t.back() == '\'') { for (size_t i = 1; i + 1 < t.size(); i++) a.b((uint8_t)t[i]); continue; }
            if (!parse_signed(trim(t), &v) || v < -128 || v > 255) { a.fail("db の値が読めません: " + t); ok = false; break; }
            a.b((uint8_t)v);
        }
        if (ops_s.empty()) ok = a.fail("db の後に値を書いてください");
    } else if (alu >= 0) {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &x = ops[1];
            if (x.kind == K_IMM) {
                int sz = a.size_of(d);
                if (d.kind == K_REG && d.reg == 0 && !(sz != 8 && Asm::fits8(sz == 16 && x.imm > 0x7FFF ? x.imm - 0x10000 : x.imm))) {   // al/ax/eax, imm
                    if (!Asm::fitsz(x.imm, sz)) ok = a.fail("値が大きすぎます");
                    else { if (sz != 8) a.opsize(sz); a.b((uint8_t)(alu * 8 + (sz == 8 ? 4 : 5))); a.wimm(x.imm, sz); }
                } else ok = a.rm_imm_group(0x80, alu, d, x.imm, sz, 0x83);
            } else if (x.kind == K_REG && (d.kind == K_REG || d.kind == K_MEM)) ok = a.rm_reg((uint8_t)(alu * 8), d, x);
            else if (d.kind == K_REG && x.kind == K_MEM) ok = a.rm_reg((uint8_t)(alu * 8 + 2), x, d);
            else ok = a.fail("この組み合わせは書けません");
        }
    } else if (mn == "mov") {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &x = ops[1];
            if (d.kind == K_SREG && (x.kind == K_REG || x.kind == K_MEM)) {
                if (x.kind == K_REG && x.size == 8) ok = a.fail("大きさが合いません");
                else { a.mempfx(x); a.b(0x8E); ok = a.modrm(x, d.reg); }
            } else if (x.kind == K_SREG && (d.kind == K_REG || d.kind == K_MEM)) {
                if (d.kind == K_REG && d.size == 32) a.opsize(32);
                a.mempfx(d); a.b(0x8C); ok = a.modrm(d, x.reg);
            } else if (d.kind == K_CR || d.kind == K_DR) {
                if (x.kind != K_REG || x.size != 32) ok = a.fail("32 ビットのレジスタを書いてください");
                else { a.b(0x0F); a.b(d.kind == K_CR ? 0x22 : 0x23); a.b((uint8_t)(0xC0 | (d.reg << 3) | x.reg)); }
            } else if (x.kind == K_CR || x.kind == K_DR) {
                if (d.kind != K_REG || d.size != 32) ok = a.fail("32 ビットのレジスタを書いてください");
                else { a.b(0x0F); a.b(x.kind == K_CR ? 0x20 : 0x21); a.b((uint8_t)(0xC0 | (x.reg << 3) | d.reg)); }
            } else if (x.kind == K_IMM) {
                int sz = a.size_of(d);
                if (!sz) ok = a.fail("大きさ（byte / word / dword）を付けてください");
                else if (!Asm::fitsz(x.imm, sz)) ok = a.fail("値が大きすぎます");
                else if (d.kind == K_REG) { if (sz != 8) a.opsize(sz); a.b((uint8_t)((sz == 8 ? 0xB0 : 0xB8) + d.reg)); a.wimm(x.imm, sz); }
                else { if (sz != 8) a.opsize(sz); a.mempfx(d); a.b(sz == 8 ? 0xC6 : 0xC7); ok = a.modrm(d, 0); if (ok) a.wimm(x.imm, sz); }
            } else if (d.kind == K_REG && d.reg == 0 && x.kind == K_MEM && x.base < 0 && x.index < 0) {   // al/ax/eax, [moffs]
                if (d.size != 8) a.opsize(d.size);
                a.mempfx(x); a.b(d.size == 8 ? 0xA0 : 0xA1);
                if ((x.abits ? x.abits : osz_def) == 32 && !((x.abits == 0 && code32) || x.abits == 32)) {}
                if (((x.abits ? x.abits : (code32 ? 32 : 16)) == 32)) a.w32((uint32_t)x.disp); else a.w16((uint32_t)x.disp);
            } else if (x.kind == K_REG && x.reg == 0 && d.kind == K_MEM && d.base < 0 && d.index < 0) {
                if (x.size != 8) a.opsize(x.size);
                a.mempfx(d); a.b(x.size == 8 ? 0xA2 : 0xA3);
                if (((d.abits ? d.abits : (code32 ? 32 : 16)) == 32)) a.w32((uint32_t)d.disp); else a.w16((uint32_t)d.disp);
            } else if (x.kind == K_REG && (d.kind == K_REG || d.kind == K_MEM)) ok = a.rm_reg(0x88, d, x);
            else if (d.kind == K_REG && x.kind == K_MEM) ok = a.rm_reg(0x8A, x, d);
            else ok = a.fail("この組み合わせは書けません");
        }
    } else if (mn == "test") {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &x = ops[1];
            if (x.kind == K_IMM) {
                int sz = a.size_of(d);
                if (!sz) ok = a.fail("大きさ（byte / word / dword）を付けてください");
                else if (!Asm::fitsz(x.imm, sz)) ok = a.fail("値が大きすぎます");
                else if (d.kind == K_REG && d.reg == 0) { if (sz != 8) a.opsize(sz); a.b(sz == 8 ? 0xA8 : 0xA9); a.wimm(x.imm, sz); }
                else { if (sz != 8) a.opsize(sz); a.mempfx(d); a.b(sz == 8 ? 0xF6 : 0xF7); ok = a.modrm(d, 0); if (ok) a.wimm(x.imm, sz); }
            } else if (x.kind == K_REG) ok = a.rm_reg(0x84, d, x);
            else if (d.kind == K_REG && x.kind == K_MEM) ok = a.rm_reg(0x84, x, d);
            else ok = a.fail("この組み合わせは書けません");
        }
    } else if (mn == "xchg") {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &x = ops[1];
            if (d.kind == K_REG && x.kind == K_REG && d.size == x.size && d.size != 8 && (d.reg == 0 || x.reg == 0)) {
                a.opsize(d.size); a.b((uint8_t)(0x90 + (d.reg == 0 ? x.reg : d.reg)));
            } else if (x.kind == K_REG) ok = a.rm_reg(0x86, d, x);
            else if (d.kind == K_REG) ok = a.rm_reg(0x86, x, d);
            else ok = a.fail("この組み合わせは書けません");
        }
    } else if (mn == "inc" || mn == "dec") {
        if (!need(1)) ok = false;
        else {
            Opnd& d = ops[0]; int ext = mn == "dec";
            int sz = a.size_of(d);
            if (d.kind == K_REG && sz != 8) { a.opsize(sz); a.b((uint8_t)((ext ? 0x48 : 0x40) + d.reg)); }
            else if (!sz) ok = a.fail("大きさ（byte / word / dword）を付けてください");
            else { if (sz != 8) a.opsize(sz); a.mempfx(d); a.b(sz == 8 ? 0xFE : 0xFF); ok = a.modrm(d, ext); }
        }
    } else if (mn == "push" || mn == "pop") {
        bool push = mn == "push";
        if (!need(1)) ok = false;
        else {
            Opnd& d = ops[0];
            if (d.kind == K_REG) { if (d.size == 8) ok = a.fail("8 ビットのレジスタは積めません"); else { a.opsize(d.size); a.b((uint8_t)((push ? 0x50 : 0x58) + d.reg)); } }
            else if (d.kind == K_SREG) {
                static const uint8_t PU[6] = {0x06, 0x0E, 0x16, 0x1E, 0xA0, 0xA8}, PO[6] = {0x07, 0, 0x17, 0x1F, 0xA1, 0xA9};
                if (!push && d.reg == 1) ok = a.fail("pop cs は使えません");
                else { if (d.reg >= 4) a.b(0x0F); a.b(push ? PU[d.reg] : PO[d.reg]); }
            } else if (d.kind == K_IMM && push) {
                int sz = d.size ? d.size : osz_def;
                a.opsize(sz);
                int64_t v = d.imm; int64_t sv = (sz == 16 && v > 0x7FFF && v <= 0xFFFF) ? v - 0x10000 : (sz == 32 && v > 0x7FFFFFFF) ? v - 0x100000000LL : v;
                if (Asm::fits8(sv)) { a.b(0x6A); a.b((uint8_t)sv); } else { a.b(0x68); a.wimm(v, sz); }
            } else if (d.kind == K_MEM) {
                int sz = d.size ? d.size : osz_def;
                a.opsize(sz); a.mempfx(d); a.b(push ? 0xFF : 0x8F); ok = a.modrm(d, push ? 6 : 0);
            } else ok = a.fail("この組み合わせは書けません");
        }
    } else if (mn == "not" || mn == "neg" || mn == "mul" || mn == "div" || mn == "idiv" || (mn == "imul" && n == 1)) {
        int ext = mn == "not" ? 2 : mn == "neg" ? 3 : mn == "mul" ? 4 : mn == "imul" ? 5 : mn == "div" ? 6 : 7;
        if (!need(1)) ok = false;
        else { Opnd& d = ops[0]; int sz = a.size_of(d);
            if (!sz) ok = a.fail("大きさ（byte / word / dword）を付けてください");
            else { if (sz != 8) a.opsize(sz); a.mempfx(d); a.b(sz == 8 ? 0xF6 : 0xF7); ok = a.modrm(d, ext); } }
    } else if (mn == "imul") {
        Opnd* src = nullptr; int64_t iv = 0; bool has_imm = false;
        if (n == 2 && ops[1].kind == K_IMM) { src = &ops[0]; iv = ops[1].imm; has_imm = true; }
        else if (n == 2) src = &ops[1];
        else if (n == 3 && ops[2].kind == K_IMM) { src = &ops[1]; iv = ops[2].imm; has_imm = true; }
        else ok = a.fail("imul の書き方が違います");
        if (ok) {
            Opnd& d = ops[0];
            if (d.kind != K_REG || d.size == 8) ok = a.fail("16 / 32 ビットのレジスタを書いてください");
            else if (!has_imm) { a.opsize(d.size); a.mempfx(*src); a.b(0x0F); a.b(0xAF); ok = a.modrm(*src, d.reg); }
            else {
                a.opsize(d.size); a.mempfx(*src);
                int64_t sv = (d.size == 16 && iv > 0x7FFF && iv <= 0xFFFF) ? iv - 0x10000 : iv;
                if (Asm::fits8(sv)) { a.b(0x6B); ok = a.modrm(*src, d.reg); if (ok) a.b((uint8_t)sv); }
                else { a.b(0x69); ok = a.modrm(*src, d.reg); if (ok) a.wimm(iv, d.size); }
            }
        }
    } else if (shf >= 0) {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &c = ops[1]; int sz = a.size_of(d);
            if (!sz) ok = a.fail("大きさ（byte / word / dword）を付けてください");
            else {
                if (sz != 8) a.opsize(sz); a.mempfx(d);
                int w = sz == 8 ? 0 : 1;
                if (c.kind == K_IMM && c.imm == 1) { a.b((uint8_t)(0xD0 + w)); ok = a.modrm(d, shf); }
                else if (c.kind == K_REG && c.size == 8 && c.reg == 1) { a.b((uint8_t)(0xD2 + w)); ok = a.modrm(d, shf); }
                else if (c.kind == K_IMM) { a.b((uint8_t)(0xC0 + w)); ok = a.modrm(d, shf); if (ok) a.b((uint8_t)c.imm); }
                else ok = a.fail("シフトの数は 1・cl・値です");
            }
        }
    } else if (mn == "lea" || mn == "les" || mn == "lds" || mn == "lss" || mn == "lfs" || mn == "lgs" || mn == "bound") {
        if (!need(2)) ok = false;
        else if (ops[0].kind != K_REG || ops[0].size == 8 || ops[1].kind != K_MEM) ok = a.fail("レジスタ, [メモリ] で書いてください");
        else {
            a.opsize(ops[0].size); a.mempfx(ops[1]);
            if (mn == "lea") a.b(0x8D); else if (mn == "les") a.b(0xC4); else if (mn == "lds") a.b(0xC5); else if (mn == "bound") a.b(0x62);
            else { a.b(0x0F); a.b(mn == "lss" ? 0xB2 : mn == "lfs" ? 0xB4 : 0xB5); }
            ok = a.modrm(ops[1], ops[0].reg);
        }
    } else if (mn == "movzx" || mn == "movsx") {
        if (!need(2)) ok = false;
        else {
            Opnd &d = ops[0], &x = ops[1]; int ssz = x.kind == K_REG ? x.size : x.size;
            if (d.kind != K_REG || d.size == 8 || (ssz != 8 && ssz != 16)) ok = a.fail("movzx レジスタ, byte / word の r/m で書いてください");
            else { a.opsize(d.size); a.mempfx(x); a.b(0x0F); a.b((uint8_t)((mn == "movzx" ? 0xB6 : 0xBE) + (ssz == 16))); ok = a.modrm(x, d.reg); }
        }
    } else if (mn == "jmp" || mn == "call") {
        bool call = mn == "call";
        if (!need(1)) ok = false;
        else {
            Opnd& t = ops[0];
            if (t.kind == K_FAR) {
                a.opsize(osz_def); a.b(call ? 0x9A : 0xEA);
                if (code32) a.w32((uint32_t)t.imm); else a.w16((uint32_t)t.imm);
                a.w16(t.far_seg);
            } else if (t.kind == K_IMM) {
                if (call) ok = a.branch({}, -1, {0xE8}, t);
                else ok = a.branch({}, 0xEB, {0xE9}, t);
            } else if (t.kind == K_REG || t.kind == K_MEM) {
                if (t.kw_far) { a.mempfx(t); a.b(0xFF); ok = a.modrm(t, call ? 3 : 5); }
                else { int sz = t.kind == K_REG ? t.size : (t.size ? t.size : osz_def); a.opsize(sz); a.mempfx(t); a.b(0xFF); ok = a.modrm(t, call ? 2 : 4); }
            } else ok = a.fail("行き先の書き方が違います");
        }
    } else if (mn.size() >= 2 && mn[0] == 'j' && cc_of(mn.substr(1)) >= 0) {
        if (!need(1)) ok = false;
        else { int cc = cc_of(mn.substr(1)); ok = a.branch({}, 0x70 + cc, {0x0F, (uint8_t)(0x80 + cc)}, ops[0]); }
    } else if (mn == "loop" || mn == "loope" || mn == "loopz" || mn == "loopne" || mn == "loopnz" || mn == "jcxz" || mn == "jecxz") {
        if (!need(1)) ok = false;
        else {
            int op = mn == "loop" ? 0xE2 : (mn == "loope" || mn == "loopz") ? 0xE1 : (mn == "loopne" || mn == "loopnz") ? 0xE0 : 0xE3;
            std::vector<uint8_t> p;
            if ((mn == "jecxz") != code32 && op == 0xE3) p.push_back(0x67);
            ok = a.branch(p, op, {}, ops[0]);
        }
    } else if (mn == "ret" || mn == "retn" || mn == "retf") {
        bool f = mn == "retf";
        if (n == 0) a.b(f ? 0xCB : 0xC3);
        else if (n == 1 && ops[0].kind == K_IMM) { a.b(f ? 0xCA : 0xC2); a.w16((uint32_t)ops[0].imm); }
        else ok = a.fail("ret の後は値（積んだものを捨てるバイト数）だけです");
    } else if (mn == "int") {
        if (!need(1) || ops[0].kind != K_IMM) ok = a.fail("int の番号を書いてください");
        else { a.b(0xCD); a.b((uint8_t)ops[0].imm); }
    } else if (mn == "hle") {
        if (!need(1) || ops[0].kind != K_IMM) ok = a.fail("番号を書いてください");
        else { a.b(0xF1); a.b((uint8_t)ops[0].imm); }
    } else if (mn == "in" || mn == "out") {
        bool in = mn == "in";
        if (!need(2)) ok = false;
        else {
            Opnd& acc = in ? ops[0] : ops[1]; Opnd& port = in ? ops[1] : ops[0];
            if (acc.kind != K_REG || acc.reg != 0) ok = a.fail("al / ax / eax を書いてください");
            else {
                if (acc.size != 8) a.opsize(acc.size);
                int w = acc.size == 8 ? 0 : 1;
                if (port.kind == K_REG && port.size == 16 && port.reg == 2) a.b((uint8_t)((in ? 0xEC : 0xEE) + w));
                else if (port.kind == K_IMM && port.imm >= 0 && port.imm <= 255) { a.b((uint8_t)((in ? 0xE4 : 0xE6) + w)); a.b((uint8_t)port.imm); }
                else ok = a.fail("ポートは dx か 00h〜0FFh です");
            }
        }
    } else if (mn.size() >= 4 && mn.compare(0, 3, "set") == 0 && cc_of(mn.substr(3)) >= 0) {
        if (!need(1)) ok = false;
        else { a.mempfx(ops[0]); a.b(0x0F); a.b((uint8_t)(0x90 + cc_of(mn.substr(3)))); ok = a.modrm(ops[0], 0); }
    } else if (mn == "bt" || mn == "bts" || mn == "btr" || mn == "btc") {
        int k = mn == "bt" ? 0 : mn == "bts" ? 1 : mn == "btr" ? 2 : 3;
        if (!need(2)) ok = false;
        else if (ops[1].kind == K_REG) ok = a.rm_reg((uint8_t)(0xA3 + k * 8 - 1), ops[0], ops[1], true);
        else if (ops[1].kind == K_IMM) {
            int sz = a.size_of(ops[0]);
            if (!sz || sz == 8) ok = a.fail("大きさ（word / dword）を付けてください");
            else { a.opsize(sz); a.mempfx(ops[0]); a.b(0x0F); a.b(0xBA); ok = a.modrm(ops[0], 4 + k); if (ok) a.b((uint8_t)ops[1].imm); }
        } else ok = a.fail("この組み合わせは書けません");
    } else if (mn == "bsf" || mn == "bsr") {
        if (!need(2) || ops[0].kind != K_REG) ok = a.fail("レジスタ, r/m で書いてください");
        else { a.opsize(ops[0].size); a.mempfx(ops[1]); a.b(0x0F); a.b(mn == "bsf" ? 0xBC : 0xBD); ok = a.modrm(ops[1], ops[0].reg); }
    } else if (mn == "shld" || mn == "shrd") {
        if (!need(3) || ops[1].kind != K_REG) ok = a.fail("r/m, レジスタ, 値 / cl で書いてください");
        else {
            bool cl = ops[2].kind == K_REG && ops[2].size == 8 && ops[2].reg == 1;
            a.opsize(ops[1].size); a.mempfx(ops[0]); a.b(0x0F);
            a.b((uint8_t)((mn == "shld" ? 0xA4 : 0xAC) + (cl ? 1 : 0)));
            ok = a.modrm(ops[0], ops[1].reg);
            if (ok && !cl) { if (ops[2].kind != K_IMM) ok = a.fail("値か cl を書いてください"); else a.b((uint8_t)ops[2].imm); }
        }
    } else if (mn == "arpl") {
        if (!need(2) || ops[1].kind != K_REG || ops[1].size != 16) ok = a.fail("arpl r/m16, レジスタ16 で書いてください");
        else { a.mempfx(ops[0]); a.b(0x63); ok = a.modrm(ops[0], ops[1].reg); }
    } else if (mn == "lar" || mn == "lsl") {
        if (!need(2) || ops[0].kind != K_REG) ok = a.fail("レジスタ, r/m で書いてください");
        else { a.opsize(ops[0].size); a.mempfx(ops[1]); a.b(0x0F); a.b(mn == "lar" ? 0x02 : 0x03); ok = a.modrm(ops[1], ops[0].reg); }
    } else if (mn == "sldt" || mn == "str" || mn == "lldt" || mn == "ltr" || mn == "verr" || mn == "verw" ||
               mn == "sgdt" || mn == "sidt" || mn == "lgdt" || mn == "lidt" || mn == "smsw" || mn == "lmsw" || mn == "invlpg") {
        static const char* const G[] = {"sldt", "str", "lldt", "ltr", "verr", "verw", "", "", "sgdt", "sidt", "lgdt", "lidt", "smsw", "", "lmsw", "invlpg"};
        int k = 0; for (int i = 0; i < 16; i++) if (mn == G[i]) k = i;
        if (!need(1)) ok = false;
        else { a.mempfx(ops[0]); a.b(0x0F); a.b(k < 8 ? 0x00 : 0x01); ok = a.modrm(ops[0], k & 7); }
    } else if (mn == "cmpxchg" || mn == "xadd") {
        if (!need(2) || ops[1].kind != K_REG) ok = a.fail("r/m, レジスタ で書いてください");
        else ok = a.rm_reg(mn == "cmpxchg" ? 0xB0 : 0xC0, ops[0], ops[1], true);
    } else if (mn == "bswap") {
        if (!need(1) || ops[0].kind != K_REG || ops[0].size != 32) ok = a.fail("32 ビットのレジスタを書いてください");
        else { a.b(0x0F); a.b((uint8_t)(0xC8 + ops[0].reg)); }
    } else if (mn == "enter") {
        if (!need(2) || ops[0].kind != K_IMM || ops[1].kind != K_IMM) ok = a.fail("enter 値, 値 で書いてください");
        else { a.b(0xC8); a.w16((uint32_t)ops[0].imm); a.b((uint8_t)ops[1].imm); }
    } else if (mn == "aam" || mn == "aad") {
        a.b(mn == "aam" ? 0xD4 : 0xD5);
        if (n == 0) a.b(10); else if (n == 1 && ops[0].kind == K_IMM) a.b((uint8_t)ops[0].imm); else ok = a.fail("値を 1 つ書いてください");
    } else if (mn == "esc") {
        if (n == 3 && ops[0].kind == K_IMM && ops[1].kind == K_IMM && ops_s[2].size() == 3 && ops_s[2][0] == 's' && ops_s[2][1] == 't' && isdigit((unsigned char)ops_s[2][2])) {
            a.b((uint8_t)(0xD8 + (ops[0].imm & 7))); a.b((uint8_t)(0xC0 | ((ops[1].imm & 7) << 3) | (ops_s[2][2] - '0')));
        } else if (n != 3 || ops[0].kind != K_IMM || ops[1].kind != K_IMM) ok = a.fail("esc 番号, 番号, [メモリ] で書いてください");
        else if (ops[2].kind == K_MEM) { a.mempfx(ops[2]); a.b((uint8_t)(0xD8 + (ops[0].imm & 7))); ok = a.modrm(ops[2], (int)(ops[1].imm & 7)); }
        else ok = a.fail("esc のレジスタの形は書けません");
    } else if (mn == "xlat" || mn == "xlatb") {
        if (n == 1 && ops[0].kind == K_MEM && ops[0].seg >= 0) { a.b(SEGPFX[ops[0].seg]); }
        a.b(0xD7);
    } else {
        struct S { const char* n; uint8_t b1, b2; int osz; };
        static const S tab[] = {
            {"nop", 0x90, 0, 0}, {"pause", 0xF3, 0x90, 0}, {"hlt", 0xF4, 0, 0}, {"cli", 0xFA, 0, 0}, {"sti", 0xFB, 0, 0},
            {"clc", 0xF8, 0, 0}, {"stc", 0xF9, 0, 0}, {"cmc", 0xF5, 0, 0}, {"cld", 0xFC, 0, 0}, {"std", 0xFD, 0, 0},
            {"cbw", 0x98, 0, 16}, {"cwde", 0x98, 0, 32}, {"cwd", 0x99, 0, 16}, {"cdq", 0x99, 0, 32},
            {"pushf", 0x9C, 0, 0}, {"popf", 0x9D, 0, 0}, {"pushfd", 0x9C, 0, 32}, {"popfd", 0x9D, 0, 32},
            {"pusha", 0x60, 0, 16}, {"popa", 0x61, 0, 16}, {"pushad", 0x60, 0, 32}, {"popad", 0x61, 0, 32},
            {"sahf", 0x9E, 0, 0}, {"lahf", 0x9F, 0, 0}, {"leave", 0xC9, 0, 0}, {"wait", 0x9B, 0, 0}, {"fwait", 0x9B, 0, 0},
            {"daa", 0x27, 0, 0}, {"das", 0x2F, 0, 0}, {"aaa", 0x37, 0, 0}, {"aas", 0x3F, 0, 0}, {"salc", 0xD6, 0, 0},
            {"int3", 0xCC, 0, 0}, {"into", 0xCE, 0, 0}, {"iret", 0xCF, 0, 16}, {"iretd", 0xCF, 0, 32},
            {"clts", 0x0F, 0x06, 0}, {"cpuid", 0x0F, 0xA2, 0}, {"rdtsc", 0x0F, 0x31, 0}, {"invd", 0x0F, 0x08, 0}, {"wbinvd", 0x0F, 0x09, 0},
            {"ud2", 0x0F, 0x0B, 0}, {"rdmsr", 0x0F, 0x32, 0}, {"wrmsr", 0x0F, 0x30, 0},
            {"movsb", 0xA4, 0, 0}, {"movsw", 0xA5, 0, 16}, {"movsd", 0xA5, 0, 32},
            {"cmpsb", 0xA6, 0, 0}, {"cmpsw", 0xA7, 0, 16}, {"cmpsd", 0xA7, 0, 32},
            {"stosb", 0xAA, 0, 0}, {"stosw", 0xAB, 0, 16}, {"stosd", 0xAB, 0, 32},
            {"lodsb", 0xAC, 0, 0}, {"lodsw", 0xAD, 0, 16}, {"lodsd", 0xAD, 0, 32},
            {"scasb", 0xAE, 0, 0}, {"scasw", 0xAF, 0, 16}, {"scasd", 0xAF, 0, 32},
            {"insb", 0x6C, 0, 0}, {"insw", 0x6D, 0, 16}, {"insd", 0x6D, 0, 32},
            {"outsb", 0x6E, 0, 0}, {"outsw", 0x6F, 0, 16}, {"outsd", 0x6F, 0, 32},
        };
        bool found = false;
        for (auto& e : tab) if (mn == e.n) {
            found = true;
            if (!need(0)) { ok = false; break; }
            if (e.osz) a.opsize(e.osz);
            a.b(e.b1); if (e.b2) a.b(e.b2);
            break;
        }
        if (!found) ok = a.fail("知らない命令です: " + mn);
    }
    (void)simple;
    if (!ok || !a.err.empty()) { if (err) *err = a.err.empty() ? "書けません" : a.err; return -1; }
    if ((int)a.o.size() > max) { if (err) *err = "長すぎます"; return -1; }
    for (size_t i = 0; i < a.o.size(); i++) out[i] = a.o[i];
    return (int)a.o.size();
}
