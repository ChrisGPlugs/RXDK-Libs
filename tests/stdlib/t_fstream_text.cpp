/* Positions in C++ file streams opened in text mode.

   A text stream turns CR LF into LF, so the characters a filebuf holds are fewer
   than the bytes it read. tellg(), seekg(n, ios::cur), sync() and writing after
   reading must still land on the right byte of the file. */
#include "rxdk_test.h"
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static const char *const PATH = "T:/t_fstream_text.txt";

static void write_raw(const std::string &s)
{
    std::ofstream o(PATH, std::ios::binary | std::ios::trunc);
    o.write(s.data(), (std::streamsize)s.size());
}

static std::string read_raw()
{
    std::ifstream in(PATH, std::ios::binary);
    std::string s;
    char b[512];
    while (in.read(b, sizeof b) || in.gcount())
        s.append(b, (size_t)in.gcount());
    return s;
}

/* What a text stream reads from `raw`, and the byte each character starts at.
   at[text.size()] is the end of the file. */
struct View {
    std::string      text;
    std::vector<long> at;
};

static View view_of(const std::string &raw)
{
    View v;
    for (size_t i = 0; i < raw.size(); i++) {
        v.at.push_back((long)i);
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n')
            i++;
        v.text += raw[i];
    }
    v.at.push_back((long)raw.size());
    return v;
}

/* Lines of varying length, so line ends fall everywhere in the buffer. */
static std::string lines(int count, const char *eol)
{
    std::string s;
    for (int i = 0; i < count; i++) {
        char head[16];
        snprintf(head, sizeof head, "%d ", i);
        s += head;
        s.append((size_t)(i % 17), 'x');
        s += eol;
    }
    return s;
}

/* One check per operation per file: report the first position that is wrong. */
struct Tally {
    const char *what;
    long        bad = 0, got = 0, want = 0;
    void eq(long g, long w) { if (g != w && !bad++) { got = g; want = w; } }
    void report(const char *file)
    {
        char d[96];
        snprintf(d, sizeof d, "%s: %s", file, what);
        if (bad)
            DbgPrint("      %ld wrong, first got %ld want %ld\n", bad, got, want);
        CHECK(!bad, d);
    }
};

/* Character positions to probe: all of a small file, a spread of a large one
   including both sides of each 4096-byte buffer fill. */
static std::vector<long> probes(long n)
{
    std::vector<long> p;
    for (long k = 1; k < n; k += (n < 200 ? 1 : 997))
        p.push_back(k);
    for (long edge = 4096; edge + 6 < n; edge += 4096)
        for (long k = edge - 6; k <= edge + 6; k++)
            p.push_back(k);
    return p;
}

/* Read the first k characters. */
static void consume(std::istream &in, long k)
{
    std::string skip((size_t)k, '\0');
    in.read(&skip[0], (std::streamsize)k);
}

