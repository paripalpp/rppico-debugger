/* 書き込んだイメージをプローブ自身のフラッシュに保存しておく */
#pragma once
#include <stdint.h>

/* 直前の g4 セッションで書いたページをターゲットから読み出して保存する。
 * g4_flush() の後、g4_end() の前に呼ぶ。戻り値は NULL が成功。 */
const char *store_save(void);
uint32_t store_size(void);        /* 保存済みイメージのバイト数。無ければ 0 (結果はキャッシュ) */
uint32_t store_refresh(void);     /* 内容を検査し直す (CRC 全体なので時間がかかる) */
#define STORE_NAME_SIZE 128u      /* UTF-8、終端を含む */
const char *store_name(void);     /* 保存済みイメージのファイル名。不明なら "" */
void store_set_name(const char *name);
/* 保存内容をターゲットへ書き込む (g4_begin() の後に呼ぶ) */
const char *store_write_to_target(void);
