/*
 * 2026 - Team Resurgent
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Part of RXDK - see LICENSE.md for the full GNU GPL v3.
 */

/*
 * RXDK-Libs test suite -- one title that runs every library check and prints a
 * PASS/FAIL line per check plus a grand total, so a single boot on xemu or real
 * hardware verifies the lot. Read the output on the debug serial / xbWatson.
 *
 * Built with exceptions enabled (rxdk.project.json "exceptions": true) so the EH
 * section can throw. <threads.h> is extern "C"-guarded, so the C11 thread checks
 * live here in the same C++ translation unit.
 */

#include <xtl.h>
#include <winsockx.h>
#include <xonline.h>
#include <xsystem.h>

#include <exception>
#include <new>
#include <stdexcept>
#include <string>

#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <xbox/libc_hooks.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name)
{
    DbgPrint(cond ? "  PASS  %s\n" : "  FAIL  %s\n", name);
    if (cond)
        g_pass++;
    else
        g_fail++;
}

static struct timespec deadline_ms(long ms)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return ts;
}

static void sleep_ms(long ms)
{
    struct timespec d;
    d.tv_sec = ms / 1000;
    d.tv_nsec = (ms % 1000) * 1000000L;
    thrd_sleep(&d, NULL);
}

/* ---- C11 <threads.h> timed primitives ------------------------------------- */

static mtx_t g_mtx;

static int hold_worker(void *arg)
{
    (void)arg;
    mtx_lock(&g_mtx);
    sleep_ms(500);
    mtx_unlock(&g_mtx);
    return 0;
}

static void section_thread_timeouts()
{
    thrd_t worker;
    struct timespec ts;
    int rc;

    mtx_init(&g_mtx, mtx_plain);
    ts = deadline_ms(100);
    rc = mtx_timedlock(&g_mtx, &ts);
    check(rc == thrd_success, "mtx_timedlock acquires a free mutex");
    if (rc == thrd_success)
        mtx_unlock(&g_mtx);

    thrd_create(&worker, hold_worker, NULL);
    sleep_ms(50);
    ts = deadline_ms(100);
    rc = mtx_timedlock(&g_mtx, &ts);
    check(rc == thrd_timedout, "mtx_timedlock times out on a held mutex");
    if (rc == thrd_success)
        mtx_unlock(&g_mtx);
    thrd_join(worker, NULL);

    {
        cnd_t cnd;
        mtx_t m;
        cnd_init(&cnd);
        mtx_init(&m, mtx_plain);
        mtx_lock(&m);
        ts = deadline_ms(150);
        rc = cnd_timedwait(&cnd, &m, &ts);
        check(rc == thrd_timedout, "cnd_timedwait times out without a signal");
        mtx_unlock(&m);
    }
}

/* ---- C++ exceptions (DWARF/Itanium EH) ------------------------------------ */

struct Guard {
    int *ran;
    ~Guard() { *ran = 1; }
};

static void thrower()
{
    throw std::runtime_error("boom");
}

static void section_exceptions()
{
    int dtor_ran = 0;
    try {
        Guard g;
        g.ran = &dtor_ran;
        thrower();
        check(false, "unreachable: code after throw ran");
    } catch (const std::runtime_error &e) {
        check(true, "caught std::runtime_error across a frame");
        check(dtor_ran == 1, "destructor ran during stack unwind");
        check(e.what() != 0, "runtime_error::what() is non-null");
    } catch (...) {
        check(false, "caught the wrong exception type");
    }

    bool rethrew = false;
    try {
        try {
            throw 42;
        } catch (...) {
            throw;
        }
    } catch (int v) {
        rethrew = (v == 42);
    }
    check(rethrew, "rethrow preserves the exception");

    /* Thrown inside libcpp.lib (std::stoi's out-of-line body), so the unwinder walks
     * library frames, each described by its own .eh_frame section. */
    bool lib_caught = false;
    try {
        (void)std::stoi(std::string("not a number"));
    } catch (const std::invalid_argument &) {
        lib_caught = true;
    } catch (...) {
    }
    check(lib_caught, "caught std::invalid_argument thrown inside libc++ (std::stoi)");
}

/* ---- relative path resolution --------------------------------------------- */

