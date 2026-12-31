// SPDX-License-Identifier: MIT
// -----------------------------------------------------------------------------
//  debugger.h  --  デバッガの中身（止める・1 命令ずつ進める・ブレークポイント）
//
//  デバッガの窓を開いていない間は、CPU は何も確かめない（g_dbgr_armed が立たない）。
//  窓を開いていても、止める場所（ブレークポイント・ステップオーバーの戻り先）が無ければ立たない。
//  番地はすべて線形アドレス（リアルモードなら セグメント*16+オフセット）。
// -----------------------------------------------------------------------------
#pragma once
#include <stdint.h>
#include <vector>

struct Machine;

extern bool g_dbgr_armed;    // CPU が命令ごとに止める場所を確かめる
extern bool g_dbgr_paused;   // デバッガで止めている（エミュレーションを進めない）

void dbgr_open(bool open);                  // デバッガの窓を開いた / 閉じた（閉じると止める場所を確かめなくなり、止めていれば動かす）
bool dbgr_is_open();
void dbgr_pause();                          // 今すぐ止める（次の区切りで）
void dbgr_resume(Machine* m);               // 動かす（今止まっている場所のブレークポイントは 1 回飛ばす）
void dbgr_run_to(Machine* m, uint32_t lin); // その番地まで動かす
void dbgr_step_into(Machine* m);            // 1 命令（割込みに入るときはその入口まで）
void dbgr_step_over(Machine* m);            // CALL・INT・REP・LOOP は戻るまで動かす。それ以外は 1 命令
void dbgr_on_reboot();                      // プログラムの再起動・ステートの読み込みのあと

void dbgr_bp_toggle(uint32_t lin);
bool dbgr_bp_has(uint32_t lin);
void dbgr_bp_clear();
const std::vector<uint32_t>& dbgr_bp_list();

uint32_t dbgr_cs_lin(Machine* m);           // CS:IP の線形アドレス
bool dbgr_code32(Machine* m);
uint32_t dbgr_seg_base(Machine* m, int seg);
// 線形アドレスのバイトを読む（メモリの入口を通さない。読めない所は FFh）
uint8_t dbgr_peek(Machine* m, uint32_t lin);
void dbgr_read(Machine* m, uint32_t lin, uint8_t* out, int n);
// 書く（VRAM なども、CPU が書いたときと同じに扱う）
void dbgr_poke(Machine* m, uint32_t lin, uint8_t v);
