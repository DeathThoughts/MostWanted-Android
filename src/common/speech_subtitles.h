// Subtitles for the cop radio (and later other in-game speech) from a transcript table the player supplies. EA's
// mixer decodes speech in guest code into one PCM voice, so the host cannot tell which line plays from the sound;
// it can tell which recording the game reads. Each line of CopSpeech_EN.big is an EA SCHl stream at a known byte
// offset of the bank; the bank sits inside a ZZDATA<n>.BIN archive at the sector ZDIR.BIN gives, so a kernel read of
// that archive maps back to a bank offset and from it to the transcript (src/common/speech_subtitles.cpp hooks the
// reads, sdk/runtime/kernel/files.cpp calls it).
//
// The tables, every *.tsv in /storage/emulated/0/MostWanted/subtitles but speakers.tsv (copspeech_ptbr.tsv for the
// cop radio, nisaudio_ptbr.tsv for the in-game cutscenes...), UTF-8, made from each bank by the build repo's tools: a
// header "#<bank> v1 bank_size=<bytes>", then one line per stream reference:
//   offset \t duration_ms \t start_ms|end_ms|text \t start_ms|end_ms|text ...
// Lines starting with '#' are comments, so the optional metadata rides in comment lines an older reader skips:
//   #@offset \t speaker=<id> \t speaker_label=<name shown> \t speaker_color=#RRGGBB \t speaker_confidence=0..1
//            \t event_id=<event> \t category=police|calls|gameplay \t channel=<radio|bullhorn|...>
// every key optional. A speaker's name and colour come from MostWanted/subtitles/speakers.tsv (id \t name \t #RRGGBB),
// over the built-in palette (kDefaultSpeakers), so new characters and colours need no new APK.
// Subtitle packs: the Mods Loader (SubtitlePacks.java) installs each pack, an archive of tables, speakers.tsv and a
// subtitlepack.json, into a folder of its own, MostWanted/subtitles/<pack>/. Sources() orders the folders: the packs by
// name, then the loose files of MostWanted/subtitles itself, so a file the player puts there by hand wins. A later
// table for the same bank (bank_size) replaces an earlier one; a later speakers.tsv adds to and overrides the earlier.
// Only this header's logic is here, without the kernel or ImGui, so that tools/tests/speech_subtitles_test.cpp can
// check it on any host.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace speech {

struct Segment {
    uint32_t start_ms = 0, end_ms = 0;
    std::string text;
};

struct Line {
    uint64_t offset = 0;  // in the bank, where its SCHl header starts
    uint32_t duration_ms = 0;
    std::vector<Segment> segments;
    // from a #@ line; empty speaker is unknown: shown without a name, in white
    std::string speaker, label, event, category = "police", channel = "radio";
    uint32_t color = 0;     // 0xRRGGBB + 1 << 24 when set by the line itself
    float confidence = 0;   // 0..1, as the table's tools judged it
};

// a character's name and colour (0xRRGGBB)
struct Speaker {
    std::string id, name;
    uint32_t rgb = 0xFFFFFF;
};

inline const std::vector<Speaker>& DefaultSpeakers() {
    static const std::vector<Speaker> kDefault = {
        {"central", "Central", 0xFFD740}, {"viatura", "Viatura", 0x448AFF}, {"cross", "Cross", 0xFF4545},
        {"helicoptero", "Helicóptero", 0x18FFFF}, {"megafone", "Megafone", 0xFF9100}, {"mia", "Mia", 0xFF80AB},
        {"rog", "Rog", 0xB2FF59}, {"razor", "Razor", 0xCE93D8}};
    return kDefault;
}

inline bool ParseRgb(std::string_view s, uint32_t& out) {
    if (!s.empty() && s[0] == '#') s.remove_prefix(1);
    if (s.size() != 6) return false;
    uint32_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | uint32_t(d);
    }
    out = v;
    return true;
}

inline bool ParseU64(std::string_view s, uint64_t& out) {
    if (s.empty() || s.size() > 19) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + uint64_t(c - '0');
    }
    out = v;
    return true;
}

inline std::vector<std::string_view> Split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    size_t at = 0;
    while (true) {
        size_t next = s.find(sep, at);
        out.push_back(s.substr(at, next == std::string_view::npos ? std::string_view::npos : next - at));
        if (next == std::string_view::npos) break;
        at = next + 1;
    }
    return out;
}