static void section_relative_paths()
{
    char cwd[260];
    struct stat st;

    cwd[0] = '\0';
    getcwd(cwd, sizeof cwd);
    DbgPrint("  cwd = %s\n", cwd);
    check(cwd[0] == 'D' && cwd[1] == ':', "default cwd is D:\\ (title directory)");

    /* probe.dat is deployed next to default.xbe (D:\probe.dat). A relative stat +
       fopen prove relative paths resolve against the title dir -- the SDL papercut.
       Read-only, so no dependency on a writable drive. */
    check(stat("D:\\probe.dat", &st) == 0, "ABS stat D:\\probe.dat (sanity: deployed + statable)");
    check(stat("probe.dat", &st) == 0, "relative stat resolves to D:\\ (finds deployed probe.dat)");
    {
        FILE *fa = fopen("D:\\probe.dat", "rb");
        check(fa != NULL, "ABS fopen D:\\probe.dat");
        if (fa)
            fclose(fa);
        FILE *fp = fopen("probe.dat", "rb");
        check(fp != NULL, "relative fopen opens D:\\probe.dat");
        if (fp)
            fclose(fp);
    }

    /* chdir round-trips and getcwd reflects it. */
    check(chdir("D:\\") == 0, "chdir(\"D:\\\") succeeds");
}

/* ---- unwind diagnostic: does libunwind find FDEs and walk the stack? ------- */

extern "C" {
struct _Unwind_Context;
typedef int (*_rxdk_trace_fn)(struct _Unwind_Context *, void *);
/* _Unwind_Backtrace (libunwind gcc-ext): calls back per frame it can unwind. */
int _Unwind_Backtrace(_rxdk_trace_fn, void *);
}

static int g_frames = 0;
static int trace_cb(struct _Unwind_Context *ctx, void *arg)
{
    (void)ctx;
    (void)arg;
    g_frames++;
    return 0; /* _URC_NO_REASON: keep going */
}

/* The linker-provided .eh_frame bracket libunwind reads (i386 COFF adds a
   leading underscore, so C __eh_frame_start == asm ___eh_frame_start). */
extern "C" {
extern char __eh_frame_start;
extern char __eh_frame_end;
}

/* Kept out of main: inlined there (release), main's is the only frame to walk. */
__attribute__((noinline)) static void section_unwind_diag()
{
    long len = (long)(&__eh_frame_end - &__eh_frame_start);
    DbgPrint("  eh_frame: start=%p end=%p len=%ld\n",
             (void *)&__eh_frame_start, (void *)&__eh_frame_end, len);
    check(len > 0, ".eh_frame markers bracket a non-empty section");

    g_frames = 0;
    _Unwind_Backtrace(trace_cb, 0);
    DbgPrint("  _Unwind_Backtrace walked %d frame(s)\n", g_frames);
    check(g_frames > 1, "libunwind walks more than one stack frame");
}

/* ---- MSVC printf conversions through bounded snprintf/vsnprintf ------------ */

static void vfmt(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, n, fmt, ap);
    va_end(ap);
}