static void read_side(const char *name, const std::string &raw)
{
    write_raw(raw);
    const View v = view_of(raw);
    const long n = (long)v.text.size();

    Tally tg{"tellg after read()"}, gt{"tellg after get()"}, pk{"tellg after peek()"},
        ug{"tellg after unget()"}, pb{"tellg after putback()"}, ig{"tellg after ignore()"},
        sc{"seekg(n, ios::cur)"}, sb{"seekg back to a tellg()"}, pu{"pubseekoff(0, cur)"},
        sy{"sync() then read on"}, sg{"seekg(0, ios::cur) then read on"};

    for (long k : probes(n)) {
        {
            std::ifstream in(PATH);
            consume(in, k);
            const std::streampos mark = in.tellg();
            tg.eq((long)mark, v.at[k]);
            consume(in, n - k < 40 ? n - k : 40);
            in.clear();
            in.seekg(mark);
            sb.eq(in.get(), (unsigned char)v.text[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k);
            in.peek();
            pk.eq((long)in.tellg(), v.at[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k - 1);
            in.get();
            gt.eq((long)in.tellg(), v.at[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k - 1);
            in.get();
            in.unget();
            ug.eq((long)in.tellg(), v.at[k - 1]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k - 1);
            const int c = in.get();
            in.putback((char)c);
            pb.eq((long)in.tellg(), v.at[k - 1]);
        }
        {
            std::ifstream in(PATH);
            in.ignore((std::streamsize)k);
            ig.eq((long)in.tellg(), v.at[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k);
            pu.eq((long)in.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in), v.at[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k);
            in.sync();
            sy.eq(in.get(), (unsigned char)v.text[k]);
        }
        {
            std::ifstream in(PATH);
            consume(in, k);
            in.seekg(0, std::ios::cur);
            sg.eq(in.get(), (unsigned char)v.text[k]);
        }
        {
            /* A relative seek moves by bytes of the file, as Microsoft's does. */
            std::ifstream in(PATH);
            consume(in, k);
            in.seekg(3, std::ios::cur);
            sc.eq((long)in.tellg(), v.at[k] + 3);
        }
    }
    tg.report(name); gt.report(name); pk.report(name); ug.report(name); pb.report(name);
    ig.report(name); sc.report(name); sb.report(name); pu.report(name); sy.report(name);
    sg.report(name);

    /* Line by line: getline and operator>>. */
    {
        Tally gl{"tellg after every getline()"}, op{"tellg after every >>"};
        std::ifstream in(PATH);
        std::string s;
        long k = 0;
        while (std::getline(in, s) && !in.eof()) {
            k += (long)s.size() + 1;
            gl.eq((long)in.tellg(), v.at[k]);
        }
        gl.report(name);

        std::ifstream words(PATH);
        size_t from = 0;
        for (int i = 0; i < 60 && (words >> s) && !words.eof(); i++) {
            from = v.text.find(s, from) + s.size();
            op.eq((long)words.tellg(), v.at[from]);
        }
        op.report(name);
    }
    {
        Tally end{"tellg at end of file"};
        std::ifstream in(PATH);
        consume(in, n);
        in.peek();
        in.clear();
        end.eq((long)in.tellg(), (long)raw.size());
        end.report(name);
    }
}

/* Overwrite two characters after reading k of them: only those bytes change. */
static void write_after_read(const char *name, const std::string &raw)
{
    const View v = view_of(raw);
    const long n = (long)v.text.size();
    Tally ov{"fstream write at tellg()"}, rc{"fstream write after seekg(0, cur)"},
        tp{"fstream tellp after that write"};

    for (long k : probes(n)) {
        /* two bytes that are not part of a line end */
        const long at = v.at[k];
        if (at + 2 > (long)raw.size())
            continue;
        std::string want = raw;
        want.replace((size_t)at, 2, "XY");
        {
            write_raw(raw);
            std::fstream f(PATH, std::ios::in | std::ios::out);
            consume(f, k);
            f.seekp(f.tellg());
            f << "XY";
            tp.eq((long)f.tellp(), at + 2);
            f.close();
            ov.eq(read_raw() == want, 1);
        }
        {
            write_raw(raw);
            std::fstream f(PATH, std::ios::in | std::ios::out);
            consume(f, k);
            f.seekg(0, std::ios::cur);
            f << "XY";
            f.close();
            rc.eq(read_raw() == want, 1);
        }
    }
    ov.report(name); tp.report(name); rc.report(name);
}

/* wchar_t streams convert through a second buffer, with its own arithmetic. */
static void wide(const char *name, const std::string &raw)
{
    write_raw(raw);
    const View v = view_of(raw);
    Tally tg{"wifstream tellg after get()"}, sb{"wifstream seekg back to a tellg()"};
    for (long k : probes((long)v.text.size())) {
        std::wifstream in(PATH);
        for (long i = 0; i < k; i++)
            in.get();
        const std::wstreampos mark = in.tellg();
        tg.eq((long)mark, v.at[k]);
        in.get();
        in.get();
        in.clear();
        in.seekg(mark);
        sb.eq((long)in.get(), (unsigned char)v.text[k]);
    }
    tg.report(name);
    sb.report(name);
}

int main()
{
    const std::string small = lines(12, "\r\n");
    const std::string large = lines(1500, "\r\n");

    read_side("CR LF, small", small);
    read_side("CR LF, large", large);
    read_side("LF only", lines(600, "\n"));
    read_side("lone and doubled CR", "a\rb\r\r\nc\n\r\nd\r\n\r\n\r\ne\r");

    write_after_read("CR LF, small", small);
    write_after_read("CR LF, large", large);

    wide("CR LF, small", small);
    wide("CR LF, wide large", lines(500, "\r\n"));

    /* Output positions count the CR the stream adds. */
    {
        std::ofstream o(PATH, std::ios::trunc);
        o << "ab\ncd\n";
        CHECK_EQI((long)o.tellp(), 8, "ofstream tellp counts CR LF");
        o.seekp(4);
        o << "Z";
        o.seekp(0, std::ios::end);
        o << "e\n";
        CHECK_EQI((long)o.tellp(), 11, "ofstream tellp after seeking to the end");
        o.close();
        CHECK(read_raw() == "ab\r\nZd\r\ne\r\n", "ofstream seekp writes where asked");
    }
    {
        std::ofstream o(PATH, std::ios::app);
        o << "f\n";
        CHECK_EQI((long)o.tellp(), 14, "ofstream tellp when appending");
    }
    {
        std::fstream f(PATH, std::ios::in | std::ios::out | std::ios::trunc);
        f << "one\ntwo\n";
        f.seekg(0);
        std::string a, b;
        std::getline(f, a);
        const long mid = (long)f.tellg();
        std::getline(f, b);
        CHECK(a == "one" && b == "two", "fstream reads back what it wrote");
        CHECK_EQI(mid, 5, "fstream tellg after reading what it wrote");
    }

    /* A stream opened to read and append starts reading at the beginning. */
    {
        write_raw("one\r\ntwo\r\n");
        std::fstream f(PATH, std::ios::in | std::ios::app);
        std::string a;
        std::getline(f, a);
        CHECK(a == "one", "fstream in|app reads from the start");
        CHECK_EQI((long)f.tellg(), 5, "fstream in|app tellg");
        f.seekg(0, std::ios::cur);
        f << "3\n";
        CHECK_EQI((long)f.tellp(), 13, "fstream in|app writes at the end");
        f.close();
        CHECK(read_raw() == "one\r\ntwo\r\n3\r\n", "fstream in|app keeps what was there");
    }

    /* Binary streams are not affected. */
    {
        write_raw(small);
        std::ifstream in(PATH, std::ios::binary);
        std::string s;
        std::getline(in, s);
        CHECK_EQI((long)in.tellg(), (long)s.size() + 1, "binary tellg counts bytes");
        CHECK(!s.empty() && s.back() == '\r', "binary getline keeps the CR");
    }

    std::remove(PATH);
    CHECK_DONE("fstream_text");
    return 0;
}
