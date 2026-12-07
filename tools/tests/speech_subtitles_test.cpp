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

static void Speakers() {
    const char* table =
        "#copspeech-ptbr v1 bank_size=100000\n"
        "1000\t1000\t0|900|Todas as unidades, suspeito na ponte\n"
        "#@1000\tspeaker=central\tspeaker_confidence=0.9\tevent_id=Setup_DispGoAhead\n"
        "2000\t800\t0|700|Aqui é o 2-Delta-6, a caminho\n"
        "#@2000\tspeaker=viatura\tspeaker_label=2-Delta-6\tspeaker_confidence=0.8\n"
        "3000\t800\t0|700|Não vejo nada\n"
        "#@3000\tspeaker=cross\tspeaker_confidence=0.4\n"            // too unsure: neutral
        "4000\t800\t0|700|Encoste o carro\n"
        "#@4000\tspeaker=megafone\tspeaker_confidence=1\tchannel=bullhorn\tspeaker_color=#123456\n"
        "#@9999\tspeaker=central\n"                                    // no such line: skipped
        "#@bad\n"
        "5000\t800\t0|700|Bravo\n"
        "#@5000\tspeaker=novo\tspeaker_confidence=1\n";
    speech::Table t;
    std::string err;
    CHECK(t.Parse(table, &err));
    speech::Table nis;
    CHECK(nis.Parse("#nisaudio-ptbr v1 bank_size=5000\n100\t30000\t0|2000|Fala\n#@100\tcategory=gameplay\tchannel=nis\n", &err));
    CHECK(nis.name() == "nisaudio-ptbr" && nis.bank_size() == 5000 && nis.Find(100)->category == "gameplay");
    CHECK(!nis.Parse("#qualquer coisa v1 bank_size=5\n", &err));  // a name with a space is no header
    CHECK(t.name() == "copspeech-ptbr");
    speech::Speakers sp;
    CHECK(sp.Parse("# id\tname\tcolour\nnovo\tPersonagem Novo\t#00FF00\ncentral\tDespacho\tFFD740\nruim\tsem cor\n") == 2);
    auto who = [&](uint64_t off) { return speech::Resolve(*t.Find(off), sp); };
    CHECK(who(1000).known && who(1000).name == "Despacho" && who(1000).rgb == 0xFFD740);
    CHECK(t.Find(1000)->event == "Setup_DispGoAhead");
    CHECK(who(2000).name == "2-Delta-6" && who(2000).rgb == 0x448AFF);
    CHECK(!who(3000).known && who(3000).name.empty() && who(3000).rgb == 0xFFFFFF);
    CHECK(who(4000).name == "Megafone" && who(4000).rgb == 0x123456);
    CHECK(who(5000).name == "Personagem Novo" && who(5000).rgb == 0x00FF00);

    // two channels at once: the radio and a bullhorn get a row each
    speech::Timeline tl;
    tl.Add(t.Find(1000), 0.0);
    tl.Add(t.Find(4000), 0.2);
    auto rows = tl.Rows(0.3);
    CHECK(rows.size() == 2 && rows[0].channel == "radio" && rows[1].channel == "bullhorn");

    // one speaker's clips read with a gap: the text stays up through it, then the next clip's text
    speech::Timeline tr;
    std::string sametbl = "#copspeech-ptbr v1 bank_size=100000\n"
                          "100\t1000\t0|1000|Unidade dois\n#@100\tspeaker=central\tspeaker_confidence=1\n"
                          "200\t1000\t300|1000|na ponte\n#@200\tspeaker=central\tspeaker_confidence=1\n"
                          "300\t1000\t0|1000|outro\n#@300\tspeaker=viatura\tspeaker_confidence=1\n";
    speech::Table t2;
    CHECK(t2.Parse(sametbl, &err));
    tr.Add(t2.Find(100), 0.0);
    CHECK(tr.Text(0.5) == "Unidade dois");
    tr.Add(t2.Find(200), 2.2);   // read 0.6 s after the first ended (incl. hold) and starts speaking 0.3 s in
    CHECK(tr.Text(1.9) == "Unidade dois");   // the hold
    CHECK(tr.Text(2.3) == "Unidade dois");   // same speaker, silence before its words: no blink
    CHECK(tr.Text(2.6) == "na ponte");
    CHECK(tr.Text(5.0).empty());
    // another speaker is not bridged
    speech::Timeline to;
    to.Add(t2.Find(100), 0.0);
    to.Add(t2.Find(300), 0.5);   // queued after the first
    CHECK(to.Text(1.2) == "outro");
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

// the order packs and loose files apply in: packs by name, a pack still being written left out, root last
static void Folders() {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "speech_sources_test";
    fs::remove_all(root);
    CHECK(speech::Sources(root).empty());
    fs::create_directories(root / "b_pack");
    fs::create_directories(root / "a_pack");
    fs::create_directories(root / ".new_c_pack");
    for (auto f : {"a_pack/z.tsv", "a_pack/a.tsv", "a_pack/speakers.tsv", "a_pack/readme.txt", "loose.tsv"})
        std::ofstream(root / f) << "#x v1 bank_size=1\n";
    auto s = speech::Sources(root);
    CHECK(s.size() == 3 && s[0] == root / "a_pack" && s[1] == root / "b_pack" && s[2] == root);
    auto t = speech::TableFiles(root / "a_pack", "speakers.tsv");
    CHECK(t.size() == 2 && t[0].filename() == "a.tsv" && t[1].filename() == "z.tsv");
    t = speech::TableFiles(root, "speakers.tsv");
    CHECK(t.size() == 1 && t[0].filename() == "loose.tsv");
    CHECK(speech::TableFiles(root / "b_pack", "speakers.tsv").empty());
    fs::remove_all(root);
}

// long lines cut into pieces a subtitle holds, timed by length; fades know when a row comes up and goes
static void Pieces() {
    speech::Segment call{0, 16000,
        "Hey, eu tava fu\xC3\xA7""ando umas paradas e parece que aquela Mia t\xC3\xA1 postando uma nota em voc\xC3\xAA. "
        "Eu n\xC3\xA3o gosto disso, cara. Ela n\xC3\xA3o \xC3\xA9 quem diz ser, ent\xC3\xA3o fica esperto, beleza? "
        "Se ela aparecer de novo, me liga na hora que eu te explico tudo direitinho."};
    auto p = speech::SplitSegment(call);
    CHECK(p.size() >= 3);
    std::string joined;
    uint32_t at = 0;
    for (auto& x : p) {
        CHECK(speech::Chars(x.text) <= speech::kChunkChars * 115 / 100);
        CHECK(x.start_ms == at && x.end_ms > x.start_ms);
        CHECK(x.text.front() != ' ' && x.text.back() != ' ');
        at = x.end_ms;
        joined += (joined.empty() ? "" : " ") + x.text;
    }
    CHECK(at == 16000);
    CHECK(joined == call.text);
    CHECK(p[0].text.back() == '.');  // cut at the sentence's end
    speech::Segment short_one{100, 900, "Afirmativo."};
    CHECK(speech::SplitSegment(short_one).size() == 1 && speech::SplitSegment(short_one)[0].text == "Afirmativo.");

    // a table's long segment comes out cut; fades: a lone line fades out at its end, one with more pieces does not
    std::string table = "#copspeech-ptbr v1 bank_size=100000\n0\t16000\t0|16000|" + call.text + "\n4096\t800\t0|800|Negativo.\n";
    speech::Table t;
    std::string err;
    CHECK(t.Parse(table, &err));
    CHECK(t.lines()[0].segments.size() == p.size());
    speech::Timeline tl;
    tl.Add(&t.lines()[0], 10.0);
    auto r = tl.Rows(10.1);
    CHECK(r.size() == 1 && r[0].since == 10.1 && r[0].until == 0);  // more pieces to come
    r = tl.Rows(10.0 + 15.9);
    CHECK(r.size() == 1 && r[0].since == 10.1 && r[0].until > 26.0);  // the last piece: fades at its end
    speech::Timeline t2;
    t2.Add(&t.lines()[1], 0.0);
    r = t2.Rows(0.2);
    CHECK(r.size() == 1 && r[0].until > 0.8 && r[0].until < 1.5);

    // paused 5 s in the middle of a line: it is still up after, for the rest of its time
    speech::PauseClock clock;
    speech::Timeline t3;
    clock.Set(false, 100.0);
    t3.Add(&t.lines()[1], clock.Now(100.0));  // 0.8 s + hold
    clock.Set(false, 100.4);
    CHECK(!t3.Rows(clock.Now(100.4)).empty());
    clock.Set(true, 100.5);
    CHECK(clock.paused() && clock.Now(103.0) == clock.Now(100.5));
    clock.Set(false, 105.5);
    CHECK(!clock.paused() && !t3.Rows(clock.Now(105.7)).empty());  // 0.7 s of its own time
    CHECK(t3.Rows(clock.Now(107.5)).empty());                       // 2.5 s: ended
}

int main(int argc, char** argv) {
    Synthetic();
    Speakers();
    Folders();
    Pieces();
    if (argc == 3) Real(argv[1], argv[2]);
    std::printf(g_fail ? "%d failures\n" : "all passed\n", g_fail);
    return g_fail != 0;
}