// MSVC's _snwprintf and _vsnwprintf at the end of the buffer.
static int vwfmt(wchar_t *buf, size_t n, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnwprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

static void section_wide_printf_bounds()
{
    wchar_t buf[8];
    for (int i = 0; i < 2; ++i) {
        int (*format)(wchar_t *, size_t, const wchar_t *, ...) = i ? vwfmt : _snwprintf;
        const char *name = i ? "_vsnwprintf" : "_snwprintf";
        char what[96];

        wmemset(buf, L'#', 8);
        int r = format(buf, 4, L"%d", 123);
        snprintf(what, sizeof what, "%s: text that fits is terminated", name);
        check(r == 3 && wcscmp(buf, L"123") == 0 && buf[4] == L'#', what);

        wmemset(buf, L'#', 8);
        r = format(buf, 4, L"%d", 1234);
        snprintf(what, sizeof what, "%s: exactly full keeps every character, unterminated", name);
        check(r == 4 && wmemcmp(buf, L"1234####", 8) == 0, what);

        wmemset(buf, L'#', 8);
        r = format(buf, 4, L"%hs", "abcdef");
        snprintf(what, sizeof what, "%s: longer text returns -1, cut and terminated", name);
        check(r == -1 && wcscmp(buf, L"abc") == 0 && buf[4] == L'#', what);
    }
}

/* As above for the narrow pair. */
static void section_narrow_printf_bounds()
{
    DbgPrint("-- _snprintf bounds --\n");
    char text[8];
    memset(text, 'x', sizeof(text));
    check(_snprintf(text, 6, "%s", "four") == 4 && strcmp(text, "four") == 0, "it fits");
    memset(text, 'x', sizeof(text));
    check(_snprintf(text, 4, "%s", "four") == 4 && memcmp(text, "fourx", 5) == 0,
          "exactly full: the length, unterminated");
    memset(text, 'x', sizeof(text));
    check(_snprintf(text, 3, "%s", "four") == -1 && memcmp(text, "foux", 4) == 0,
          "too long: -1, the buffer filled");
}

/* Titles check this form of new for null, so failing must not throw or abort. */
static void section_nothrow_new()
{
    DbgPrint("-- new (std::nothrow) --\n");
    char *volatile block = new (std::nothrow) char[0x40000000];
    check(block == NULL, "more than the console has: null");
    delete[] block;
    block = new (std::nothrow) char[16];
    check(block != NULL, "a small block");
    delete[] block;
}

/* CancelIo once referred to a kernel name that does not exist, so a title that
   called it did not link. */
static void section_cancel_io()
{
    DbgPrint("-- CancelIo --\n");
    HANDLE file = CreateFileA("T:\\cancelio.tmp", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    check(file != INVALID_HANDLE_VALUE, "create the file");
    if (file == INVALID_HANDLE_VALUE)
        return;
    check(CancelIo(file) != FALSE, "CancelIo with nothing pending");
    DWORD written = 0;
    check(WriteFile(file, "after", 5, &written, NULL) != FALSE && written == 5,
          "the file still works");
    CloseHandle(file);
    DeleteFileA("T:\\cancelio.tmp");
}

/* A title once got the codes for systems without Windows, so what a library
   returned did not compare equal to the name of it. */
static void section_hresult_codes()
{
    DbgPrint("-- HRESULT codes --\n");
    check((unsigned)E_NOTIMPL == 0x80004001u, "E_NOTIMPL");
    check((unsigned)E_NOINTERFACE == 0x80004002u, "E_NOINTERFACE");
    check((unsigned)E_POINTER == 0x80004003u, "E_POINTER");
    check((unsigned)E_FAIL == 0x80004005u, "E_FAIL");
    check((unsigned)E_OUTOFMEMORY == 0x8007000Eu, "E_OUTOFMEMORY");
    check((unsigned)E_INVALIDARG == 0x80070057u, "E_INVALIDARG");
}

static void section_string_format()
{
    char buf[64];
    int need;

    snprintf(buf, sizeof buf, "d:\\%S", L"Media\\");
    check(strcmp(buf, "d:\\Media\\") == 0, "snprintf %S expands a wide string");

    vfmt(buf, sizeof buf, "%S", L"wide");
    check(strcmp(buf, "wide") == 0, "vsnprintf %S expands a wide string");

    snprintf(buf, sizeof buf, "[%C]", L'X');
    check(strcmp(buf, "[X]") == 0, "snprintf %C expands a wide char");

    snprintf(buf, sizeof buf, "%I64d", 1234567890123LL);
    check(strcmp(buf, "1234567890123") == 0, "snprintf %I64d formats 64-bit");

    snprintf(buf, sizeof buf, "%s/%d", "narrow", 7);
    check(strcmp(buf, "narrow/7") == 0, "snprintf plain %s/%d unaffected");

    need = snprintf(buf, sizeof buf, "%d", 42);
    check(need == 2, "snprintf returns C99 length");
}

/* ---- stderr line-buffering: one write() per line, not one per char --------- */
/* stderr was unbuffered (a 1-byte FILE buffer), so fprintf(stderr,"...\n") flushed
   every character as its own write(2,&c,1) -> one DbgPrint / debug-notification per
   char -> the debug monitor and VS "Xbox Title" pane showed one character per row.
   With stderr line-buffered, the whole line is emitted in a single write(). We prove
   the granularity via the libc output callback, which intercepts write() for fd 1/2. */
static int g_out_calls = 0;
static int g_out_bytes = 0;

static ssize_t counting_output_hook(int fd, const void *buf, size_t count)
{
    (void)fd; (void)buf;
    g_out_calls++;
    g_out_bytes += (int)count;
    return (ssize_t)count; /* swallow while measuring; forwarded result is the length */
}

static void section_stderr_buffering(void)
{
    char tmp[128];
    int expect = snprintf(tmp, sizeof tmp, "%s: %s\n", "STDERRTEST", "one whole line");

    g_out_calls = 0;
    g_out_bytes = 0;
    rxdk_set_output_handler(counting_output_hook);
    fprintf(stderr, "%s: %s\n", "STDERRTEST", "one whole line");
    fflush(stderr);
    rxdk_set_output_handler(NULL);

    DbgPrint("  stderr fprintf -> write() calls=%d bytes=%d (line len=%d)\n",
             g_out_calls, g_out_bytes, expect);
    check(g_out_calls == 1, "fprintf(stderr) emits one write() per line (line-buffered)");
    check(g_out_bytes == expect, "the whole line reaches write() intact");
}

/* ---- text mode ------------------------------------------------------------ */

#define TEXT_PATH "T:\\textmode.txt"

static void write_bytes(const char *bytes, size_t n)
{
    FILE *f = fopen(TEXT_PATH, "wb");
    if (f) {
        fwrite(bytes, 1, n, f);
        fclose(f);
    }
}

/* The whole file, read with `mode`, is exactly these bytes. */
static bool file_is(const char *mode, const char *bytes, size_t n)
{
    char buf[64];
    FILE *f = fopen(TEXT_PATH, mode);
    if (!f)
        return false;
    size_t got = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return got == n && memcmp(buf, bytes, n) == 0;
}

/* fread/fwrite of a buffer or more, which may skip the buffer altogether. */
static void section_text_blocks(void)
{
    static char out[2000], in[4100];
    FILE *f;

    for (size_t i = 0; i < sizeof out; i++)
        out[i] = (i % 10 == 9) ? '\n' : 'x';

    f = fopen(TEXT_PATH, "w");
    if (!f)
        return;
    check(fwrite(out, 1, sizeof out, f) == sizeof out && ftell(f) == 2200, "large text fwrite adds CRs");
    fclose(f);
    f = fopen(TEXT_PATH, "r");
    if (f) {
        check(fread(in, 1, sizeof in, f) == sizeof out && memcmp(in, out, sizeof out) == 0,
              "large text fread drops CRs");
        fclose(f);
    }
    f = fopen(TEXT_PATH, "rb");
    if (f) {
        check(fread(in, 1, sizeof in, f) == 2200 && in[9] == '\r' && in[10] == '\n',
              "large binary fread is untouched");
        fclose(f);
    }

    f = fopen(TEXT_PATH, "wb");
    if (!f)
        return;
    check(fwrite(out, 1, sizeof out, f) == sizeof out && ftell(f) == 2000, "large binary fwrite");
    fclose(f);

    /* Append, having just been somewhere else: large and small blocks. */
    f = fopen(TEXT_PATH, "ab+");
    if (f) {
        check(fgetc(f) == 'x', "a+ reads before a block write");
        check(fwrite(out, 1, 1000, f) == 1000 && ftell(f) == 3000, "large append fwrite ftell");
        fseek(f, 0, SEEK_SET);
        check(fwrite("end", 1, 3, f) == 3 && ftell(f) == 3003, "small append fwrite ftell");
        fseek(f, 0, SEEK_SET);
        check(fread(in, 1, sizeof in, f) == 3003 && memcmp(in + 2000, out, 1000) == 0
                  && memcmp(in + 3000, "end", 3) == 0,
              "appended blocks are at the end");
        fclose(f);
    }
}

/* Microsoft's CRT: a mode without "b" is text. */
static void section_text_mode(void)
{
    char line[64];
    wchar_t wide[64];
    FILE *f;

    f = fopen(TEXT_PATH, "w");
    check(f != NULL, "fopen \"w\" on T:");
    if (!f)
        return;
    check(fputs("one\n", f) >= 0 && fprintf(f, "%d\n", 2) == 2, "text write");
    check(fwrite("3\n", 1, 2, f) == 2, "text fwrite counts the caller's bytes");
    fclose(f);
    check(file_is("rb", "one\r\n2\r\n3\r\n", 11), "text write puts CR LF in the file");
    check(file_is("r", "one\n2\n3\n", 8), "text fread drops the CR");
    check(file_is("rt", "one\n2\n3\n", 8), "\"rt\" is text");

    f = fopen(TEXT_PATH, "rt");
    if (f) {
        check(fgets(line, sizeof line, f) && strcmp(line, "one\n") == 0, "fgets ends a CR LF line at LF");
        long pos = ftell(f);
        check(pos == 5, "ftell gives the file offset");
        check(fgetc(f) == '2' && fgetc(f) == '\n', "fgetc reads CR LF as LF");
        check(fseek(f, pos, SEEK_SET) == 0 && fgets(line, sizeof line, f) && strcmp(line, "2\n") == 0,
              "fseek to a saved ftell");
        fclose(f);
    }

    static const char odd[] = "a\rb\r\r\nc\r";
    write_bytes(odd, sizeof odd - 1);
    check(file_is("r", "a\rb\r\nc\r", 7), "a CR without LF is kept");
    write_bytes("x\r\n\x1Ayz", 6);
    check(file_is("r", "x\n", 2), "Ctrl-Z ends a text file");
    check(file_is("rb", "x\r\n\x1Ayz", 6), "binary mode changes nothing");

    /* CR LF pairs across every buffer boundary, whatever BUFSIZ is. */
    f = fopen(TEXT_PATH, "wb");
    if (f) {
        fputc('.', f);
        for (int i = 0; i < 4096; i++)
            fputs("\r\n", f);
        fclose(f);
        f = fopen(TEXT_PATH, "r");
        int lf = 0, other = 0, c;
        while (f && (c = fgetc(f)) != EOF)
            (c == '\n' ? lf : other)++;
        if (f)
            fclose(f);
        check(lf == 4096 && other == 1, "CR LF split between two reads");
    }

    write_bytes("ab\r\ncd\r\n", 8);
    f = fopen(TEXT_PATH, "r");
    if (f) {
        check(fgetws(wide, 64, f) && wcscmp(wide, L"ab\n") == 0, "text fgetws reads bytes, CR LF as LF");
        check(fgetwc(f) == L'c', "text fgetwc reads one byte");
        fclose(f);
    }
    f = fopen(TEXT_PATH, "w");
    if (f) {
        check(fputws(L"hi\n", f) >= 0, "text fputws");
        fclose(f);
        check(file_is("rb", "hi\r\n", 4), "text fputws writes bytes with CR LF");
    }
    f = fopen(TEXT_PATH, "wb");
    if (f) {
        fputws(L"h\n", f);
        fclose(f);
        check(file_is("rb", "h\0\n\0", 4), "binary fputws writes UTF-16");
    }

    write_bytes("1\r\n", 3);
    f = fopen(TEXT_PATH, "a");
    if (f) {
        fputs("2\n", f);
        fclose(f);
        check(file_is("rb", "1\r\n2\r\n", 6), "text append");
    }

    /* The other ways of asking for, and moving to, a position. */
    write_bytes("ab\r\ncd\r\nef\r\n", 12);
    f = fopen(TEXT_PATH, "r");
    if (f) {
        fpos_t mark;
        fgets(line, sizeof line, f);
        check(ftello(f) == 4, "text ftello");
        check(fgetpos(f, &mark) == 0, "text fgetpos");
        fgets(line, sizeof line, f);
        check(fsetpos(f, &mark) == 0 && fgets(line, sizeof line, f) && strcmp(line, "cd\n") == 0,
              "text fsetpos");
        check(fseek(f, -4, SEEK_CUR) == 0 && ftell(f) == 4, "text fseek SEEK_CUR counts bytes");
        check(fseeko(f, -4, SEEK_END) == 0 && fgets(line, sizeof line, f) && strcmp(line, "ef\n") == 0,
              "text fseeko SEEK_END");
        rewind(f);
        check(ftell(f) == 0 && fgetc(f) == 'a', "text rewind");
        fgetc(f);
        int c = fgetc(f); /* the line end */
        check(c == '\n' && ungetc(c, f) == '\n' && fgetc(f) == '\n' && ftell(f) == 4,
              "text ungetc of a line end");
        fseek(f, 0, SEEK_SET);
        check(fread(line, 1, 4, f) == 4 && ftell(f) == 5, "text ftell after fread");
        fclose(f);
    }

    /* Appending: the position after a write is where the data went. */
    write_bytes("12345678", 8);
    f = fopen(TEXT_PATH, "a");
    if (f) {
        fputs("9\n", f);
        check(ftell(f) == 11, "text append ftell");
        fseek(f, 0, SEEK_SET);
        fputs("A", f);
        check(ftell(f) == 12, "text append ftell after seeking away");
        fclose(f);
    }
    write_bytes("12345678", 8);
    f = fopen(TEXT_PATH, "ab+");
    if (f) {
        int got = fgetc(f);
        int put = fputc('9', f);
        long at = ftell(f);
        DbgPrint("  a+: read %d, wrote %d, then at %ld\n", got, put, at);
        check(got == '1', "a+ reads from the start");
        check(put == '9' && at == 9, "append ftell after a read");
        fclose(f);
        check(file_is("rb", "123456789", 9), "append writes at the end after a read");
    }

    /* The same underneath, in POSIX: only the writes go to the end. */
    write_bytes("12345678", 8);
    int fd = open(TEXT_PATH, O_RDWR | O_APPEND);
    if (fd >= 0) {
        char c = 0;
        check(lseek(fd, 0, SEEK_CUR) == 0, "open O_APPEND starts at offset 0");
        check(read(fd, &c, 1) == 1 && c == '1', "open O_APPEND reads from the start");
        check(write(fd, "9", 1) == 1 && lseek(fd, 0, SEEK_CUR) == 9, "open O_APPEND writes at the end");
        close(fd);
        check(file_is("rb", "123456789", 9), "open O_APPEND keeps what was there");
    }

    write_bytes("1\r\n", 3);
    /* freopen takes its translation from the new mode. */
    f = fopen(TEXT_PATH, "rb");
    if (f) {
        f = freopen(TEXT_PATH, "r", f);
        check(f && fgets(line, sizeof line, f) && strcmp(line, "1\n") == 0, "freopen to text");
        f = f ? freopen(TEXT_PATH, "rb", f) : NULL;
        check(f && fgets(line, sizeof line, f) && strcmp(line, "1\r\n") == 0, "freopen to binary");
        if (f)
            fclose(f);
    }

    section_text_blocks();
    remove(TEXT_PATH);
}

/* XOnline logon, as a title sees it. The results must be codes from xonline.h
   with their documented meaning: the library was once built with its own values,
   so "no network" read as "cannot access the service". Passes with the cable out
   (no network connection), without Xbox Live (cannot access the service) and
   signed on. */
static HRESULT pump_logon(XONLINETASK_HANDLE task, HANDLE event)
{
    DWORD start = GetTickCount();
    HRESULT hr = XONLINETASK_S_RUNNING;
    while (hr == XONLINETASK_S_RUNNING && GetTickCount() - start < 90000) {
        WaitForSingleObject(event, 100);
        hr = XOnlineTaskContinue(task);
    }
    return hr;
}

static void section_xonline_logon(void)
{
    if (XNetStartup(NULL) != 0) {
        check(false, "XNetStartup");
        return;
    }
    check(SUCCEEDED(XOnlineStartup(NULL)), "XOnlineStartup");

    /* Only a cache is deleted. The second delete has nothing left to find. */
    check(_XOnlineDeleteCacheFile(0x100) == E_INVALIDARG, "delete cache file: no such type");
    HRESULT cached = _XOnlineDeleteCacheFile(XONLINE_CACHE_BILLING);
    DbgPrint("  delete billing cache=0x%08X\n", (unsigned)cached);
    check(cached == S_OK || cached == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND),
          "delete cache file");
    check(_XOnlineDeleteCacheFile(XONLINE_CACHE_BILLING)
              == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND),
          "delete cache file again: not found");

    HANDLE event = CreateEventA(NULL, FALSE, FALSE, NULL);
    check(event != NULL, "logon event");

    /* Twice: a failed or closed logon must leave the next one able to start. */
    for (int pass = 0; event && pass < 2; ++pass) {
        XONLINE_USER users[XONLINE_MAX_LOGON_USERS] = {};
        DWORD service = XONLINE_MATCHMAKING_SERVICE;
        XONLINETASK_HANDLE task = NULL;
        bool link = (XNetGetEthernetLinkStatus() & XNET_ETHERNET_LINK_ACTIVE) != 0;
        HRESULT hr = XOnlineLogon(users, &service, 1, event, &task);
        DbgPrint("  link=%d XOnlineLogon=0x%08X\n", (int)link, (unsigned)hr);
        if (!link) {
            check(hr == XONLINE_E_LOGON_NO_NETWORK_CONNECTION && !task,
                  "logon with no link: no network connection");
            continue;
        }
        check(SUCCEEDED(hr) && task, "logon starts");
        if (FAILED(hr) || !task)
            continue;

        hr = pump_logon(task, event);
        DbgPrint("  logon task=0x%08X\n", (unsigned)hr);
        check(hr == XONLINE_S_LOGON_CONNECTION_ESTABLISHED
                  || hr == XONLINE_E_LOGON_CANNOT_ACCESS_SERVICE
                  || hr == XONLINE_E_LOGON_UPDATE_REQUIRED
                  || hr == XONLINE_E_LOGON_SERVERS_TOO_BUSY,
              "logon task ends with a result xonline.h documents");
        check(XOnlineLogonTaskGetResults(task) == hr, "XOnlineLogonTaskGetResults agrees");
        bool on = hr == XONLINE_S_LOGON_CONNECTION_ESTABLISHED;
        check((XOnlineGetLogonUsers() != NULL) == on, "XOnlineGetLogonUsers only when signed on");
        XONLINE_SERVICE_INFO info;
        HRESULT billing = XOnlineGetServiceInfo(XONLINE_BILLING_OFFERING_SERVICE, &info);
        check(!on || billing == XONLINE_E_LOGON_SERVICE_NOT_REQUESTED,
              "a service not asked for: not requested");
        check(SUCCEEDED(XOnlineTaskClose(task)), "close the logon task");
    }

    if (event)
        CloseHandle(event);
    XOnlineCleanup();
    XNetCleanup();
}

