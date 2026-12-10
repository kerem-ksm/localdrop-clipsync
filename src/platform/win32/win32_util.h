/*
 * win32_util.h — UTF-8 <-> UTF-16 dönüşümleri (yalnız win32/ içinde).
 */
#ifndef LD_WIN32_UTIL_H
#define LD_WIN32_UTIL_H

#include <wchar.h>

/* Dönen tamponlar free() ile serbest bırakılır; hata durumunda NULL. */
wchar_t *ld_win_to_wide(const char *utf8);
char    *ld_win_to_utf8(const wchar_t *wide);

#endif /* LD_WIN32_UTIL_H */
