// SPDX-License-Identifier: MIT
// -----------------------------------------------------------------------------
//  disasm86.cpp  --  x86（8086〜386）の逆アセンブラ（デバッガ用）
//  アセンブラは asm86.cpp
// -----------------------------------------------------------------------------
#include "disasm86.h"
#include <stdio.h>
#include <string.h>
#include <string>

namespace {

const char* const R8[8]  = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
const char* const R16[8] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
const char* const R32[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
const char* const SR[8]  = {"es", "cs", "ss", "ds", "fs", "gs", "?6", "?7"};
const char* const CC[16] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};
const char* const ALU[8] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
const char* const SHF[8] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};

// 16 進（末尾に h。先頭が文字なら 0 を付ける）
std::string hx(uint32_t v) {
    char b[16]; snprintf(b, sizeof b, "%X", v);
    std::string s = b;
    if (s[0] >= 'A') s = "0" + s;
    return s + "h";
}
std::string shx(int32_t v) {   // 符号付き（+/- 付き。変位）
    if (v < 0) return "-" + hx((uint32_t)(-(int64_t)v));
    return "+" + hx((uint32_t)v);
}

struct Dec {
    const uint8_t* b; int n; int p = 0; bool bad = false;
    bool c32, o32, a32;
    int seg = -1;          // セグメントの上書き（ES..GS）
    bool seg_used = false; // 上書きをオペランドに書いた
    int rep = 0;           // F2 / F3
    bool lock = false;
    uint32_t ip;
    // ModR/M
    bool have_m = false; uint8_t mod = 0, reg = 0, rm = 0;
    std::string mem;       // メモリのとき "[...]"（サイズ無し）

    uint8_t u8() { if (p >= n) { bad = true; return 0; } return b[p++]; }
    uint16_t u16() { uint16_t lo = u8(); return (uint16_t)(lo | (u8() << 8)); }
    uint32_t u32() { uint32_t lo = u16(); return lo | ((uint32_t)u16() << 16); }
    uint32_t imm(int sz) { return sz == 8 ? u8() : sz == 16 ? u16() : u32(); }
    int osz() const { return o32 ? 32 : 16; }

    void modrm() {
        uint8_t x = u8();
        have_m = true; mod = x >> 6; reg = (x >> 3) & 7; rm = x & 7;
        if (mod == 3) return;
        std::string s;
        int32_t disp = 0; bool has_disp = false;
        if (!a32) {
            static const char* const B16[8] = {"bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "bp", "bx"};
            if (mod == 0 && rm == 6) { s = hx(u16()); }
            else {
                s = B16[rm];
                if (mod == 1) { disp = (int8_t)u8(); has_disp = true; }
                else if (mod == 2) { disp = (int16_t)u16(); has_disp = true; }
            }
        } else {
            if (rm == 4) {   // SIB
                uint8_t sib = u8();
                int sc = sib >> 6, ix = (sib >> 3) & 7, bs = sib & 7;
                if (bs == 5 && mod == 0) { s = ""; disp = (int32_t)u32(); has_disp = true; }
                else s = R32[bs];
                if (ix != 4) {
                    if (!s.empty()) s += "+";
                    s += R32[ix];
                    if (sc) { s += "*"; s += (char)('0' + (1 << sc)); }
                }
                if (mod == 1) { disp = (int8_t)u8(); has_disp = true; }
                else if (mod == 2) { disp = (int32_t)u32(); has_disp = true; }
                if (s.empty()) { s = hx((uint32_t)disp); has_disp = false; }
            } else if (mod == 0 && rm == 5) { s = hx(u32()); }
            else {
                s = R32[rm];
                if (mod == 1) { disp = (int8_t)u8(); has_disp = true; }
                else if (mod == 2) { disp = (int32_t)u32(); has_disp = true; }
            }
        }
        if (has_disp && disp != 0) s += shx(disp);
        mem = "[" + std::string(seg >= 0 ? SR[seg] : "") + (seg >= 0 ? ":" : "") + s + "]";
        seg_used = true;
    }
    // r/m オペランド（sz: 8/16/32。sized: メモリのとき大きさを書く）
    std::string rmop(int sz, bool sized) {
        if (mod == 3) return sz == 8 ? R8[rm] : sz == 16 ? R16[rm] : R32[rm];
        if (!sized) return mem;
        return std::string(sz == 8 ? "byte " : sz == 16 ? "word " : sz == 32 ? "dword " : sz == 48 ? "fword " : sz == 64 ? "qword " : "") + mem;
    }
    std::string regop(int sz) const { return sz == 8 ? R8[reg] : sz == 16 ? R16[reg] : R32[reg]; }
    static std::string rn(int sz, int i) { return sz == 8 ? R8[i] : sz == 16 ? R16[i] : R32[i]; }
    std::string moffs() {   // A0..A3 の番地
        std::string a = a32 ? hx(u32()) : hx(u16());
        seg_used = true;
        return "[" + std::string(seg >= 0 ? SR[seg] : "") + (seg >= 0 ? ":" : "") + a + "]";
    }
    uint32_t next_ip() const { return ip + (uint32_t)p; }
    uint32_t mask_ip(uint32_t v) const { return o32 ? v : (v & 0xFFFF); }
};

}  // namespace