/* ---- networking calls with the network shut down -------------------------- */

static bool refused(int result)
{
    return result == SOCKET_ERROR && WSAGetLastError() == WSANOTINITIALISED;
}

/* A call made before startup or after cleanup must report it, as the console's
   library does. The test for that is on `this` inside the library, which the
   compiler once removed, so the call followed a null pointer and crashed. */
static void section_network_shut_down(void)
{
    char data[4] = {};
    sockaddr_in to = {};
    to.sin_family = AF_INET;
    int length = sizeof to;
    u_long nonblocking = 1;
    int on = 1;
    fd_set set;
    FD_ZERO(&set);
    timeval none = {0, 0};

    SetLastError(0);
    check(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) == INVALID_SOCKET
              && WSAGetLastError() == WSANOTINITIALISED,
          "socket");
    SOCKET s = 1;
    check(refused(bind(s, (sockaddr *)&to, sizeof to)), "bind");
    check(refused(connect(s, (sockaddr *)&to, sizeof to)), "connect");
    check(refused(listen(s, 1)), "listen");
    check(refused(send(s, data, sizeof data, 0)), "send");
    check(refused(sendto(s, data, sizeof data, 0, (sockaddr *)&to, sizeof to)), "sendto");
    check(refused(recv(s, data, sizeof data, 0)), "recv");
    check(refused(recvfrom(s, data, sizeof data, 0, (sockaddr *)&to, &length)), "recvfrom");
    check(refused(setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char *)&on, sizeof on)), "setsockopt");
    check(refused(ioctlsocket(s, FIONBIO, &nonblocking)), "ioctlsocket");
    check(refused(select(0, &set, NULL, NULL, &none)), "select");
    check(refused(shutdown(s, SD_BOTH)), "shutdown");
    check(refused(closesocket(s)), "closesocket");

    XNADDR address;
    BYTE random[4];
    check(XNetRandom(random, sizeof random) == WSANOTINITIALISED, "XNetRandom");
    check(XNetGetTitleXnAddr(&address) == XNET_GET_XNADDR_NONE, "XNetGetTitleXnAddr");

    XONLINE_SERVICE_INFO info;
    DWORD service = XONLINE_MATCHMAKING_SERVICE;
    XONLINE_USER users[XONLINE_MAX_LOGON_USERS] = {};
    XONLINETASK_HANDLE task = NULL;
    check(XOnlineGetLogonUsers() == NULL, "XOnlineGetLogonUsers");
    check(XOnlineGetServiceInfo(XONLINE_BILLING_OFFERING_SERVICE, &info)
              == XONLINE_E_NOT_INITIALIZED,
          "XOnlineGetServiceInfo");
    check(XOnlineLogon(users, &service, 1, NULL, &task) == XONLINE_E_NOT_INITIALIZED && !task,
          "XOnlineLogon");
    check(XOnlineCleanup() == XONLINE_E_NOT_INITIALIZED, "XOnlineCleanup again");
    check(_XOnlineDeleteCacheFile(XONLINE_CACHE_BILLING) == XONLINE_E_NOT_INITIALIZED,
          "delete cache file");

    /* Refusing must leave the next start working. */
    WSADATA wsa;
    check(XNetStartup(NULL) == 0 && WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "networking starts");
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    check(s != INVALID_SOCKET && closesocket(s) == 0, "a socket after starting");
    WSACleanup();
    XNetCleanup();
}

