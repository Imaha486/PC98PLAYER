// SPDX-License-Identifier: MIT
// -----------------------------------------------------------------------------
//  debugger.cpp  --  デバッガの中身（debugger.h）
// -----------------------------------------------------------------------------
#include "debugger.h"
#include "machine.h"
#include "memio.h"
#include "disasm86.h"
#include <algorithm>

bool g_dbgr_paused = false;
extern bool g_dbgr_armed;   // cpu.cpp

namespace {
bool s_open = false;
std::vector<uint32_t> s_bp;          // ブレークポイント（線形アドレス）
bool s_temp_on = false;              // ステップオーバー・カーソルまでの一時停止
uint32_t s_temp = 0;
bool s_skip_on = false;              // 動かし始めの 1 命令目は止めない（今いる場所のブレークポイント）
uint32_t s_skip = 0;

void rearm() { g_dbgr_armed = s_open && (!s_bp.empty() || s_temp_on); }
}

// cpu.cpp から（止める場所があるときだけ、命令の頭で呼ばれる）
bool dbgr_hit(uint32_t lin) {
    if (s_skip_on) { s_skip_on = false; if (lin == s_skip) return false; }
    bool hit = (s_temp_on && lin == s_temp) || std::find(s_bp.begin(), s_bp.end(), lin) != s_bp.end();
    if (!hit) return false;
    s_temp_on = false; rearm();
    g_dbgr_paused = true;
    return true;
}

void dbgr_open(bool open) {
    s_open = open;
    if (!open) { s_temp_on = false; g_dbgr_paused = false; }
    rearm();
}
bool dbgr_is_open() { return s_open; }
void dbgr_pause() { g_dbgr_paused = true; }
void dbgr_resume(Machine* m) {
    if (!g_dbgr_paused) return;
    s_skip_on = true; s_skip = dbgr_cs_lin(m);
    g_dbgr_paused = false;
    rearm();
    if (!g_dbgr_armed) s_skip_on = false;   // 止める場所が無い: 飛ばすものも無い
}
void dbgr_run_to(Machine* m, uint32_t lin) {
    s_temp_on = true; s_temp = lin & g_addr_mask;
    rearm();
    dbgr_resume(m);
    if (!g_dbgr_paused) {}   // 動いている
}
void dbgr_step_into(Machine* m) {
    if (!g_dbgr_paused) return;
    machine_debug_step(m);
}
void dbgr_step_over(Machine* m) {
    if (!g_dbgr_paused) return;
    uint32_t lin = dbgr_cs_lin(m);
    uint8_t code[16]; dbgr_read(m, lin, code, 16);
    Disasm86 d; disasm86(code, 16, dbgr_code32(m), m->cpu.ip, &d);
    if (!d.step_over) { machine_debug_step(m); return; }
    uint32_t base = dbgr_seg_base(m, CS_);
    uint32_t nip = (m->cpu.ip + (uint32_t)d.len) & (dbgr_code32(m) ? 0xFFFFFFFFu : 0xFFFFu);
    dbgr_run_to(m, base + nip);
}
void dbgr_on_reboot() { s_temp_on = false; s_skip_on = false; rearm(); }

void dbgr_bp_toggle(uint32_t lin) {
    lin &= g_addr_mask;
    auto it = std::find(s_bp.begin(), s_bp.end(), lin);
    if (it != s_bp.end()) s_bp.erase(it); else s_bp.push_back(lin);
    rearm();
}
bool dbgr_bp_has(uint32_t lin) { return std::find(s_bp.begin(), s_bp.end(), lin & g_addr_mask) != s_bp.end(); }
void dbgr_bp_clear() { s_bp.clear(); rearm(); }
const std::vector<uint32_t>& dbgr_bp_list() { return s_bp; }

uint32_t dbgr_seg_base(Machine* m, int seg) { return cpu_seg_base(&m->cpu, seg); }
bool dbgr_code32(Machine* m) { return cpu_code32(&m->cpu); }
uint32_t dbgr_cs_lin(Machine* m) { return (dbgr_seg_base(m, CS_) + m->cpu.ip) & g_addr_mask; }

uint8_t dbgr_peek(Machine* m, uint32_t lin) {
    lin &= g_addr_mask;
    if (lin < m->ram_size) {
        if (uint8_t* p = up_rd(lin)) return p[lin & 0x3FFF];   // 256 色の窓・EMS など（CPU から見えるもの）
        return m->ram[lin];
    }
    return 0xFF;
}
void dbgr_read(Machine* m, uint32_t lin, uint8_t* out, int n) { for (int i = 0; i < n; i++) out[i] = dbgr_peek(m, lin + (uint32_t)i); }
void dbgr_poke(Machine* m, uint32_t lin, uint8_t v) {
    lin &= g_addr_mask;
    if (lin >= 0xE8000 && lin < 0x100000) { m->ram[lin] = v; return; }   // ROM（BIOS の入口など）も書き換えられるように
    mem_wb(m, lin, v);
}