int disasm86(const uint8_t* code, int avail, bool code32, uint32_t ip, Disasm86* out) {
    Dec d; d.b = code; d.n = avail; d.c32 = code32; d.o32 = code32; d.a32 = code32; d.ip = ip;
    std::string t;
    out->step_over = false; out->has_target = false; out->target = 0;
    uint8_t op = 0;
    for (int k = 0; k < 15; k++) {
        op = d.u8();
        if (d.bad) break;
        switch (op) {
        case 0x26: d.seg = 0; continue;
        case 0x2E: d.seg = 1; continue;
        case 0x36: d.seg = 2; continue;
        case 0x3E: d.seg = 3; continue;
        case 0x64: d.seg = 4; continue;
        case 0x65: d.seg = 5; continue;
        case 0x66: d.o32 = !code32; continue;
        case 0x67: d.a32 = !code32; continue;
        case 0xF0: d.lock = true; continue;
        case 0xF2: case 0xF3: d.rep = op; continue;
        }
        break;
    }
    int vs = d.osz();
    auto rel8 = [&]() { int8_t r = (int8_t)d.u8(); uint32_t tg = d.mask_ip(d.next_ip() + (uint32_t)(int32_t)r); out->has_target = true; out->target = tg; return hx(tg); };
    auto relv = [&]() { int32_t r = d.o32 ? (int32_t)d.u32() : (int16_t)d.u16(); uint32_t tg = d.mask_ip(d.next_ip() + (uint32_t)r); out->has_target = true; out->target = tg; return hx(tg); };
    auto two = [&](const char* m, const std::string& a, const std::string& b2) { t = std::string(m) + " " + a + ", " + b2; };
    auto one = [&](const char* m, const std::string& a) { t = std::string(m) + " " + a; };
    bool strop = false;   // 文字列命令（REP を前に書く）
    bool inv = false;     // 無い命令（1 バイトの db として示す）

    if (op < 0x40 && (op & 7) < 6) {   // ALU
        const char* m = ALU[op >> 3];
        int sz = (op & 1) ? vs : 8;
        switch (op & 7) {
        case 0: case 1: d.modrm(); two(m, d.rmop(sz, false), d.regop(sz)); break;
        case 2: case 3: d.modrm(); two(m, d.regop(sz), d.rmop(sz, false)); break;
        case 4: two(m, "al", hx(d.u8())); break;
        case 5: two(m, d.o32 ? "eax" : "ax", hx(d.imm(vs))); break;
        }
    } else switch (op) {
    case 0x06: case 0x0E: case 0x16: case 0x1E: one("push", SR[op >> 3]); break;
    case 0x07: case 0x17: case 0x1F: one("pop", SR[op >> 3]); break;
    case 0x27: t = "daa"; break;
    case 0x2F: t = "das"; break;
    case 0x37: t = "aaa"; break;
    case 0x3F: t = "aas"; break;
    case 0x0F: {
        uint8_t o2 = d.u8();
        if (o2 >= 0x80 && o2 <= 0x8F) { t = std::string("j") + CC[o2 & 15] + " near " + relv(); break; }
        if (o2 >= 0x90 && o2 <= 0x9F) { d.modrm(); t = std::string("set") + CC[o2 & 15] + " " + d.rmop(8, true); break; }
        if (o2 >= 0xC8 && o2 <= 0xCF) { one("bswap", R32[o2 & 7]); break; }
        switch (o2) {
        case 0x00: {
            static const char* const G6[8] = {"sldt", "str", "lldt", "ltr", "verr", "verw", nullptr, nullptr};
            d.modrm(); if (!G6[d.reg]) { inv = true; break; } one(G6[d.reg], d.rmop(16, true)); break; }
        case 0x01: {
            static const char* const G7[8] = {"sgdt", "sidt", "lgdt", "lidt", "smsw", nullptr, "lmsw", "invlpg"};
            d.modrm(); if (!G7[d.reg]) { inv = true; break; }
            one(G7[d.reg], (d.reg == 4 || d.reg == 6) ? d.rmop(16, true) : d.rmop(0, false)); break; }
        case 0x02: d.modrm(); two("lar", d.regop(vs), d.rmop(16, false)); break;
        case 0x03: d.modrm(); two("lsl", d.regop(vs), d.rmop(16, false)); break;
        case 0x06: t = "clts"; break;
        case 0x08: t = "invd"; break;
        case 0x09: t = "wbinvd"; break;
        case 0x0B: t = "ud2"; break;
        case 0x20: d.modrm(); two("mov", R32[d.rm], "cr" + std::to_string(d.reg)); break;
        case 0x21: d.modrm(); two("mov", R32[d.rm], "dr" + std::to_string(d.reg)); break;
        case 0x22: d.modrm(); two("mov", "cr" + std::to_string(d.reg), R32[d.rm]); break;
        case 0x23: d.modrm(); two("mov", "dr" + std::to_string(d.reg), R32[d.rm]); break;
        case 0x30: t = "wrmsr"; break;
        case 0x31: t = "rdtsc"; break;
        case 0x32: t = "rdmsr"; break;
        case 0xA0: one("push", "fs"); break;
        case 0xA1: one("pop", "fs"); break;
        case 0xA2: t = "cpuid"; break;
        case 0xA8: one("push", "gs"); break;
        case 0xA9: one("pop", "gs"); break;
        case 0xA3: d.modrm(); two("bt", d.rmop(vs, false), d.regop(vs)); break;
        case 0xAB: d.modrm(); two("bts", d.rmop(vs, false), d.regop(vs)); break;
        case 0xB3: d.modrm(); two("btr", d.rmop(vs, false), d.regop(vs)); break;
        case 0xBB: d.modrm(); two("btc", d.rmop(vs, false), d.regop(vs)); break;
        case 0xA4: case 0xAC: d.modrm(); { std::string a = d.rmop(vs, false), r = d.regop(vs); t = std::string(o2 == 0xA4 ? "shld " : "shrd ") + a + ", " + r + ", " + hx(d.u8()); } break;
        case 0xA5: case 0xAD: d.modrm(); t = std::string(o2 == 0xA5 ? "shld " : "shrd ") + d.rmop(vs, false) + ", " + d.regop(vs) + ", cl"; break;
        case 0xAF: d.modrm(); two("imul", d.regop(vs), d.rmop(vs, false)); break;
        case 0xB0: d.modrm(); two("cmpxchg", d.rmop(8, false), d.regop(8)); break;
        case 0xB1: d.modrm(); two("cmpxchg", d.rmop(vs, false), d.regop(vs)); break;
        case 0xB2: d.modrm(); if (d.mod == 3) { inv = true; break; } two("lss", d.regop(vs), d.rmop(0, false)); break;
        case 0xB4: d.modrm(); if (d.mod == 3) { inv = true; break; } two("lfs", d.regop(vs), d.rmop(0, false)); break;
        case 0xB5: d.modrm(); if (d.mod == 3) { inv = true; break; } two("lgs", d.regop(vs), d.rmop(0, false)); break;
        case 0xB6: d.modrm(); two("movzx", d.regop(vs), d.rmop(8, true)); break;
        case 0xB7: d.modrm(); two("movzx", d.regop(vs), d.rmop(16, true)); break;
        case 0xBE: d.modrm(); two("movsx", d.regop(vs), d.rmop(8, true)); break;
        case 0xBF: d.modrm(); two("movsx", d.regop(vs), d.rmop(16, true)); break;
        case 0xBA: {
            static const char* const G8[8] = {nullptr, nullptr, nullptr, nullptr, "bt", "bts", "btr", "btc"};
            d.modrm(); if (!G8[d.reg]) { inv = true; break; }
            std::string a = d.rmop(vs, true); two(G8[d.reg], a, hx(d.u8())); break; }
        case 0xBC: d.modrm(); two("bsf", d.regop(vs), d.rmop(vs, false)); break;
        case 0xBD: d.modrm(); two("bsr", d.regop(vs), d.rmop(vs, false)); break;
        case 0xC0: d.modrm(); two("xadd", d.rmop(8, false), d.regop(8)); break;
        case 0xC1: d.modrm(); two("xadd", d.rmop(vs, false), d.regop(vs)); break;
        default: inv = true; break;
        }
        break; }
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: one("inc", Dec::rn(vs, op & 7)); break;
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: one("dec", Dec::rn(vs, op & 7)); break;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: one("push", Dec::rn(vs, op & 7)); break;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F: one("pop", Dec::rn(vs, op & 7)); break;
    case 0x60: t = d.o32 ? "pushad" : "pusha"; break;
    case 0x61: t = d.o32 ? "popad" : "popa"; break;
    case 0x62: d.modrm(); if (d.mod == 3) { inv = true; break; } two("bound", d.regop(vs), d.rmop(0, false)); break;
    case 0x63: d.modrm(); two("arpl", d.rmop(16, false), R16[d.reg]); break;
    case 0x68: one("push", std::string(d.o32 ? "dword " : "word ") + hx(d.imm(vs))); break;
    case 0x6A: { int8_t v = (int8_t)d.u8(); one("push", std::string(d.o32 ? "dword " : "word ") + (v < 0 ? "-" + hx((uint32_t)(-v)) : hx((uint32_t)v))); break; }
    case 0x69: case 0x6B: {
        d.modrm(); std::string a = d.regop(vs), b2 = d.rmop(vs, false);
        uint32_t iv; if (op == 0x6B) { int8_t v = (int8_t)d.u8(); iv = (uint32_t)(int32_t)v; t = "imul " + a + ", " + b2 + ", " + (v < 0 ? "-" + hx((uint32_t)(-v)) : hx((uint32_t)v)); }
        else { iv = d.imm(vs); t = "imul " + a + ", " + b2 + ", " + hx(iv); }
        break; }
    case 0x6C: t = "insb"; strop = true; break;
    case 0x6D: t = d.o32 ? "insd" : "insw"; strop = true; break;
    case 0x6E: t = "outsb"; strop = true; break;
    case 0x6F: t = d.o32 ? "outsd" : "outsw"; strop = true; break;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
        t = std::string("j") + CC[op & 15] + " " + rel8(); break;
    case 0x80: case 0x82: d.modrm(); { std::string a = d.rmop(8, true); two(ALU[d.reg], a, hx(d.u8())); } break;
    case 0x81: d.modrm(); { std::string a = d.rmop(vs, true); two(ALU[d.reg], a, hx(d.imm(vs))); } break;
    case 0x83: d.modrm(); { std::string a = d.rmop(vs, true); int8_t v = (int8_t)d.u8(); two(ALU[d.reg], a, v < 0 ? "-" + hx((uint32_t)(-v)) : hx((uint32_t)v)); } break;
    case 0x84: d.modrm(); two("test", d.rmop(8, false), d.regop(8)); break;
    case 0x85: d.modrm(); two("test", d.rmop(vs, false), d.regop(vs)); break;
    case 0x86: d.modrm(); two("xchg", d.rmop(8, false), d.regop(8)); break;
    case 0x87: d.modrm(); two("xchg", d.rmop(vs, false), d.regop(vs)); break;
    case 0x88: d.modrm(); two("mov", d.rmop(8, false), d.regop(8)); break;
    case 0x89: d.modrm(); two("mov", d.rmop(vs, false), d.regop(vs)); break;
    case 0x8A: d.modrm(); two("mov", d.regop(8), d.rmop(8, false)); break;
    case 0x8B: d.modrm(); two("mov", d.regop(vs), d.rmop(vs, false)); break;
    case 0x8C: d.modrm(); if (d.reg > 5) { inv = true; break; } two("mov", d.mod == 3 ? Dec::rn(vs, d.rm) : d.rmop(16, false), SR[d.reg]); break;
    case 0x8D: d.modrm(); if (d.mod == 3) { inv = true; break; } two("lea", d.regop(vs), d.rmop(0, false)); break;
    case 0x8E: d.modrm(); if (d.reg > 5 || d.reg == 1) { inv = true; break; } two("mov", SR[d.reg], d.rmop(16, false)); break;
    case 0x8F: d.modrm(); if (d.reg) { inv = true; break; } one("pop", d.rmop(vs, true)); break;
    case 0x90: t = d.rep == 0xF3 ? "pause" : "nop"; if (d.rep == 0xF3) d.rep = 0; break;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: two("xchg", d.o32 ? "eax" : "ax", Dec::rn(vs, op & 7)); break;
    case 0x98: t = d.o32 ? "cwde" : "cbw"; break;
    case 0x99: t = d.o32 ? "cdq" : "cwd"; break;
    case 0x9A: { uint32_t off = d.imm(vs); uint16_t sg = d.u16(); t = "call far " + hx(sg) + ":" + hx(off); out->step_over = true; break; }
    case 0x9B: t = "wait"; break;
    case 0x9C: t = d.o32 ? "pushfd" : "pushf"; break;
    case 0x9D: t = d.o32 ? "popfd" : "popf"; break;
    case 0x9E: t = "sahf"; break;
    case 0x9F: t = "lahf"; break;
    case 0xA0: two("mov", "al", d.moffs()); break;
    case 0xA1: two("mov", d.o32 ? "eax" : "ax", d.moffs()); break;
    case 0xA2: { std::string a = d.moffs(); two("mov", a, "al"); break; }
    case 0xA3: { std::string a = d.moffs(); two("mov", a, d.o32 ? "eax" : "ax"); break; }
    case 0xA4: t = "movsb"; strop = true; break;
    case 0xA5: t = d.o32 ? "movsd" : "movsw"; strop = true; break;
    case 0xA6: t = "cmpsb"; strop = true; break;
    case 0xA7: t = d.o32 ? "cmpsd" : "cmpsw"; strop = true; break;
    case 0xA8: two("test", "al", hx(d.u8())); break;
    case 0xA9: two("test", d.o32 ? "eax" : "ax", hx(d.imm(vs))); break;
    case 0xAA: t = "stosb"; strop = true; break;
    case 0xAB: t = d.o32 ? "stosd" : "stosw"; strop = true; break;
    case 0xAC: t = "lodsb"; strop = true; break;
    case 0xAD: t = d.o32 ? "lodsd" : "lodsw"; strop = true; break;
    case 0xAE: t = "scasb"; strop = true; break;
    case 0xAF: t = d.o32 ? "scasd" : "scasw"; strop = true; break;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: two("mov", R8[op & 7], hx(d.u8())); break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: two("mov", Dec::rn(vs, op & 7), hx(d.imm(vs))); break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        d.modrm(); int sz = (op & 1) ? vs : 8;
        std::string a = d.rmop(sz, true);
        std::string c = (op <= 0xC1) ? hx(d.u8()) : (op <= 0xD1) ? "1" : "cl";
        two(SHF[d.reg], a, c); break; }
    case 0xC2: one("ret", hx(d.u16())); break;
    case 0xC3: t = "ret"; break;
    case 0xC4: d.modrm(); if (d.mod == 3) { inv = true; break; } two("les", d.regop(vs), d.rmop(0, false)); break;
    case 0xC5: d.modrm(); if (d.mod == 3) { inv = true; break; } two("lds", d.regop(vs), d.rmop(0, false)); break;
    case 0xC6: d.modrm(); if (d.reg) { inv = true; break; } { std::string a = d.rmop(8, true); two("mov", a, hx(d.u8())); } break;
    case 0xC7: d.modrm(); if (d.reg) { inv = true; break; } { std::string a = d.rmop(vs, true); two("mov", a, hx(d.imm(vs))); } break;
    case 0xC8: { uint16_t a = d.u16(); uint8_t l = d.u8(); two("enter", hx(a), hx(l)); break; }
    case 0xC9: t = "leave"; break;
    case 0xCA: one("retf", hx(d.u16())); break;
    case 0xCB: t = "retf"; break;
    case 0xCC: t = "int3"; out->step_over = true; break;
    case 0xCD: one("int", hx(d.u8())); out->step_over = true; break;
    case 0xCE: t = "into"; out->step_over = true; break;
    case 0xCF: t = d.o32 ? "iretd" : "iret"; break;
    case 0xD4: { uint8_t v = d.u8(); t = v == 10 ? "aam" : "aam " + hx(v); break; }
    case 0xD5: { uint8_t v = d.u8(); t = v == 10 ? "aad" : "aad " + hx(v); break; }
    case 0xD6: t = "salc"; break;
    case 0xD7: d.seg_used = true; t = d.seg >= 0 ? std::string("xlat [") + SR[d.seg] + ":bx]" : "xlatb"; break;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
        // 数値演算プロセッサの命令（名前は付けず、ESC 番号と ModR/M で示す）
        d.modrm();
        char b[32]; snprintf(b, sizeof b, "esc %d, %d,", op & 7, d.reg);
        t = std::string(b) + " " + d.rmop(0, false);
        if (d.mod == 3) { snprintf(b, sizeof b, "esc %d, %d, st%d", op & 7, d.reg, d.rm); t = b; }
        break; }
    case 0xE0: t = std::string("loopne ") + rel8(); out->step_over = true; break;
    case 0xE1: t = std::string("loope ") + rel8(); out->step_over = true; break;
    case 0xE2: t = std::string("loop ") + rel8(); out->step_over = true; break;
    case 0xE3: t = std::string(d.a32 ? "jecxz " : "jcxz ") + rel8(); break;
    case 0xE4: two("in", "al", hx(d.u8())); break;
    case 0xE5: two("in", d.o32 ? "eax" : "ax", hx(d.u8())); break;
    case 0xE6: { std::string p = hx(d.u8()); two("out", p, "al"); break; }
    case 0xE7: { std::string p = hx(d.u8()); two("out", p, d.o32 ? "eax" : "ax"); break; }
    case 0xE8: t = "call " + relv(); out->step_over = true; break;
    case 0xE9: t = "jmp near " + relv(); break;
    case 0xEA: { uint32_t off = d.imm(vs); uint16_t sg = d.u16(); t = "jmp far " + hx(sg) + ":" + hx(off); break; }
    case 0xEB: t = "jmp short " + rel8(); break;
    case 0xEC: two("in", "al", "dx"); break;
    case 0xED: two("in", d.o32 ? "eax" : "ax", "dx"); break;
    case 0xEE: two("out", "dx", "al"); break;
    case 0xEF: two("out", "dx", d.o32 ? "eax" : "ax"); break;
    case 0xF1: {   // PC98PLAYER の BIOS・MS-DOS の入口（F1 xx）
        uint8_t n = d.u8(); t = "hle " + hx(n); break; }
    case 0xF4: t = "hlt"; break;
    case 0xF5: t = "cmc"; break;
    case 0xF6: case 0xF7: {
        d.modrm(); int sz = op == 0xF6 ? 8 : vs;
        static const char* const G3[8] = {"test", "test", "not", "neg", "mul", "imul", "div", "idiv"};
        std::string a = d.rmop(sz, true);
        if (d.reg < 2) two("test", a, hx(d.imm(sz)));
        else one(G3[d.reg], a);
        break; }
    case 0xF8: t = "clc"; break;
    case 0xF9: t = "stc"; break;
    case 0xFA: t = "cli"; break;
    case 0xFB: t = "sti"; break;
    case 0xFC: t = "cld"; break;
    case 0xFD: t = "std"; break;
    case 0xFE: d.modrm(); if (d.reg < 2) one(d.reg ? "dec" : "inc", d.rmop(8, true)); else inv = true; break;
    case 0xFF: {
        d.modrm();
        switch (d.reg) {
        case 0: one("inc", d.rmop(vs, true)); break;
        case 1: one("dec", d.rmop(vs, true)); break;
        case 2: one("call", d.rmop(vs, true)); out->step_over = true; break;
        case 3: if (d.mod == 3) { inv = true; break; } one("call far", d.rmop(0, false)); out->step_over = true; break;
        case 4: one("jmp", d.rmop(vs, true)); break;
        case 5: if (d.mod == 3) { inv = true; break; } one("jmp far", d.rmop(0, false)); break;
        case 6: one("push", d.rmop(vs, true)); break;
        default: inv = true; break;
        }
        break; }
    default:
        inv = true;
        break;
    }
    if (strop) {
        if (d.seg >= 0 && (op == 0xA4 || op == 0xA5 || op == 0xA6 || op == 0xA7 || op == 0xAC || op == 0xAD || op == 0x6E || op == 0x6F))
            t = std::string(SR[d.seg]) + " " + t;   // 読み出し側のセグメントの上書き
        d.seg_used = true;
        if (d.rep) { t = std::string(d.rep == 0xF3 ? ((op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) ? "repe " : "rep ") : "repne ") + t; out->step_over = true; }
        if (d.a32 != code32) t = std::string(d.a32 ? "a32 " : "a16 ") + t;
    } else if (d.rep) t = std::string(d.rep == 0xF3 ? "rep " : "repne ") + t;   // 意味の無い REP（そのまま書く）
    if (d.seg >= 0 && !d.seg_used) t = std::string(SR[d.seg]) + " " + t;   // 意味の無いセグメントの上書き
    if (d.lock) t = "lock " + t;
    if (inv || d.bad) {   // 無い命令・途中で読めなくなった
        d.p = d.n > 0 ? 1 : 0; t = "db " + (d.n > 0 ? hx(code[0]) : std::string("?"));
        out->step_over = false; out->has_target = false;
    }
    out->len = d.p > 0 ? d.p : 1;
    snprintf(out->text, sizeof out->text, "%s", t.c_str());
    return out->len;
}