// characters in UTF-8 text (not bytes)
inline size_t Chars(std::string_view s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

// A long segment cut into pieces a subtitle can hold (two lines of about kChunkChars / 2), each its share of the
// segment's time by its length: a 16 s phone call is not one block of text. Cuts after a sentence's end, else after a
// comma, else between words; a piece is never cut inside a word.
constexpr size_t kChunkChars = 84;
inline std::vector<Segment> SplitSegment(const Segment& seg, size_t max_chars = kChunkChars) {
    std::string_view t = seg.text;
    if (Chars(t) <= max_chars) return {seg};
    // the cut places: after ". ! ? …" (rank 2), "," ";" ":" (rank 1), any space (rank 0)
    std::vector<std::string> pieces;
    size_t from = 0;
    while (from < t.size()) {
        while (from < t.size() && t[from] == ' ') ++from;
        if (from >= t.size()) break;
        std::string_view rest = t.substr(from);
        if (Chars(rest) <= max_chars) {
            pieces.emplace_back(rest);
            break;
        }
        // the cut within max_chars: of those leaving at least a third of a piece, the highest rank, then the latest;
        // with none that long, the latest space
        size_t chars = 0, best = std::string_view::npos, last_space = std::string_view::npos;
        int best_rank = -1;
        // a sentence may run a little over (15%) rather than leave its last word or two to the next piece
        const size_t stretch = max_chars + max_chars * 15 / 100;
        for (size_t i = 0; i < rest.size(); ++i) {
            chars += (static_cast<unsigned char>(rest[i]) & 0xC0) != 0x80;
            if (chars > stretch) break;
            if (rest[i] != ' ' || i == 0) continue;
            char p = rest[i - 1];
            bool ellipsis = i >= 3 && rest.substr(i - 3, 3) == "\xE2\x80\xA6";
            int rank = (p == '.' || p == '!' || p == '?' || ellipsis) ? 2 : (p == ',' || p == ';' || p == ':') ? 1 : 0;
            if (chars > max_chars) {
                if (rank == 2 && best_rank < 2) {
                    best = i;
                    best_rank = rank;
                    break;
                }
                continue;
            }
            last_space = i;
            if (chars * 3 >= max_chars && rank >= best_rank) {
                best = i;
                best_rank = rank;
            }
        }
        if (best == std::string_view::npos) best = last_space;
        if (best == std::string_view::npos) {  // one word longer than a piece: up to the next space
            best = rest.find(' ');
            if (best == std::string_view::npos) best = rest.size();
        }
        pieces.emplace_back(rest.substr(0, best));
        from += best;
    }
    std::vector<Segment> out;
    size_t total = 0;
    for (auto& p : pieces) total += Chars(p);
    uint64_t span = seg.end_ms - seg.start_ms, done = 0;
    for (size_t i = 0; i < pieces.size(); ++i) {
        uint64_t a = seg.start_ms + span * done / std::max<size_t>(total, 1);
        done += Chars(pieces[i]);
        uint64_t b = i + 1 == pieces.size() ? seg.end_ms : seg.start_ms + span * done / std::max<size_t>(total, 1);
        out.push_back({uint32_t(a), uint32_t(b), pieces[i]});
    }
    return out;
}

class Table {
public:
    // false and a reason on a malformed table; a bad line rejects the whole table rather than show wrong text
    bool Parse(std::string_view text, std::string* error) {
        lines_.clear();
        bank_size_ = 0;
        size_t at = 0, number = 0;
        bool header = false;
        std::vector<std::string_view> meta;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            std::string_view row = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
            at = end == std::string_view::npos ? text.size() : end + 1;
            ++number;
            if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
            if (number == 1 && row.size() >= 3 && std::memcmp(row.data(), "\xEF\xBB\xBF", 3) == 0) row.remove_prefix(3);
            if (row.empty()) continue;
            if (row.size() > 2 && row[0] == '#' && row[1] == '@') {
                meta.push_back(row.substr(2));
                continue;
            }
            if (row[0] == '#') {
                // "#<bank name> v1 bank_size=<bytes>": copspeech-ptbr, nisaudio-ptbr, ...
                constexpr std::string_view kHead = " v1 bank_size=";
                size_t h = row.find(kHead);
                if (!header && h != std::string_view::npos && h > 1 && row.find(' ') == h) {
                    if (!ParseU64(row.substr(h + kHead.size()), bank_size_) || !bank_size_) return Fail(error, number, "bank size");
                    name_ = std::string(row.substr(1, h - 1));
                    header = true;
                }
                continue;
            }
            if (!header) return Fail(error, number, "no header before the first line");
            auto cols = Split(row, '\t');
            if (cols.size() < 2) return Fail(error, number, "too few columns");
            Line line;
            uint64_t duration = 0;
            if (!ParseU64(cols[0], line.offset) || line.offset >= bank_size_) return Fail(error, number, "offset");
            if (!ParseU64(cols[1], duration) || duration > 600000) return Fail(error, number, "duration");
            line.duration_ms = uint32_t(duration);
            for (size_t i = 2; i < cols.size(); ++i) {
                if (cols[i].empty()) continue;
                size_t a = cols[i].find('|'), b = a == std::string_view::npos ? a : cols[i].find('|', a + 1);
                if (b == std::string_view::npos) return Fail(error, number, "segment");
                uint64_t s = 0, e = 0;
                if (!ParseU64(cols[i].substr(0, a), s) || !ParseU64(cols[i].substr(a + 1, b - a - 1), e) || e < s ||
                    e > 600000)
                    return Fail(error, number, "segment times");
                std::string_view t = cols[i].substr(b + 1);
                if (t.empty()) continue;
                for (auto& piece : SplitSegment({uint32_t(s), uint32_t(e), std::string(t)})) line.segments.push_back(piece);
            }
            lines_.push_back(std::move(line));
        }
        if (!header) return Fail(error, number, "no header");
        std::sort(lines_.begin(), lines_.end(), [](const Line& x, const Line& y) { return x.offset < y.offset; });
        // the same recording can be referenced twice (one stream, two cues): keep one per offset
        lines_.erase(std::unique(lines_.begin(), lines_.end(),
                                 [](const Line& x, const Line& y) { return x.offset == y.offset; }),
                     lines_.end());
        if (lines_.empty()) return Fail(error, number, "no lines");
        // metadata after the lines are sorted; a malformed or stray #@ line is skipped: it only loses a name
        for (std::string_view m : meta) {
            auto cols = Split(m, '\t');
            uint64_t off = 0;
            if (!ParseU64(cols[0], off)) continue;
            Line* l = Find(off);
            if (!l) continue;
            for (size_t i = 1; i < cols.size(); ++i) {
                size_t eq = cols[i].find('=');
                if (eq == std::string_view::npos) continue;
                std::string_view k = cols[i].substr(0, eq), v = cols[i].substr(eq + 1);
                if (k == "speaker") l->speaker = std::string(v);
                else if (k == "speaker_label") l->label = std::string(v);
                else if (k == "event_id") l->event = std::string(v);
                else if (k == "category" && !v.empty()) l->category = std::string(v);
                else if (k == "channel" && !v.empty()) l->channel = std::string(v);
                else if (k == "speaker_color") {
                    uint32_t rgb = 0;
                    if (ParseRgb(v, rgb)) l->color = rgb | 1u << 24;
                } else if (k == "speaker_confidence") {
                    l->confidence = float(std::strtod(std::string(v).c_str(), nullptr));
                }
            }
        }
        return true;
    }

    Line* Find(uint64_t offset) {
        auto it = std::lower_bound(lines_.begin(), lines_.end(), offset,
                                   [](const Line& l, uint64_t v) { return l.offset < v; });
        return it != lines_.end() && it->offset == offset ? &*it : nullptr;
    }

    uint64_t bank_size() const { return bank_size_; }
    const std::string& name() const { return name_; }
    const std::vector<Line>& lines() const { return lines_; }

    // the first line starting in [lo, hi)
    const Line* FirstIn(uint64_t lo, uint64_t hi) const {
        auto it = std::lower_bound(lines_.begin(), lines_.end(), lo,
                                   [](const Line& l, uint64_t v) { return l.offset < v; });
        return it != lines_.end() && it->offset < hi ? &*it : nullptr;
    }
    const Line* Next(const Line* l) const { return l && l + 1 < lines_.data() + lines_.size() ? l + 1 : nullptr; }

private:
    static bool Fail(std::string* error, size_t number, const char* what) {
        if (error) *error = "line " + std::to_string(number) + ": " + what;
        return false;
    }
    uint64_t bank_size_ = 0;
    std::string name_;
    std::vector<Line> lines_;
};

