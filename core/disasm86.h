// SPDX-License-Identifier: MIT
// -----------------------------------------------------------------------------
//  disasm86.h  --  x86（8086〜386）の逆アセンブラと、小さなアセンブラ（デバッガ用）
//
//  表記は Intel 形式（NASM に近い）。数値は 16 進で、末尾に h を付ける（先頭が A〜F なら 0 を前に付ける）。
//    mov ax, 1234h / mov byte [es:di+10h], 0FFh / jmp 0123h / call far 1234h:5678h
//  アセンブラは同じ表記を読む。数値は h が無くても 16 進として読む（デバッガの習わし）。
// -----------------------------------------------------------------------------
#pragma once
#include <stdint.h>
#include <string>

struct Disasm86 {
    int      len = 0;            // 命令の長さ（バイト）
    char     text[112] = {};     // 命令の文字列
    // ステップオーバーで次の命令に一時停止を置くもの（CALL・INT・REP の付いた文字列命令・LOOP）
    bool     step_over = false;
    bool     has_target = false; // 近い分岐の行き先（オフセット）を持つ
    uint32_t target = 0;
};

// code: 命令のバイト（avail バイト読める）。code32: 32 ビットのコード。ip: この命令のオフセット
// 読めない（avail が足りない）ときも、分かった分だけで len >= 1 を返す
int disasm86(const uint8_t* code, int avail, bool code32, uint32_t ip, Disasm86* out);

// 1 行のアセンブル。成功したら out にバイトを入れて長さを返す。失敗したら -1（err に理由）
//  ・「90 90」「9090」のような 16 進の並び（2 桁ずつ）は、そのまま機械語として書く
//  ・「db 90, 0CDh, 21h」も機械語
int asm86(const std::string& line, bool code32, uint32_t ip, uint8_t* out, int max, std::string* err);
