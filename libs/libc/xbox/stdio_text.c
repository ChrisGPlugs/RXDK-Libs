/*
 * 2026 - Team Resurgent
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Part of RXDK - see LICENSE.md for the full GNU GPL v3.
 */

/*
 * Text mode for stdio, as Microsoft's C runtime (which XDK titles were written
 * against) has it. A file opened without "b" in its mode is a text stream:
 *
 *   reading  CR LF becomes LF, and Ctrl-Z (0x1A) ends the file
 *   writing  LF becomes CR LF
 *   wide I/O each wide character is one byte in the file (the "C" locale)
 *
 * picolibc has no text mode, so this file takes the place of its fdopen.c,
 * freopen.c, fread.c, fwrite.c, fgetwc.c and fputwc.c. fopen() reaches
 * fdopen() through them.
 *
 * A text stream is an ordinary buffered stream with its get and put replaced.
 * The buffer still holds the file's own bytes, so ftell, fseek and fflush work
 * on real file offsets. The POSIX read()/write() calls, and stdin, stdout and
 * stderr unless freopen'd, are not translated.
 *
 * A mode naming an encoding (",ccs=UNICODE") is left untranslated.
 *
 * libc++'s basic_filebuf reads ahead, and to find its position again it steps
 * back over the characters it has not used. On a text stream that is not a
 * count of bytes, so it calls __rxdk_text_seek_back() here to do it.
 *
 * A stream opened for appending starts at the beginning of the file for reading,
 * as Microsoft's does, and moves to the end when it starts writing, so that
 * ftell() then reports where the data went.
 */

#include <errno.h>
#include <string.h>
#include <wchar.h>

#include "local-stdio.h"

/* picolibc's fdopen and freopen, under other names, to build on. */
#define fdopen __rxdk_bufio_fdopen
#include "../../../vendor/picolibc/libc/stdio/fdopen.c"
#undef fdopen

#define freopen __rxdk_bufio_freopen
#include "../../../vendor/picolibc/libc/stdio/freopen.c"
#undef freopen

/* With __FAST_BUFIO these copy to and from the buffer and the file directly,
   past the get and put hooks, so only untranslated streams may use them. */
#define fread __rxdk_bufio_fread
#include "../../../vendor/picolibc/libc/stdio/fread.c"
#undef fread

#define fwrite __rxdk_bufio_fwrite
#include "../../../vendor/picolibc/libc/stdio/fwrite.c"
#undef fwrite

#define RXDK_CTRL_Z 0x1A

/* Put back the byte __bufio_get just returned: it is still in the buffer. */
static void text_unread(FILE *f)
{
    __bufio_lock(f);
    ((struct __file_bufio *)f)->off--;
    __bufio_unlock(f);
}

static int text_get(FILE *f)
{
    int c = __bufio_get(f);

    if (c == '\r') {
        int next = __bufio_get(f);
        if (next == '\n')
            return next;
        if (next >= 0)
            text_unread(f);
    } else if (c == RXDK_CTRL_Z) {
        text_unread(f); /* stay at end of file */
        return _FDEV_EOF;
    }
    return c;
}

static int text_put(char c, FILE *f)
{
    if (c == '\n' && __bufio_put('\r', f) < 0)
        return _FDEV_ERR;
    return __bufio_put(c, f);
}

/* picolibc counts an appending stream's position from wherever it last was,
   while the writes themselves go to the end of the file. */
static int append_put(char c, FILE *f)
{
    if (((struct __file_bufio *)f)->dir != __SWR)
        (void)__bufio_seek(f, 0, SEEK_END);
    return __bufio_put(c, f);
}

static int text_append_put(char c, FILE *f)
{
    if (c == '\n' && append_put('\r', f) < 0)
        return _FDEV_ERR;
    return append_put(c, f);
}

/*
 * Move back over the last `chars` characters read. In a text stream a CR LF in
 * the file was one character, which only the file's bytes can tell, so this
 * reads them again from the end backwards. Used by libc++'s basic_filebuf.
 */
int __rxdk_text_seek_back(FILE *f, long long chars)
{
    char  buf[512];
    off_t pos;

    if (f->get != text_get)
        return fseeko(f, (off_t)-chars, SEEK_CUR);

    pos = ftello(f);
    if (pos < 0)
        return -1;

    while (chars > 0 && pos > 0) {
        off_t start = pos > (off_t)sizeof buf ? pos - (off_t)sizeof buf : 0;
        int   len = (int)(pos - start);
        int   i;

        if (fseeko(f, start, SEEK_SET) != 0)
            return -1;
        for (i = 0; i < len; i++) {
            int c = __bufio_get(f);
            if (c < 0)
                return -1;
            buf[i] = (char)c;
        }

        for (i = len; chars > 0 && i > 0; chars--) {
            if (buf[i - 1] != '\n')
                i--;
            else if (i >= 2)
                i -= buf[i - 2] == '\r' ? 2 : 1;
            else if (start == 0)
                i--;
            else
                break; /* its CR may be in the block before */
        }
        pos = start + i;
    }
    return fseeko(f, pos, SEEK_SET);
}