// ZDIR.BIN: 24 byte little endian records {hash, archive, sector in the archive, sector over all, size, checksum}
struct BankPlace {
    uint32_t archive = 0;
    uint64_t start = 0;  // byte offset in ZZDATA<archive>.BIN
    uint64_t size = 0;
};

inline uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// the one file of exactly this size; none (or two, which would be ambiguous) is false
inline bool FindBySize(const uint8_t* zdir, size_t n, uint64_t size, BankPlace* out) {
    int found = 0;
    for (size_t at = 0; at + 24 <= n; at += 24) {
        const uint8_t* r = zdir + at;
        if (Le32(r + 16) != size) continue;
        if (++found > 1) return false;
        out->archive = Le32(r + 4);
        out->start = uint64_t(Le32(r + 8)) * 2048;
        out->size = size;
    }
    return found == 1;
}

// "D:\NFS\ZZDATA3.BIN" and the like (any case, either slash): 3; -1 for any other file
inline int ArchiveIndex(std::string_view path) {
    size_t slash = path.find_last_of("\\/");
    std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    constexpr std::string_view kStem = "ZZDATA", kExt = ".BIN";
    if (name.size() <= kStem.size() + kExt.size()) return -1;
    auto upper_eq = [](std::string_view a, std::string_view b) {
        for (size_t i = 0; i < a.size(); ++i)
            if (char(a[i] >= 'a' && a[i] <= 'z' ? a[i] - 32 : a[i]) != b[i]) return false;
        return true;
    };
    if (!upper_eq(name.substr(0, kStem.size()), kStem) || !upper_eq(name.substr(name.size() - kExt.size()), kExt))
        return -1;
    std::string_view digits = name.substr(kStem.size(), name.size() - kStem.size() - kExt.size());
    uint64_t v = 0;
    if (!ParseU64(digits, v) || v > 255) return -1;
    return int(v);
}

