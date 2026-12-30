/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * MSVC-name CRT functions (_stricmp, _snprintf, ...).
 *
 * These belong in libc rather than libxapi: they are CRT functions by nature,
 * and picolibc simply does not provide MSVC's underscore spellings.
 */

/* wcscasecmp, swab, itoa and the rest, which strict C23 hides */
#define _DEFAULT_SOURCE 1
#define _GNU_SOURCE 1

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h> /* malloc/free: _vsnprintf's truncation path */
#include <string.h> /* memcpy */
#include <strings.h> /* strcasecmp */
#include <wchar.h>

#include "ms_printf.h" /* __rxdk_vsnprintf_core */

#ifndef __cdecl
#define __cdecl
#endif

/* One body per comparison: picolibc's. The other spellings (ms_crt_compat.c)
 * reach the same code. */
int __cdecl _stricmp(const char *a, const char *b)
{
    return strcasecmp(a, b);
}

int __cdecl _wcsicmp(const wchar_t *a, const wchar_t *b)
{
    return wcscasecmp(a, b);
}

int __cdecl _snwprintf(wchar_t *buf, size_t n, const wchar_t *fmt, ...)
{
    va_list ap;
    int r;

    if (!buf || n == 0) {
        return 0;
    }
    va_start(ap, fmt);
    r = __rxdk_ms_vsnwprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/*
 * MSVC's narrow printf-to-buffer family.
 *
 * The size argument does NOT mean what it means in C99, and getting this wrong
 * is very hard to trace back here:
 *
 *   C99  vsnprintf(buf, size, ..) writes at most size-1 characters plus a NUL
 *                                 and returns the length it would have needed.
 *   MSVC _vsnprintf(buf, count, ..) writes at most count characters, terminates
 *                                 only when the result fits in fewer than count,
 *                                 and returns -1 when it had to truncate. Text of
 *                                 exactly count characters is not truncated: it
 *                                 returns count.
 *
 * Xbox-era code is written to the MSVC rule, so the common idiom
 *
 *     len = _vsnprintf(NULL, 0, fmt, ap);
 *     buf = malloc(len + 1);
 *     _vsnprintf(buf, len, fmt, ap);   // len chars, no NUL
 *     buf[len] = 0;
 *
 * loses its last character if the size argument is treated as C99's. (That
 * surfaced as a title rendering wrong glyphs, because its lookup keys were
 * built this way and "65" became "6".)
 *
 * One deliberate extension: a NULL buffer or zero count returns the required
 * length instead of MSVC's -1, so the measuring idiom above works. Nothing can
 * usefully depend on the -1, and code ported from C99 measures this way.
 * _vscprintf/_scprintf are the portable spelling of the same question.
 */

int __cdecl _vscprintf(const char *fmt, va_list ap)
{
    int r = __rxdk_vsnprintf_core(NULL, 0, fmt, ap);

    return r;
}

int __cdecl _scprintf(const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = _vscprintf(fmt, ap);
    va_end(ap);

    return r;
}

int __cdecl _vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    va_list measure;
    int needed;
    int r;

    if (!buf || n == 0) {
        r = __rxdk_vsnprintf_core(NULL, 0, fmt, ap);
        return r;
    }

    va_copy(measure, ap);
    needed = __rxdk_vsnprintf_core(NULL, 0, fmt, measure);
    va_end(measure);

    if (needed < 0) {
        buf[0] = '\0';
        return -1;
    }

    if ((size_t)needed < n) {
        /* Fits with room for the terminator: C99 behaviour is what MSVC does. */
        r = __rxdk_vsnprintf_core(buf, n, fmt, ap);
        return r;
    }

    /*
     * Truncating. MSVC fills all n bytes and writes no terminator, so we cannot
     * let vsnprintf stop a character short -- format the whole string and copy
     * the leading n bytes over.
     */
    {
        char *scratch = (char *)malloc((size_t)needed + 1);

        if (scratch) {
            __rxdk_vsnprintf_core(scratch, (size_t)needed + 1, fmt, ap);
            memcpy(buf, scratch, n);
            free(scratch);
        } else {
            /* Out of memory: a short-by-one result beats leaving buf untouched. */
            __rxdk_vsnprintf_core(buf, n, fmt, ap);
        }
    }

    return (size_t)needed == n ? needed : -1;
}

int __cdecl _snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = _vsnprintf(buf, n, fmt, ap);
    va_end(ap);

    return r;
}
