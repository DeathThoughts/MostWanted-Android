// Host test of src/common/speech_subtitles.h:
//   g++ -std=c++20 -O2 -I src tools/tests/speech_subtitles_test.cpp -o speech_test && ./speech_test [table.tsv bank.big]
// Without arguments only synthetic cases; with the player's table and CopSpeech_EN.big it also replays reads of every
// line, as the game would issue them, and counts the lines found at their own offset.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "common/speech_subtitles.h"

static int g_fail = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
            ++g_fail;                                                  \
        }                                                              \
    } while (0)

static void Synthetic() {
    speech::Table t;
    std::string err;
    CHECK(!t.Parse("0\t100\n", &err));  // no header
    CHECK(!t.Parse("#copspeech-ptbr v1 bank_size=4096\n5000\t10\n", &err));  // offset past the bank
    CHECK(!t.Parse("#copspeech-ptbr v1 bank_size=4096\n0\t10\t5|x|a\n", &err));
    CHECK(!t.Parse("#copspeech-ptbr v1 bank_size=4096\n0\t10\t9|5|a\n", &err));  // end before start
    const char* ok =
        "\xEF\xBB\xBF#copspeech-ptbr v1 bank_size=8192\r\n"
        "# comment\n"
        "2304\t1500\t0|700|Unidade dois, câmbio\t800|1400|suspeito na ponte\n"
        "256\t1000\t0|900|Perseguição\n"
        "256\t1000\t0|900|Perseguição\n"  // the same stream referenced twice
        "6144\t800\n";                     // no text
    CHECK(t.Parse(ok, &err));
    CHECK(t.lines().size() == 3);
    CHECK(t.bank_size() == 8192);
    CHECK(t.lines()[0].offset == 256 && t.lines()[1].offset == 2304);
    CHECK(t.lines()[1].segments.size() == 2 && t.lines()[1].segments[0].text == "Unidade dois, câmbio");

    std::vector<uint8_t> bank(8192, 0);
    for (uint64_t o : {256u, 2304u, 6144u}) std::memcpy(&bank[o], "SCHl", 4);
    speech::Matcher m(&t);
    CHECK(m.OnRead(0, 2048, bank.data()) == &t.lines()[0]);          // aligned before the stream
    CHECK(m.OnRead(2048, 2048, bank.data() + 2048) == nullptr);        // goes on: same stream
    CHECK(m.OnRead(2048, 4096, bank.data() + 2048) == &t.lines()[1]);  // a seek back: new
    CHECK(m.OnRead(4096, 2048, nullptr) == nullptr);                   // continues
    CHECK(m.OnRead(5000, 100, nullptr) == nullptr);                    // in the middle of nothing
    CHECK(m.OnRead(6144, 512, bank.data() + 6144) == &t.lines()[2]);   // exact
    std::vector<uint8_t> wrong(2048, 0);
    CHECK(m.OnRead(2048, 2048, wrong.data()) == nullptr);              // no SCHl where the table says

    std::vector<uint8_t> zdir(24 * 3, 0);
    auto put = [&](int i, int field, uint32_t v) { std::memcpy(&zdir[i * 24 + field * 4], &v, 4); };
    put(0, 4, 100); put(1, 1, 2); put(1, 2, 7); put(1, 4, 8192); put(2, 4, 99);
    speech::BankPlace place;
    CHECK(speech::FindBySize(zdir.data(), zdir.size(), 8192, &place) && place.archive == 2 && place.start == 7 * 2048);
    put(2, 4, 8192);
    CHECK(!speech::FindBySize(zdir.data(), zdir.size(), 8192, &place));  // two of that size: ambiguous

    CHECK(speech::ArchiveIndex("D:\\NFS\\ZZDATA3.BIN") == 3);
    CHECK(speech::ArchiveIndex("d:/nfs/zzdata12.bin") == 12);
    CHECK(speech::ArchiveIndex("D:\\NFS\\ZDIR.BIN") == -1);
    CHECK(speech::ArchiveIndex("D:\\NFS\\ZZDATA.BIN") == -1);

    speech::Timeline tl;
    const speech::Line* a = &t.lines()[1];  // 1.5 s, two segments
    const speech::Line* b = &t.lines()[0];  // 1.0 s
    tl.Add(a, 10.0);
    CHECK(tl.Text(10.1) == "Unidade dois, câmbio");
    CHECK(tl.Text(10.9) == "suspeito na ponte");
    tl.Add(b, 10.9);  // read ahead while a plays: waits for it
    CHECK(tl.Text(11.2) == "suspeito na ponte");
    CHECK(tl.Text(11.6) == "Perseguição");
    CHECK(tl.Text(14.0).empty());
    CHECK(tl.queued() == 0);
}

static bool ReadFile(const char* path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

static void Real(const char* table_path, const char* bank_path) {
    std::string text, bank;
    if (!ReadFile(table_path, text) || !ReadFile(bank_path, bank)) {
        std::printf("FAIL cannot read inputs\n");
        ++g_fail;
        return;
    }
    speech::Table t;
    std::string err;
    if (!t.Parse(text, &err)) {
        std::printf("FAIL table: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    CHECK(t.bank_size() == bank.size());
    const uint8_t* b = reinterpret_cast<const uint8_t*>(bank.data());
    size_t with_text = 0;
    for (auto& l : t.lines()) {
        with_text += !l.segments.empty();
        CHECK(l.offset + 4 <= bank.size() && std::memcmp(b + l.offset, "SCHl", 4) == 0);
    }
    // reads from the line's own offset, and sector aligned ones of 2 KB and 32 KB
    for (uint64_t align : {1ull, 2048ull}) {
        for (uint64_t size : {2048ull, 32768ull}) {
            size_t found = 0, wrong = 0, none = 0;
            for (auto& l : t.lines()) {
                speech::Matcher m(&t);
                uint64_t pos = l.offset / align * align, n = std::min<uint64_t>(size, bank.size() - pos);
                const speech::Line* got = m.OnRead(pos, n, b + pos);
                if (got == &l) ++found;
                else if (got) ++wrong;
                else ++none;
            }
            std::printf("reads aligned to %llu, %llu bytes: %zu of %zu at their own line, %zu another line, %zu none\n",
                        (unsigned long long)align, (unsigned long long)size, found, t.lines().size(), wrong, none);
            if (align == 1) CHECK(found == t.lines().size());
        }
    }
    std::printf("%zu lines, %zu with text\n", t.lines().size(), with_text);
}

int main(int argc, char** argv) {
    Synthetic();
    if (argc == 3) Real(argv[1], argv[2]);
    std::printf(g_fail ? "%d failures\n" : "all passed\n", g_fail);
    return g_fail != 0;
}
