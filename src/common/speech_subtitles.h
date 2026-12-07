// Subtitles for the cop radio (and later other in-game speech) from a transcript table the player supplies. EA's
// mixer decodes speech in guest code into one PCM voice, so the host cannot tell which line plays from the sound;
// it can tell which recording the game reads. Each line of CopSpeech_EN.big is an EA SCHl stream at a known byte
// offset of the bank; the bank sits inside a ZZDATA<n>.BIN archive at the sector ZDIR.BIN gives, so a kernel read of
// that archive maps back to a bank offset and from it to the transcript (src/common/speech_subtitles.cpp hooks the
// reads, sdk/runtime/kernel/files.cpp calls it).
//
// The table, /storage/emulated/0/MostWanted/subtitles/copspeech_ptbr.tsv, UTF-8, made from the bank by the build
// repo's tools: a header "#copspeech-ptbr v1 bank_size=<bytes>", then one line per stream reference:
//   offset \t duration_ms \t start_ms|end_ms|text \t start_ms|end_ms|text ...
// Lines starting with '#' are comments. Only this header's logic is here, without the kernel or ImGui, so that
// tools/tests/speech_subtitles_test.cpp can check it on any host.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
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
};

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

class Table {
public:
    // false and a reason on a malformed table; a bad line rejects the whole table rather than show wrong text
    bool Parse(std::string_view text, std::string* error) {
        lines_.clear();
        bank_size_ = 0;
        size_t at = 0, number = 0;
        bool header = false;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            std::string_view row = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
            at = end == std::string_view::npos ? text.size() : end + 1;
            ++number;
            if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
            if (number == 1 && row.size() >= 3 && std::memcmp(row.data(), "\xEF\xBB\xBF", 3) == 0) row.remove_prefix(3);
            if (row.empty()) continue;
            if (row[0] == '#') {
                constexpr std::string_view kHead = "#copspeech-ptbr v1 bank_size=";
                if (!header && row.substr(0, kHead.size()) == kHead) {
                    if (!ParseU64(row.substr(kHead.size()), bank_size_) || !bank_size_) return Fail(error, number, "bank size");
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
                line.segments.push_back({uint32_t(s), uint32_t(e), std::string(t)});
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
        return true;
    }

    uint64_t bank_size() const { return bank_size_; }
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

// What is on screen. The radio reads its next line while the last still plays, so a line found before the one
// showing has ended waits for it, a few at most; one that would start too late is dropped.
class Timeline {
public:
    static constexpr double kHold = 0.6;      // seconds a segment stays after its end, and the line after its last
    static constexpr double kMaxLate = 6.0;   // a queued line later than this is stale: dropped
    static constexpr size_t kMaxQueue = 3;

    void Add(const Line* line, double now) {
        if (!line) return;
        double start = now;
        double busy = EndOf(now);
        if (busy > now) start = busy;
        if (start - now > kMaxLate) return;
        while (queue_.size() >= kMaxQueue) queue_.pop_front();
        queue_.push_back({line, start});
    }

    void Clear() { queue_.clear(); }

    // the text to show at now, empty for none; drops what has ended
    std::string_view Text(double now) {
        // a line ends at its own end, or when the next one starts
        while (!queue_.empty() && (now >= End(queue_.front()) || (queue_.size() > 1 && now >= queue_[1].start)))
            queue_.pop_front();
        if (queue_.empty() || now < queue_.front().start) return {};
        const Item& it = queue_.front();
        double t = (now - it.start) * 1000.0;
        const auto& segs = it.line->segments;
        for (size_t i = 0; i < segs.size(); ++i) {
            double next = i + 1 < segs.size() ? double(segs[i + 1].start_ms) : 1e18;
            double until = std::min(next, double(segs[i].end_ms) + kHold * 1000.0);
            if (t >= double(segs[i].start_ms) && t < until) return segs[i].text;
        }
        return {};
    }

    size_t queued() const { return queue_.size(); }

private:
    struct Item {
        const Line* line;
        double start;
    };
    static double End(const Item& it) {
        double ms = it.line->duration_ms;
        for (auto& s : it.line->segments) ms = std::max(ms, double(s.end_ms));
        return it.start + ms / 1000.0 + kHold;
    }
    double EndOf(double now) const {
        double end = now;
        for (auto& it : queue_) end = std::max(end, End(it) - kHold);
        return end;
    }
    std::deque<Item> queue_;
};

}  // namespace speech

namespace app {
// the frame's subtitle, on the render thread from app::DrawUi
void DrawSpeechSubtitles();
}  // namespace app