/* ---- memory unit metadata ------------------------------------------------- */

/* Not in the public headers (libxapi/support/inc/xboxp.h). */
extern "C" DWORD WINAPI XReadMUMetaData(DWORD port, DWORD slot, LPVOID buffer, DWORD offset,
                                        DWORD bytes);

/* Reading a unit's metadata must not write to it. The read was once sent as a
   write (the desktop value of IRP_MJ_READ), which put leftover memory over the
   volume header. A library with that fault destroys the unit: use a spare. */
static void section_memory_unit(void)
{
    const DWORD signature = 0x58544146; /* "FATX" */
    const DWORD name_offset = 16;

    XInitDevices(0, NULL);
    sleep_ms(2000); /* units are found some time after start-up */
    DWORD units = XGetDevices(XDEVICE_TYPE_MEMORY_UNIT);
    DWORD port = 0, slot = 0;
    while (port < 4 && !(units & (1u << port)) && !(units & (1u << (port + 16))))
        port++;
    if (port == 4) {
        DbgPrint("  SKIP  no memory unit fitted\n");
        return;
    }
    slot = (units & (1u << port)) ? 0 : 1;

    DWORD got = 0;
    check(XReadMUMetaData(port, slot, &got, 0, sizeof got) == ERROR_SUCCESS && got == signature,
          "XReadMUMetaData reads an unmounted unit's header");
    got = 0;
    check(XReadMUMetaData(port, slot, &got, 0, sizeof got) == ERROR_SUCCESS && got == signature,
          "the header is still there after reading it");

    CHAR drive = 0;
    check(XMountMU(port, slot, &drive) == ERROR_SUCCESS, "the unit mounts after the reads");
    if (!drive)
        return;

    WCHAR name[32] = {}, raw[32] = {};
    check(XMUNameFromDriveLetter(drive, name, 32) == ERROR_SUCCESS, "XMUNameFromDriveLetter");
    check(XReadMUMetaData(port, slot, raw, name_offset, sizeof raw) == ERROR_SUCCESS
              && wcsncmp(raw, name, 31) == 0,
          "XReadMUMetaData of a mounted unit gives the same name");
    check(XUnmountMU(port, slot) == ERROR_SUCCESS, "XUnmountMU");

    drive = 0;
    check(XMountMU(port, slot, &drive) == ERROR_SUCCESS, "the unit mounts again");
    if (drive)
        XUnmountMU(port, slot);
}