// Which line a read of the bank starts. A stream is read from its start on (the read itself sector aligned, so up
// to 2047 bytes before it) and then on in order; a read that goes on where the last one ended is the same stream.
class Matcher {
public:
    static constexpr uint64_t kWindow = 2048;

    explicit Matcher(const Table* table) : table_(table) {}

    // pos and n are in the bank; data, if not null, the n bytes read. Null for no new line.
    const Line* OnRead(uint64_t pos, uint64_t n, const uint8_t* data) {
        if (!table_ || !n) return nullptr;
        bool continues = pos == last_end_;
        last_end_ = pos + n;
        if (continues) return nullptr;
        uint64_t hi = pos + std::min<uint64_t>(n, kWindow);
        for (const Line* l = table_->FirstIn(pos, hi); l && l->offset < hi; l = table_->Next(l)) {
            if (!data || (l->offset + 4 <= pos + n && std::memcmp(data + (l->offset - pos), "SCHl", 4) == 0)) return l;
        }
        return nullptr;
    }

private:
    const Table* table_;
    uint64_t last_end_ = ~0ull;
};

// The palette: the built-in speakers, then MostWanted/subtitles/speakers.tsv's rows (id \t name \t #RRGGBB) over
// them or beside them. A bad row is skipped.
class Speakers {
public:
    Speakers() : list_(DefaultSpeakers()) {}

    size_t Parse(std::string_view text) {
        size_t added = 0;
        size_t at = 0;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            std::string_view row = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
            at = end == std::string_view::npos ? text.size() : end + 1;
            if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
            if (row.size() >= 3 && std::memcmp(row.data(), "\xEF\xBB\xBF", 3) == 0) row.remove_prefix(3);
            if (row.empty() || row[0] == '#') continue;
            auto cols = Split(row, '\t');
            uint32_t rgb = 0;
            if (cols.size() < 3 || cols[0].empty() || cols[1].empty() || !ParseRgb(cols[2], rgb)) continue;
            Speaker sp{std::string(cols[0]), std::string(cols[1]), rgb};
            auto it = std::find_if(list_.begin(), list_.end(), [&](const Speaker& x) { return x.id == sp.id; });
            if (it != list_.end()) *it = sp;
            else list_.push_back(sp);
            ++added;
        }
        return added;
    }

    const Speaker* Get(std::string_view id) const {
        for (auto& sp : list_)
            if (sp.id == id) return &sp;
        return nullptr;
    }

