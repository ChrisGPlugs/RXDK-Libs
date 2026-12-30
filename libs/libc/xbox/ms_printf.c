/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * The bounded and translating-era printf entry points.
 *
 * MSVC's spellings (%I64, %I32, %I, %w, %S, %C, and a bare %s/%c that follows
 * the function's own width) are read by picolibc's printf and scanf engines
 * themselves (__IO_MS_FORMATS), so every entry point has them and nothing here
 * rewrites a format. __rxdk_ms_format and __rxdk_ms_wformat remain because
 * titles built against an older xdk_compat.h call them.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "ms_printf.h"
#include "local-stdio.h" /* __file_str + FDEV_SETUP_STRING_WRITE: the bounded core */

#ifndef __cdecl
#define __cdecl
#endif

const char *__rxdk_ms_format(const char *fmt, char *buf, size_t cap, char **heap)
{
    (void)buf;
    (void)cap;
    *heap = NULL;
    return fmt;
}

const wchar_t *__rxdk_ms_wformat(const wchar_t *fmt, wchar_t *buf, size_t cap, wchar_t **heap)
{
    (void)buf;
    (void)cap;
    *heap = NULL;
    return fmt;
}

void __rxdk_ms_format_free(void *heap)
{
    if (heap) {
        free(heap);
    }
}

int __rxdk_ms_vsnwprintf(wchar_t *buf, size_t n, const wchar_t *fmt, va_list ap)
{
    va_list again;
    int r;

    va_copy(again, ap);
    r = vswprintf(buf, n, fmt, ap);
    /* C99 keeps a place for the terminator, so text of exactly n characters
     * failed above. Format it again with that place, and copy all n. */
    if (r < 0 && buf && n && n < (size_t)-1 / (2 * sizeof(wchar_t))) {
        wchar_t *whole = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
        if (whole) {
            if (vswprintf(whole, n + 1, fmt, again) == (int)n) {
                memcpy(buf, whole, n * sizeof(wchar_t));
                r = (int)n;
            }
            free(whole);
        }
    }
    va_end(again);
    return r;
}

int __cdecl sprintf(char *s, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vsprintf(s, fmt, ap);
    va_end(ap);

    return r;
}

int __cdecl swprintf(wchar_t *s, size_t n, const wchar_t *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vswprintf(s, n, fmt, ap);
    va_end(ap);

    return r;
}

/*
 * The bounded narrow printf family. picolibc's snprintf/vsnprintf are excluded
 * from the build (not listed in build/sdk/libc.json) in favour of these. The
 * engine is picolibc's own: format into a bounded string FILE via vfprintf.
 */
int __rxdk_vsnprintf_core(char *s, size_t n, const char *fmt, va_list ap)
{
    struct __file_str f = FDEV_SETUP_STRING_WRITE(s, FDEV_STRING_WRITE_END(s, n));
    int i = vfprintf(&f.file, fmt, ap);

    if (n) {
        *f.pos = '\0';
    }
    return i;
}

int __cdecl vsnprintf(char *s, size_t n, const char *fmt, va_list ap)
{
    int i = __rxdk_vsnprintf_core(s, n, fmt, ap);

    return i;
}

int __cdecl snprintf(char *s, size_t n, const char *fmt, ...)
{
    va_list ap;
    int i;

    va_start(ap, fmt);
    i = vsnprintf(s, n, fmt, ap);
    va_end(ap);
    return i;
}
