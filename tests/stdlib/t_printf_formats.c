/* Every printf/scanf conversion, flag, width, precision and length modifier,
   C99's and Microsoft's (%I64, %I32, %I, %S, %C, %hs, %ws), through every entry
   point a title reaches. Expected values are what C99 and MSVC agree on; where
   they differ the check says which one it expects. */
#include "rxdk_test.h"
#include <float.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

extern int _snprintf(char *, size_t, const char *, ...);
extern int _vsnprintf(char *, size_t, const char *, va_list);
extern int _scprintf(const char *, ...);
extern int _snwprintf(wchar_t *, size_t, const wchar_t *, ...);
extern int sscanf_s(const char *, const char *, ...);
extern int swscanf_s(const wchar_t *, const wchar_t *, ...);

static double make_inf(void) { volatile double z = 0.0; return 1.0 / z; }
static double make_nan(void) { volatile double z = 0.0; return z / z; }

/* snprintf: the text and the returned length */
#define P(want, fmt, ...)                                                   \
    do {                                                                    \
        char b_[512];                                                       \
        int n_ = snprintf(b_, sizeof b_, fmt, __VA_ARGS__);                 \
        CHECK_STR(b_, want, "printf " #fmt " <- " #__VA_ARGS__);            \
        CHECK(n_ == (int)strlen(want), "length of " #fmt " <- " #__VA_ARGS__); \
    } while (0)

/* swprintf: compared as narrow text */
static const char *narrow(const wchar_t *w)
{
    static char b[512];
    unsigned i = 0;
    for (; w[i] && i < sizeof b - 1; ++i) b[i] = w[i] < 256 ? (char)w[i] : '?';
    b[i] = 0;
    return b;
}
#define W(want, fmt, ...)                                                   \
    do {                                                                    \
        wchar_t w_[256];                                                    \
        int n_ = swprintf(w_, 256, fmt, __VA_ARGS__);                       \
        CHECK_STR(narrow(w_), want, "swprintf " #fmt " <- " #__VA_ARGS__);  \
        CHECK(n_ == (int)strlen(want), "length of " #fmt " <- " #__VA_ARGS__); \
    } while (0)

static void integers(void)
{
    P("0 -2147483648 2147483647", "%d %d %d", 0, INT_MIN, INT_MAX);
    P("-42", "%i", -42);
    P("4294967295", "%u", UINT_MAX);
    P("deadbeef DEADBEEF", "%x %X", 0xdeadbeefu, 0xdeadbeefu);
    P("37777777777", "%o", UINT_MAX);
    P("A%", "%c%%", 'A');

    P("+5 -5  5", "%+d %+d % d", 5, -5, 5);
    P("00042", "%05d", 42);
    P("-0042", "%05d", -42);
    P("42   |", "%-5d|", 42);
    P("0xff 0XFF 010 0", "%#x %#X %#o %#x", 255, 255, 8, 0);
    P("    7|7    |", "%*d|%*d|", 5, 7, -5, 7);
    P("00007", "%.5d", 7);
    P("[]", "[%.0d]", 0);
    P("     007", "%8.3d", 7);
    P("     007", "%08.3d", 7);
    P("007", "%.*d", 3, 7);

    P("-56 200", "%hhd %hhu", 200, 200);
    P("4464 65535", "%hd %hu", 70000, -1);
    P("-2147483648 4294967295 ffffffff", "%ld %lu %lx", LONG_MIN, ULONG_MAX, ULONG_MAX);
    P("-9223372036854775808", "%lld", LLONG_MIN);
    P("9223372036854775807", "%lld", LLONG_MAX);
    P("18446744073709551615", "%llu", ULLONG_MAX);
    P("0", "%llu", 0ULL);
    P("4294967296", "%llu", 4294967296ULL);
    P("123456789abcdef0 123456789ABCDEF0", "%llx %llX", 0x123456789abcdef0ULL, 0x123456789abcdef0ULL);
    P("1777777777777777777777", "%llo", ULLONG_MAX);
    P("00000000001234567890123", "%023llu", 1234567890123ULL);
    P("+1234567890123", "%+lld", 1234567890123LL);
    P("0x100000000", "%#llx", 0x100000000ULL);
    P("12 -12 -12", "%zu %zd %td", (size_t)12, (ptrdiff_t)-12, (ptrdiff_t)-12);
    P("-5000000000 5000000000", "%jd %ju", (intmax_t)-5000000000LL, (uintmax_t)5000000000ULL);

    P("-9223372036854775808", "%I64d", LLONG_MIN);
    P("18446744073709551615", "%I64u", ULLONG_MAX);
    P("fedcba9876543210 FEDCBA9876543210", "%I64x %I64X", 0xfedcba9876543210ULL, 0xfedcba9876543210ULL);
    P("1777777777777777777777", "%I64o", ULLONG_MAX);
    P("00001234567890123456", "%020I64u", 1234567890123456ULL);
    P("-7 7", "%I32d %I32u", -7, 7u);
    P("-7 7 ff", "%Id %Iu %Ix", -7, 7u, 255u);

    /* 64-bit arguments must not shift the ones after them */
    P("1 18446744073709551615 two 3.50 -4 5", "%d %llu %s %.2f %I64d %d",
      1, ULLONG_MAX, "two", 3.5, -4LL, 5);
}

static void floats(void)
{
    P("3.141593", "%f", 3.14159265358979);
    P("3.14 -3.14", "%.2f %.2f", 3.14159, -3.14159);
    P("0 2 2", "%.0f %.0f %.0f", 0.5, 1.5, 2.5);
    P("     3.142|3.142     |", "%10.3f|%-10.3f|", 3.14159, 3.14159);
    P("+1.500000 -00003.142", "%+f %010.3f", 1.5, -3.14159);
    P("3. 3", "%#.0f %.0f", 3.0, 3.0);
    P("1.500000", "%F", 1.5);
    P("1.500000", "%lf", 1.5);
    P("100000000000000000000.000000", "%f", 1e20);
    P("0.000001 0.000000", "%f %f", 1e-6, 1e-9);
    P("-0.000000", "%f", -0.0);
    P("      1.25", "%*.*f", 10, 2, 1.25);

    /* C99 writes two exponent digits; MSVC of the XDK's time wrote three */
    P("1.234500e+03", "%e", 1234.5);
    P("1.23E-05", "%.2E", 0.0000123);
    P("0.000000e+00", "%e", 0.0);
    P("1e+100", "%.0e", 1e100);

    P("0.0001 1e-05", "%g %g", 0.0001, 0.00001);
    P("100000 1e+06", "%g %g", 100000.0, 1000000.0);
    P("1.00000", "%#g", 1.0);
    P("1E+20", "%G", 1e20);
    P("1.79769e+308", "%g", DBL_MAX);
    P("2.2250738585072014e-308", "%.17g", DBL_MIN);
    P("0.10000000000000001", "%.17g", 0.1);
    P("0.1000000000000000055511151231257827", "%.34f", 0.1);

    P("0x1p+0 0X1.8P+1", "%a %A", 1.0, 3.0);
    P("inf -inf INF", "%f %f %F", make_inf(), -make_inf(), make_inf());
    CHECK((snprintf((char[64]){0}, 64, "%f", make_nan()) == 3 ||
           snprintf((char[64]){0}, 64, "%f", make_nan()) == 4), "printf nan is nan or -nan");
    P("2.500000 2.500000e+00 2.5", "%Lf %Le %Lg", 2.5L, 2.5L, 2.5L);
}

static void strings(void)
{
    int n1 = -1;
    P("abc", "%s", "abc");
    P("     abc|abc     |", "%8s|%-8s|", "abc", "abc");
    P("ab", "%.2s", "abc");
    P("  ab", "%*.*s", 4, 2, "abc");
    P("(null)", "%s", (char *)0);
    P("  x|x  |", "%3c|%-3c|", 'x', 'x');

    P("wide", "%ls", L"wide");
    P("wide", "%S", L"wide");
    P("wide", "%ws", L"wide");
    P("narrow", "%hs", "narrow");
    P("WXY", "%lc%C%wc", L'W', L'X', L'Y');
    P("  wi|wi  |", "%4.2S|%-4.2ls|", L"wide", L"wide");

    char buf[32];
    snprintf(buf, sizeof buf, "abc%ndef", &n1);
    CHECK(n1 == 3, "printf %n stores the count so far");

    /* MSVC's %p is eight upper-case digits, a prefix only with '#' */
    P("0012AB34", "%p", (void *)0x0012ab34);
    P("00000000", "%p", (void *)0);
    P("0X0012AB34", "%#p", (void *)0x0012ab34);
    P("  0012AB34|0012AB34  |", "%10p|%-10p|", (void *)0x0012ab34, (void *)0x0012ab34);
}

static void wide_printf(void)
{
    W("wide narrow", L"%s %S", L"wide", "narrow");
    W("wide wide narrow", L"%ls %ws %hs", L"wide", L"wide", "narrow");
    W("WnLh", L"%c%C%lc%hc", L'W', 'n', L'L', 'h');
    W("    ab|ab    |", L"%6s|%-6s|", L"ab", L"ab");
    W("ab", L"%.2s", L"abc");
    W("-2147483648 4294967295", L"%d %u", INT_MIN, UINT_MAX);
    W("18446744073709551615 -1", L"%llu %lld", ULLONG_MAX, -1LL);
    W("18446744073709551615 ff", L"%I64u %I32x", ULLONG_MAX, 255);
    W("00042 0xff +7", L"%05d %#x %+d", 42, 255, 7);
    W("3.14 1.500000e+00 0.0001", L"%.2f %e %g", 3.14159, 1.5, 0.0001);
    W("100% A", L"%d%% %c", 100, L'A');
}

static int call_vsnprintf(char *b, size_t n, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}
static int call_ms_vsnprintf(char *b, size_t n, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = _vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}

static int call_vsprintf(char *b, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = vsprintf(b, f, ap);
    va_end(ap);
    return r;
}
static int call_vswprintf(wchar_t *b, size_t n, const wchar_t *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = vswprintf(b, n, f, ap);
    va_end(ap);
    return r;
}

/* each entry point translates the Microsoft spellings on its own path */
#define MSFMT "%I64d %S %llu %.2f"
#define MSARGS -5LL, L"w", 9ULL, 1.5
#define MSWANT "-5 w 9 1.50"

static void entry_points(void)
{
    char b[64];
    wchar_t w[64];

    sprintf(b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "sprintf");
    snprintf(b, sizeof b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "snprintf");
    call_vsnprintf(b, sizeof b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "vsnprintf");
    _snprintf(b, sizeof b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "_snprintf");
    call_ms_vsnprintf(b, sizeof b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "_vsnprintf");
    CHECK(_scprintf(MSFMT, MSARGS) == (int)strlen(MSWANT), "_scprintf");
    _snwprintf(w, 64, L"%I64d %s %llu %.2f", MSARGS);
    CHECK_STR(narrow(w), MSWANT, "_snwprintf");

    call_vsprintf(b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "vsprintf");
    sprintf_s(b, sizeof b, MSFMT, MSARGS);
    CHECK_STR(b, MSWANT, "sprintf_s");
    call_vswprintf(w, 64, L"%I64d %s %llu %.2f", MSARGS);
    CHECK_STR(narrow(w), MSWANT, "vswprintf");
    char *made = 0;
    CHECK(asprintf(&made, MSFMT, MSARGS) > 0, "asprintf returns a length");
    CHECK_STR(made, MSWANT, "asprintf");
    free(made);

    /* a stream, as fprintf/printf use */
    memset(b, 0, sizeof b);
    FILE *f = fmemopen(b, sizeof b, "w");
    CHECK(f != 0, "fmemopen for the stream checks");
    if (f) {
        fprintf(f, MSFMT, MSARGS);
        fclose(f);
        CHECK_STR(b, MSWANT, "fprintf");
    }
    /* a binary stream keeps wide output as 16-bit characters */
    memset(w, 0, sizeof w);
    f = fmemopen(w, sizeof w, "w");
    if (f) {
        fwprintf(f, L"%I64d %s %S", -5LL, L"w", "n");
        fclose(f);
        CHECK_STR(narrow(w), "-5 w n", "fwprintf");
    }

    CHECK(snprintf(b, 4, "%llu", 1234567ULL) == 7, "snprintf cut returns the full length");
    CHECK_STR(b, "123", "snprintf cut text");
    CHECK(snprintf(0, 0, "%llu %f", 1ULL, 1.0) == 10, "snprintf counting only");
    CHECK(_snprintf(b, 4, "%d", 1234567) == -1, "_snprintf cut returns -1");

    char big[700];
    CHECK(snprintf(big, sizeof big, "%600d|%I64u", 1, 2ULL) == 602, "wide field and long output");
}

static void scanning(void)
{
    int i = 0, j = 0, k = 0, n = 0;
    unsigned u = 0;
    long l = 0;
    short h = 0;
    unsigned short uh = 0;
    signed char hh = 0;
    size_t z = 0;
    long long ll = 0;
    unsigned long long ull = 0;
    float f = 0;
    double d = 0;
    long double ld = 0;
    char s[32], t[32];
    wchar_t ws[32];

    CHECK(sscanf("-42 0x1F 017", "%d %i %i", &i, &j, &k) == 3 && i == -42 && j == 31 && k == 15, "scanf %d %i");
    CHECK(sscanf("4294967295", "%u", &u) == 1 && u == UINT_MAX, "scanf %u");
    CHECK(sscanf("ff FF 17", "%x %X %o", &i, &j, &k) == 3 && i == 255 && j == 255 && k == 15, "scanf %x %X %o");
    CHECK(sscanf("-100000 -300 65535 -5 12", "%ld %hd %hu %hhd %zu", &l, &h, &uh, &hh, &z) == 5 &&
          l == -100000 && h == -300 && uh == 65535 && hh == -5 && z == 12, "scanf %ld %hd %hu %hhd %zu");
    CHECK(sscanf("-9223372036854775808", "%lld", &ll) == 1 && ll == LLONG_MIN, "scanf %lld");
    CHECK(sscanf("18446744073709551615", "%llu", &ull) == 1 && ull == ULLONG_MAX, "scanf %llu");
    CHECK(sscanf("123456789abcdef0", "%llx", &ull) == 1 && ull == 0x123456789abcdef0ULL, "scanf %llx");
    ll = 0;
    CHECK(sscanf("-5000000000", "%I64d", &ll) == 1 && ll == -5000000000LL, "scanf %I64d");
    ull = 0;
    CHECK(sscanf("18446744073709551615", "%I64u", &ull) == 1 && ull == ULLONG_MAX, "scanf %I64u");
    ull = 0;
    CHECK(sscanf("abcdef012345", "%I64x", &ull) == 1 && ull == 0xabcdef012345ULL, "scanf %I64x");

    CHECK(sscanf("1.5 -2.5e3 0.125", "%f %lf %Lf", &f, &d, &ld) == 3 && f == 1.5f && d == -2500.0 && ld == 0.125L, "scanf %f %lf %Lf");
    CHECK(sscanf("2.5 1e2 0x1.8p+1", "%e %g %a", &f, &f, &f) == 3 && f == 3.0f, "scanf %e %g %a");
    CHECK(sscanf("inf", "%lf", &d) == 1 && d > DBL_MAX, "scanf inf");
    CHECK(sscanf("nan", "%lf", &d) == 1 && d != d, "scanf nan");
    CHECK(sscanf("0.1", "%lf", &d) == 1 && d == 0.1, "scanf rounds 0.1 correctly");

    CHECK(sscanf("hello world", "%s %s", s, t) == 2 && !strcmp(s, "hello") && !strcmp(t, "world"), "scanf %s");
    CHECK(sscanf("abcdefgh", "%3s%s", s, t) == 2 && !strcmp(s, "abc") && !strcmp(t, "defgh"), "scanf %3s");
    memset(s, 0, sizeof s);
    CHECK(sscanf("xyz", "%c", s) == 1 && s[0] == 'x', "scanf %c");
    CHECK(sscanf("xyz", "%3c", s) == 1 && !memcmp(s, "xyz", 3), "scanf %3c");
    CHECK(sscanf("abc123", "%[a-z]%d", s, &i) == 2 && !strcmp(s, "abc") && i == 123, "scanf %[a-z]");
    CHECK(sscanf("key=val,x", "%[^=]=%[^,]", s, t) == 2 && !strcmp(s, "key") && !strcmp(t, "val"), "scanf %[^=]");
    CHECK(sscanf("12 34", "%*d %d%n", &i, &n) == 1 && i == 34 && n == 5, "scanf %*d %n");
    CHECK(sscanf("50%", "%d%%%n", &i, &n) == 1 && n == 3, "scanf %%");
    CHECK(sscanf("", "%d", &i) == EOF, "scanf EOF on empty input");
    CHECK(sscanf("x", "%d", &i) == 0, "scanf 0 on no match");

    CHECK(sscanf("wide", "%ls", ws) == 1 && !wcscmp(ws, L"wide"), "scanf %ls");
    ws[0] = 0;
    CHECK(sscanf("wide", "%S", ws) == 1 && !wcscmp(ws, L"wide"), "scanf %S is wide in sscanf");

    CHECK(swscanf(L"-7 18446744073709551615 2.5", L"%d %llu %lf", &i, &ull, &d) == 3 &&
          i == -7 && ull == ULLONG_MAX && d == 2.5, "swscanf %d %llu %lf");
    ull = 0;
    CHECK(swscanf(L"5000000000", L"%I64u", &ull) == 1 && ull == 5000000000ULL, "swscanf %I64u");
    ws[0] = 0;
    CHECK(swscanf(L"tag", L"%s", ws) == 1 && !wcscmp(ws, L"tag"), "swscanf %s is wide");
    memset(s, 0, sizeof s);
    CHECK(swscanf(L"tag", L"%S", s) == 1 && !strcmp(s, "tag"), "swscanf %S is narrow");
    memset(s, 0, sizeof s);
    CHECK(swscanf(L"tag", L"%hs", s) == 1 && !strcmp(s, "tag"), "swscanf %hs");
    ws[0] = 0;
    CHECK(swscanf(L"abc1", L"%[a-z]", ws) == 1 && !wcscmp(ws, L"abc"), "swscanf %[ is wide");
    CHECK(sscanf("-7 9", "%I32d %Id", &i, &j) == 2 && i == -7 && j == 9, "scanf %I32d %Id");

    CHECK(sscanf_s("18446744073709551615 ab cd", "%I64u %s %ls", &ull, s, 32u, ws, 32u) == 3 &&
          ull == ULLONG_MAX && !strcmp(s, "ab") && !wcscmp(ws, L"cd"), "sscanf_s %I64u %s %ls");
    ws[0] = 0;
    CHECK(sscanf_s("wd", "%S", ws, 32u) == 1 && !wcscmp(ws, L"wd"), "sscanf_s %S is wide");
    CHECK(swscanf_s(L"-5000000000 ab cd ef", L"%I64d %s %hs %S", &ll, ws, 32u, s, 32u, t, 32u) == 4 &&
          ll == -5000000000LL && !wcscmp(ws, L"ab") && !strcmp(s, "cd") && !strcmp(t, "ef"),
          "swscanf_s %I64d %s %hs %S");
}

int main()
{
    integers();
    floats();
    strings();
    wide_printf();
    entry_points();
    scanning();
    CHECK_DONE("printf_formats");
    return 0;
}