static void set_translation(FILE *f, const char *mode)
{
    const char *encoding = strchr(mode, ',');
    size_t      len = encoding ? (size_t)(encoding - mode) : strlen(mode);
    bool        text = !encoding && !memchr(mode, 'b', len);

    f->get = text ? text_get : __bufio_get;
    if (mode[0] == 'a') {
        f->put = text ? text_append_put : append_put;
        /* picolibc's fdopen means to leave the stream at the end. */
        (void)fseeko(f, 0, SEEK_SET);
    } else {
        f->put = text ? text_put : __bufio_put;
    }
}

FILE *fdopen(int fd, const char *mode)
{
    FILE *f = __rxdk_bufio_fdopen(fd, mode);
    if (f)
        set_translation(f, mode);
    return f;
}

FILE *freopen(const char *pathname, const char *mode, FILE *stream)
{
    FILE *f = __rxdk_bufio_freopen(pathname, mode, stream);
    if (f)
        set_translation(f, mode);
    return f;
}

/* ---- blocks ---------------------------------------------------------------- */

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    uint8_t *cp = (uint8_t *)ptr;
    size_t   i, j;

    if (stream->get != text_get)
        return __rxdk_bufio_fread(ptr, size, nmemb, stream);

    __flockfile(stream);
    if ((stream->flags & __SRD) == 0 || size == 0)
        __funlock_return(stream, 0);

    for (i = 0; i < nmemb; i++)
        for (j = 0; j < size; j++) {
            int c = getc_unlocked(stream);
            if (c == EOF)
                __funlock_return(stream, i);
            *cp++ = (uint8_t)c;
        }

    __funlock_return(stream, i);
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    const uint8_t *cp = (const uint8_t *)ptr;
    size_t         i, j;

    __flockfile(stream);
    if ((stream->flags & __SWR) == 0 || size == 0 || nmemb == 0)
        __funlock_return(stream, 0);

    if (stream->put != text_put && stream->put != text_append_put) {
        /* The fast path does not call append_put, so move to the end here. */
        if (stream->put == append_put && ((struct __file_bufio *)stream)->dir != __SWR)
            (void)__bufio_seek(stream, 0, SEEK_END);
        size_t done = __rxdk_bufio_fwrite(ptr, size, nmemb, stream);
        __funlock_return(stream, done);
    }

    for (i = 0; i < nmemb; i++)
        for (j = 0; j < size; j++)
            if (stream->put((char)*cp++, stream) < 0)
                __funlock_return(stream, i);

    __funlock_return(stream, i);
}

/* ---- wide characters ------------------------------------------------------- */

/* A binary (or string) stream carries UTF-16 code units, as picolibc and
   Microsoft both do. A text stream carries one byte per character. */

wint_t __STDIO_UNLOCKED(getwc)(FILE *stream)
{
    union {
        wchar_t wc;
        char    c[sizeof(wchar_t)];
    } u;
    unsigned   i;
    int        sc;
    __ungetc_t unget;

    stream->flags |= __SWIDE;

    if ((stream->flags & __SRD) == 0)
        return WEOF;

    if ((unget = __atomic_exchange_ungetc(&stream->unget, 0)) != 0)
        return (wint_t)(unget - 1);

    u.wc = 0;
    for (i = 0; i < (stream->get == text_get ? 1 : sizeof(wchar_t)); i++) {
        sc = stream->get(stream);
        if (sc < 0) {
            stream->flags |= (sc == _FDEV_ERR) ? __SERR : __SEOF;
            return WEOF;
        }
        u.c[i] = (char)sc;
    }

    return (wint_t)u.wc;
}

wint_t __STDIO_UNLOCKED(putwc)(wchar_t c, FILE *stream)
{
    union {
        wchar_t wc;
        char    c[sizeof(wchar_t)];
    } u;
    unsigned i;
    unsigned width = sizeof(wchar_t);

    stream->flags |= __SWIDE;

    if ((stream->flags & __SWR) == 0)
        return WEOF;

    if (stream->get == text_get) {
        if (c > 0xFF) {
            errno = EILSEQ;
            stream->flags |= __SERR;
            return WEOF;
        }
        width = 1;
    }

    u.wc = c;
    for (i = 0; i < width; i++)
        if (stream->put(u.c[i], stream) < 0)
            return WEOF;

    return (wint_t)c;
}

#ifdef __STDIO_LOCKING
wint_t getwc(FILE *stream)
{
    wint_t ret;
    __flockfile(stream);
    ret = getwc_unlocked(stream);
    __funlockfile(stream);
    return ret;
}

wint_t putwc(wchar_t c, FILE *stream)
{
    wint_t ret;
    __flockfile(stream);
    ret = putwc_unlocked(c, stream);
    __funlockfile(stream);
    return ret;
}
#else
__strong_reference(getwc, getwc_unlocked);
__strong_reference(putwc, putwc_unlocked);
#endif

__strong_reference(getwc, fgetwc);
__strong_reference(putwc, fputwc);
