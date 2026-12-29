/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * MSVC printf format translation (see ms_printf.c).
 */

#ifndef RXDK_MS_PRINTF_H
#define RXDK_MS_PRINTF_H

#include <stdarg.h>
#include <stddef.h>
#include <wchar.h>

/*
 * Rewrite an MSVC-style format into the C99 spelling picolibc implements.
 *
 * Returns the format to hand to picolibc: either fmt itself (nothing to do),
 * the caller's stack buffer, or a heap block. *heap is set to that block, if
 * any, and the caller must pass it to __rxdk_ms_format_free when done.
 */
const char *__rxdk_ms_format(const char *fmt, char *buf, size_t cap, char **heap);
const wchar_t *__rxdk_ms_wformat(const wchar_t *fmt, wchar_t *buf, size_t cap, wchar_t **heap);

void __rxdk_ms_format_free(void *heap);

/*
 * MSVC's _vsnwprintf, for every _snwprintf/_vsnwprintf spelling: translates the
 * format, and stores text of exactly n characters whole, with no terminator,
 * returning n. Text that fits is terminated. Longer text returns -1 and, unlike
 * MSVC's, is cut to n-1 characters and terminated.
 */
int __rxdk_ms_vsnwprintf(wchar_t *buf, size_t n, const wchar_t *fmt, va_list ap);

/*
 * Non-translating bounded formatter: picolibc's vsnprintf body (C99 semantics --
 * writes at most n-1 chars + NUL, returns the length it would have needed). The
 * public snprintf/vsnprintf translate the MSVC format and then call this; the
 * MSVC-spelled _vsnprintf/_vscprintf call it directly on their already-translated
 * format, so nothing formats the same string twice.
 */
int __rxdk_vsnprintf_core(char *s, size_t n, const char *fmt, va_list ap);

/* Comfortably larger than any format string in the SDK or its samples, so the
 * heap path is effectively unused. */
#define RXDK_MS_FORMAT_STACK 256

#endif /* RXDK_MS_PRINTF_H */