int main()
{
    DbgPrint("========== RXDK-Libs test suite ==========\n");

    DbgPrint("-- C11 thread timeouts --\n");
    section_thread_timeouts();
    DbgPrint("-- relative paths --\n");
    section_relative_paths();
    DbgPrint("-- text mode --\n");
    section_text_mode();
    DbgPrint("-- MSVC string format --\n");
    section_string_format();
    section_wide_printf_bounds();
    section_narrow_printf_bounds();
    section_nothrow_new();
    section_cancel_io();
    section_hresult_codes();
    DbgPrint("-- stderr line buffering --\n");
    section_stderr_buffering();
    DbgPrint("-- XOnline logon --\n");
    section_xonline_logon();
    DbgPrint("-- network shut down --\n");
    section_network_shut_down();
    DbgPrint("-- memory unit --\n");
    section_memory_unit();

    /* Diagnostic: can the unwinder even walk the stack? (discovery + FDE scan) */
    DbgPrint("-- unwind diagnostic --\n");
    section_unwind_diag();

    /* Exceptions last: if EH is non-functional an uncaught throw terminates the
       process, so run it after everything else has already reported. */
    DbgPrint("-- C++ exceptions --\n");
    section_exceptions();

    DbgPrint("========== RESULT  pass=%d fail=%d ==========\n", g_pass, g_fail);

    for (;;)
        sleep_ms(1000);
    return 0;
}