private:
    std::vector<Speaker> list_;
};

// What a line shows: the name (empty for none) and its colour
struct Who {
    std::string name;
    uint32_t rgb = 0xFFFFFF;
    bool known = false;
};

// a speaker is named only from this confidence on; below it the line stays neutral
inline constexpr float kMinConfidence = 0.7f;

inline Who Resolve(const Line& l, const Speakers& sp) {
    Who w;
    if (l.speaker.empty() || l.confidence < kMinConfidence) return w;
    const Speaker* s = sp.Get(l.speaker);
    w.known = true;
    w.name = !l.label.empty() ? l.label : s ? s->name : l.speaker;
    w.rgb = (l.color >> 24) ? (l.color & 0xFFFFFF) : s ? s->rgb : 0xFFFFFF;
    return w;
}

// One row of text on screen
struct Shown {
    const Line* line = nullptr;
    std::string text, channel;
    double since = 0;  // when this channel's text came up (for a fade in)
    double until = 0;  // when it goes with nothing after it (for a fade out); 0: something follows
};

// What is on screen. Each channel (the cop radio, a bullhorn...) is a queue of its own and gets its own row, so that
// transmissions at once stay apart. On one channel the game reads the next clip while the last still plays: a line
// found before the one showing has ended waits for it, a few at most, and one that would start too late is dropped.
// A clip of the same speaker that follows closely is the same transmission: the last words stay up through the gap
// instead of blinking off.
// The subtitles' clock: wall time that stops while the game is paused, so a line read before a pause goes on where
// it was when the game does (the game holds its speech voice paused too) instead of running out under the pause menu.
class PauseClock {
public:
    // the game's pause state at wall time; call it every frame
    void Set(bool paused, double wall) {
        if (paused && pause_start_ < 0) pause_start_ = wall;
        if (!paused && pause_start_ >= 0) {
            paused_total_ += wall - pause_start_;
            pause_start_ = -1;
        }
    }
    double Now(double wall) const { return (pause_start_ >= 0 ? pause_start_ : wall) - paused_total_; }
    bool paused() const { return pause_start_ >= 0; }

private:
    double paused_total_ = 0, pause_start_ = -1;
};

class Timeline {
public:
    static constexpr double kHold = 0.6;      // seconds a segment stays after its end, and the line after its last
    static constexpr double kBridge = 1.2;    // a gap up to this between two lines of one speaker keeps the text up
    static constexpr double kMaxLate = 6.0;   // a queued line later than this is stale: dropped
    static constexpr size_t kMaxQueue = 4;
    static constexpr size_t kMaxChannels = 3;

    void Add(const Line* line, double now) {
        if (!line) return;
        Channel* c = Get(line->channel);
        if (!c) return;
        double start = now;
        double busy = c->EndOf(now);
        if (busy > now) start = busy;
        if (start - now > kMaxLate) return;
        while (c->queue.size() >= kMaxQueue) c->queue.pop_front();
        c->queue.push_back({line, start});
    }

    void Clear() { channels_.clear(); }

    // the rows to show at now, oldest channel first; drops what has ended
    std::vector<Shown> Rows(double now) {
        std::vector<Shown> out;
        for (auto& c : channels_) {
            Shown s = c.Text(now);
            if (!s.text.empty()) {
                s.channel = c.name;
                out.push_back(s);
            }
        }
        channels_.erase(std::remove_if(channels_.begin(), channels_.end(),
                                       [](const Channel& c) { return c.queue.empty() && c.last.empty(); }),
                        channels_.end());
        return out;
    }

    // the first row's text alone, for the simple case
    std::string Text(double now) {
        auto rows = Rows(now);
        return rows.empty() ? std::string() : rows.front().text;
    }

    size_t queued() const {
        size_t n = 0;
        for (auto& c : channels_) n += c.queue.size();
        return n;
    }

private:
    struct Item {
        const Line* line;
        double start;
    };
    static double LastEnd(const Item& it) {
        double ms = it.line->duration_ms;
        for (auto& s : it.line->segments) ms = std::max(ms, double(s.end_ms));
        return it.start + ms / 1000.0;
    }
    struct Channel {
        std::string name;
        std::deque<Item> queue;
        std::string last;  // the text that bridges a gap of the same speaker
        const Line* last_line = nullptr;
        double last_until = 0;
        double visible_since = -1;  // -1: nothing shown at the last call

        double EndOf(double now) const {
            double end = now;
            for (auto& it : queue) end = std::max(end, LastEnd(it));
            return end;
        }

        Shown Text(double now) {
            // a line ends at its own end (and a hold), or when the next one starts
            while (!queue.empty() &&
                   (now >= LastEnd(queue.front()) + kHold || (queue.size() > 1 && now >= queue[1].start)))
                queue.pop_front();
            Shown s;
            double ends = 0;  // when the segment shown ends on its own
            if (!queue.empty() && now >= queue.front().start) {
                const Item& it = queue.front();
                double t = (now - it.start) * 1000.0;
                const auto& segs = it.line->segments;
                for (size_t i = 0; i < segs.size(); ++i) {
                    double next = i + 1 < segs.size() ? double(segs[i + 1].start_ms) : 1e18;
                    double until = std::min(next, double(segs[i].end_ms) + kHold * 1000.0);
                    if (t >= double(segs[i].start_ms) && t < until) {
                        s.line = it.line;
                        s.text = segs[i].text;
                        ends = it.start + std::min(until, double(segs[i].end_ms) + kHold * 1000.0) / 1000.0;
                        // it fades out only if no piece of this line and no clip of the same speaker comes next
                        bool follows = i + 1 < segs.size() ||
                                       (queue.size() > 1 && !it.line->speaker.empty() &&
                                        queue[1].line->speaker == it.line->speaker && queue[1].start - ends <= kBridge);
                        s.until = follows ? 0 : ends;
                        break;
                    }
                }
                if (s.text.empty() && !segs.empty() && t < double(segs.front().start_ms) && last_line &&
                    last_line->speaker == it.line->speaker && !it.line->speaker.empty() && now < last_until) {
                    s.line = last_line;  // the next clip of the transmission has not begun speaking yet
                    s.text = last;
                }
            }
            if (s.text.empty() && last_line && now < last_until) {
                // the gap before a queued clip of the same speaker
                bool same = !queue.empty() && queue.front().line->speaker == last_line->speaker &&
                            !last_line->speaker.empty() && queue.front().start - now <= kBridge;
                if (same) {
                    s.line = last_line;
                    s.text = last;
                }
            }
            if (s.text.empty()) {
                visible_since = -1;
            } else {
                if (visible_since < 0) visible_since = now;
                s.since = visible_since;
            }
            if (!s.text.empty()) {
                if (ends > 0) {  // a segment of its own, not a bridge
                    last_line = s.line;
                    last = s.text;
                    last_until = ends + kBridge;
                }
            } else if (now >= last_until) {
                last.clear();
                last_line = nullptr;
            }
            return s;
        }
    };

    Channel* Get(const std::string& name) {
        for (auto& c : channels_)
            if (c.name == name) return &c;
        if (channels_.size() >= kMaxChannels) return nullptr;
        channels_.push_back(Channel{name, {}, {}, nullptr, 0});
        return &channels_.back();
    }

    std::deque<Channel> channels_;
};

}  // namespace speech

namespace speech {

// the folders the tables and palettes come from, in the order they apply: root's sub folders by name (not those
// starting with '.', a pack the Mods Loader is still writing), then root itself. Empty if root is not there
inline std::vector<std::filesystem::path> Sources(const std::filesystem::path& root) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return out;
    for (auto& e : std::filesystem::directory_iterator(root, ec)) {
        std::string name = e.path().filename().string();
        if (!name.empty() && name[0] != '.' && e.is_directory(ec)) out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    out.push_back(root);
    return out;
}

// a source's tables: its *.tsv files but the palette, by name
inline std::vector<std::filesystem::path> TableFiles(const std::filesystem::path& dir, std::string_view palette) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
        std::string name = e.path().filename().string();
        if (e.is_regular_file(ec) && name.size() > 4 && name.compare(name.size() - 4, 4, ".tsv") == 0 && name != palette)
            out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace speech

namespace app {
// the frame's subtitle, on the render thread from app::DrawUi
void DrawSpeechSubtitles();
}  // namespace app
