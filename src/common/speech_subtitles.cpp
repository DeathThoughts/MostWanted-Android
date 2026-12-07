// The cop radio's subtitles: the kernel's reads (sdk/runtime/kernel/files.cpp calls app::OnGuestFileRead) matched
// against the transcript table, drawn by app::DrawUi. See src/common/speech_subtitles.h for the format.
#include "common/speech_subtitles.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "app/app.h"
#include "common/menu.h"
#include "common/options.h"
#include "core/log.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace {

constexpr const char* kSpeakersName = "speakers.tsv";

std::filesystem::path SubtitleDir() {
#ifdef __ANDROID__
    return std::filesystem::path("/storage/emulated/0/MostWanted/subtitles");
#else
    return app::ExeDir() / "subtitles";
#endif
}

bool AnyCategory(const game::Options& o) { return o.police_subtitles || o.call_subtitles || o.gameplay_subtitles; }

// a line's category on: police (the default), calls, gameplay; FMV cutscenes stay the game's own (force_subtitles)
bool CategoryOn(const speech::Line& l, const game::Options& o) {
    if (l.category == "calls") return o.call_subtitles;
    if (l.category == "gameplay") return o.gameplay_subtitles;
    return o.police_subtitles;
}

double Wall() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// cFEng's pause count (as src/game/replay.cpp reads it): 0 while the game runs, more under the pause menu and the
// other front-end screens over the world
constexpr uint32_t kPauseDepth = 0x48E954;
bool GamePaused() { return mem::IsCommitted(kPauseDepth) && kernel::R32(kPauseDepth) != 0; }

// a table and the bank it subtitles: written once in Setup, then read only but for the matcher (under g_lock)
struct Bank {
    std::string file;
    speech::Table table;
    speech::BankPlace place;
    speech::Matcher matcher{nullptr};
};

// 0 not tried yet, 1 ready, 2 off for this run (no table, or no bank of its size)
std::atomic<int> g_state{0};
std::once_flag g_once;
std::deque<Bank> g_banks;  // a deque: the matchers point into their own entries
std::mutex g_lock;         // the matchers and the timeline: file threads add, the render thread reads
speech::Timeline g_timeline;
speech::PauseClock g_clock;  // under g_lock: the timeline's time stops while the game is paused
// Phone calls on a timeline of their own: the inbox's message screen counts as a pause (cFEng's pause count is 1) but
// the voicemail it opens plays under it, so their time stops only for this menu. Their text is hidden under the
// game's screens all the same, which show the message themselves.
speech::Timeline g_phone_timeline;
speech::PauseClock g_phone_clock;
std::atomic<int> g_pause_logged{0};
speech::Speakers g_speakers;  // written once in Setup, before g_state turns 1
std::atomic<int> g_logged{0}, g_missed{0};

// A diagnostic for the radio's timing: the game reads a clip seconds before it plays it, out of order, and sometimes
// never plays it, so the read alone cannot time the text. A long clip streams through a ring the decoder walks (found
// by the first probe); a short one is loaded whole into a sample pool and played from a table of 0x40 byte voices
// holding its start. This finds those voices (words pointing at the start of a clip read last, by a scan of guest
// memory each second) and logs each voice's 16 words whenever they change, to find which word is its play position.
struct Clip {
    uint32_t id, buf, n;
    double t;
};
std::mutex g_clips_lock;
std::deque<Clip> g_clips;
std::atomic<uint32_t> g_clip_id{0};
std::atomic<int> g_probe_lines{0};
constexpr int kProbeLines = 9000;

void ProbeLoop() {
    const uint8_t* base = static_cast<const uint8_t*>(kernel::HostPtr(0));
    struct Slot {
        uint32_t words[16] = {};
        double seen = 0;
    };
    std::unordered_map<uint32_t, Slot> slots;  // a voice's 0x40 byte entry by address
    double next_scan = 0;
    while (g_probe_lines.load() < kProbeLines) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const double now = Wall();
        if (now >= next_scan) {
            next_scan = now + 1.0;
            std::vector<Clip> clips;
            {
                std::lock_guard<std::mutex> lock(g_clips_lock);
                for (auto& c : g_clips)
                    if (now - c.t < 30) clips.push_back(c);
            }
            if (!clips.empty()) {
                uint32_t lo = UINT32_MAX, hi = 0;
                for (auto& c : clips) {
                    lo = std::min(lo, c.buf);
                    hi = std::max(hi, c.buf + 0x40);
                }
                auto scan = [&](uint32_t from, uint64_t to) {
                    for (uint64_t page = from; page < to; page += mem::kPage) {
                        if (!mem::IsCommitted(uint32_t(page))) continue;
                        const uint8_t* p = base + page;
                        for (uint32_t i = 0; i < mem::kPage; i += 4) {
                            uint32_t v;
                            std::memcpy(&v, p + i, 4);
                            if (v < lo || v >= hi) continue;
                            uint32_t at = uint32_t(page) + i;
                            for (auto& c : clips) {
                                if (v < c.buf || v >= c.buf + 0x40) continue;
                                bool inside = false;  // the sound data itself
                                for (auto& d : clips) inside |= at >= d.buf && at < d.buf + d.n;
                                if (inside) break;
                                uint32_t entry = at & ~0x3Fu;
                                auto it = slots.find(entry);
                                if (it == slots.end() && slots.size() < 64) {
                                    slots[entry].seen = now;
                                    if (g_probe_lines.fetch_add(1) < kProbeLines)
                                        LOGR("speech: voice %08X (word at +0x%X) holds #%u+0x%X", entry, at - entry, c.id,
                                             v - c.buf);
                                } else if (it != slots.end()) {
                                    it->second.seen = now;
                                }
                                break;
                            }
                        }
                    }
                };
                scan(mem::kContiguousBase, uint64_t(mem::kContiguousBase) + mem::kPhysicalSize);
                scan(mem::kUserLow, mem::kUserHigh);
            }
            for (auto it = slots.begin(); it != slots.end();)
                it = now - it->second.seen > 90 ? slots.erase(it) : std::next(it);
        }
        for (auto& [entry, slot] : slots) {
            if (!mem::IsCommitted(entry)) continue;
            uint32_t w[16];
            std::memcpy(w, base + entry, sizeof(w));
            if (std::memcmp(w, slot.words, sizeof(w)) == 0) continue;
            std::memcpy(slot.words, w, sizeof(w));
            if (g_probe_lines.fetch_add(1) >= kProbeLines) break;
            LOGR("speech: voice %08X: %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X",
                 entry, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14],
                 w[15]);
        }
    }
    LOGR("speech: probe done");
}

uint32_t NoteClip(const uint8_t* bytes, uint32_t n) {
    if (!bytes) return 0;
    uint32_t buf = uint32_t(bytes - static_cast<const uint8_t*>(kernel::HostPtr(0)));
    uint32_t id = g_clip_id.fetch_add(1) + 1;
    if (g_probe_lines.load() >= kProbeLines) return id;
    {
        std::lock_guard<std::mutex> lock(g_clips_lock);
        g_clips.push_back({id, buf, n, Wall()});
        while (g_clips.size() > 24) g_clips.pop_front();
    }
    static std::once_flag once;
    std::call_once(once, [] { std::thread(ProbeLoop).detach(); });
    return id;
}

std::string ReadText(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return f ? std::string(std::istreambuf_iterator<char>(f), {}) : std::string();
}

// once, on the first read of an archive: the tables, then each bank's place in ZDIR.BIN beside the archive
void Setup(const std::string& archive_path) {
    size_t slash = archive_path.find_last_of("\\/");
    std::string zdir = (slash == std::string::npos ? std::string() : archive_path.substr(0, slash + 1)) + "ZDIR.BIN";
    std::vector<uint8_t> dir;
    if (!kernel::ReadGameFile(zdir, dir)) {
        LOGR("speech: %s cannot be read, speech subtitles off", zdir.c_str());
        g_state = 2;
        return;
    }
    // every source's tables, a later one for the same bank in place of the earlier (speech::Sources)
    std::vector<Bank> found;
    for (auto& source : speech::Sources(SubtitleDir())) {
        for (auto& path : speech::TableFiles(source, kSpeakersName)) {
            Bank b;
            b.file = (source == SubtitleDir() ? std::string() : source.filename().string() + "/") + path.filename().string();
            std::string error;
            if (!b.table.Parse(ReadText(path), &error)) {
                LOGR("speech: table %s rejected (%s)", b.file.c_str(), error.c_str());
                continue;
            }
            if (!speech::FindBySize(dir.data(), dir.size(), b.table.bank_size(), &b.place)) {
                LOGR("speech: %s: no single file of %llu bytes in %s (another language's bank?)", b.file.c_str(),
                     (unsigned long long)b.table.bank_size(), zdir.c_str());
                continue;
            }
            auto same = std::find_if(found.begin(), found.end(),
                                     [&](const Bank& x) { return x.table.bank_size() == b.table.bank_size(); });
            if (same != found.end()) {
                LOGR("speech: %s replaces %s", b.file.c_str(), same->file.c_str());
                *same = std::move(b);
            } else {
                found.push_back(std::move(b));
            }
        }
        std::string pal = ReadText(source / kSpeakersName);
        if (!pal.empty()) LOGR("speech: %zu speakers from %s", g_speakers.Parse(pal), (source / kSpeakersName).c_str());
    }
    for (auto& b : found) {
        g_banks.push_back(std::move(b));
        g_banks.back().matcher = speech::Matcher(&g_banks.back().table);
    }
    if (g_banks.empty()) {
        LOGR("speech: no subtitle table for this disc in %s, speech subtitles off", SubtitleDir().string().c_str());
        g_state = 2;
        return;
    }
    for (auto& b : g_banks) {
        size_t shown = 0, named = 0;
        for (auto& l : b.table.lines()) {
            shown += !l.segments.empty();
            named += speech::Resolve(l, g_speakers).known;
        }
        LOGR("speech: %s: %zu lines (%zu with text, %zu named), bank in ZZDATA%u.BIN at 0x%llX", b.file.c_str(),
             b.table.lines().size(), shown, named, b.place.archive, (unsigned long long)b.place.start);
    }
    g_state = 1;
}

}  // namespace

namespace app {

// every read of a guest file, on the thread that reads: cheap unless it is the bank's archive
void OnGuestFileRead(const std::string& xbox, uint64_t pos, uint32_t n, const uint8_t* data) {
    if (!AnyCategory(game::Opt()) || g_state.load(std::memory_order_relaxed) == 2 || !n) return;
    int archive = speech::ArchiveIndex(xbox);
    if (archive < 0) return;
    if (g_state.load(std::memory_order_acquire) == 0) std::call_once(g_once, Setup, xbox);
    if (g_state.load(std::memory_order_acquire) != 1) return;
    for (Bank& bank : g_banks) {
        if (uint32_t(archive) != bank.place.archive) continue;
        uint64_t end = pos + n, lo = bank.place.start, hi = bank.place.start + bank.place.size;
        if (end <= lo || pos >= hi) continue;
        // the part inside the bank, in bank offsets
        uint64_t from = std::max(pos, lo), to = std::min(end, hi);
        const uint8_t* bytes = data ? data + (from - pos) : nullptr;
        const uint32_t clip = NoteClip(bytes, uint32_t(to - from));
        const uint32_t at = bytes ? uint32_t(bytes - static_cast<const uint8_t*>(kernel::HostPtr(0))) : 0;
        std::lock_guard<std::mutex> lock(g_lock);
        const speech::Line* line = bank.matcher.OnRead(from - lo, to - from, bytes);
        if (line && !CategoryOn(*line, game::Opt())) line = nullptr;
        if (line) {
            if (line->channel == "phone") g_phone_timeline.Add(line, g_phone_clock.Now(Wall()));
            else g_timeline.Add(line, g_clock.Now(Wall()));
            if (g_logged.fetch_add(1) < 600)
                LOGR("speech: %s line at 0x%llX (read 0x%llX+0x%llX #%u @%08X) %ums [%s %.2f]: %s", bank.table.name().c_str(),
                     (unsigned long long)line->offset, (unsigned long long)(from - lo), (unsigned long long)(to - from),
                     clip, at, line->duration_ms, line->speaker.empty() ? "?" : line->speaker.c_str(), double(line->confidence),
                     line->segments.empty() ? "(no text)" : line->segments.front().text.c_str());
        } else if (from - lo != 0 && g_missed.fetch_add(1) < 400) {
            // the reads that start no line: their sizes and places tell how the game streams speech
            LOGR("speech: %s read 0x%llX+0x%llX #%u @%08X starts no line", bank.table.name().c_str(),
                 (unsigned long long)(from - lo), (unsigned long long)(to - from), clip, at);
        }
    }
}

namespace {

ImU32 Rgba(uint32_t rgb, float alpha) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, int(std::clamp(alpha, 0.0f, 1.0f) * 255));
}

struct Word {
    std::string text;
    ImU32 color;
    float width;
};

// the name and the line in words, each its colour, wrapped to width and centred
void DrawRow(ImDrawList* dl, ImFont* font, float px, float wrap, float center_x, float& bottom, const std::string& name,
             ImU32 name_color, const std::string& text, ImU32 text_color, float bg, bool outline, float u, float alpha) {
    auto fade = [&](ImU32 c) {
        return (c & ~IM_COL32_A_MASK) | (ImU32(float((c >> IM_COL32_A_SHIFT) & 0xFF) * alpha) << IM_COL32_A_SHIFT);
    };
    name_color = fade(name_color);
    text_color = fade(text_color);
    std::vector<Word> words;
    auto split = [&](const std::string& s, ImU32 c) {
        size_t at = 0;
        while (at < s.size()) {
            size_t sp = s.find(' ', at);
            std::string w = s.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
            if (!w.empty()) words.push_back({w, c, font->CalcTextSizeA(px, FLT_MAX, 0, w.c_str()).x});
            if (sp == std::string::npos) break;
            at = sp + 1;
        }
    };
    if (!name.empty()) split(name + ":", name_color);
    split(text, text_color);
    if (words.empty()) return;
    const float space = font->CalcTextSizeA(px, FLT_MAX, 0, " ").x;
    std::vector<std::pair<size_t, size_t>> lines;  // [from, to) words
    std::vector<float> widths;
    size_t from = 0;
    float w = 0;
    for (size_t i = 0; i < words.size(); ++i) {
        float add = (i == from ? 0 : space) + words[i].width;
        if (i > from && w + add > wrap) {
            lines.push_back({from, i});
            widths.push_back(w);
            from = i;
            w = words[i].width;
        } else {
            w += add;
        }
    }
    lines.push_back({from, words.size()});
    widths.push_back(w);
    const float line_h = px * 1.15f, pad = 6 * u;
    const float height = line_h * float(lines.size());
    float top = bottom - height;
    if (bg > 0) {
        float maxw = *std::max_element(widths.begin(), widths.end());
        dl->AddRectFilled(ImVec2(center_x - maxw / 2 - pad, top - pad), ImVec2(center_x + maxw / 2 + pad, bottom + pad),
                          IM_COL32(0, 0, 0, int(bg * alpha * 255)), 4 * u);
    }
    const ImU32 dark = fade(IM_COL32(0, 0, 0, 230));
    const float o = std::max(1.0f, u);
    for (size_t l = 0; l < lines.size(); ++l) {
        float x = center_x - widths[l] / 2, y = top + line_h * float(l);
        for (size_t i = lines[l].first; i < lines[l].second; ++i) {
            const char* t = words[i].text.c_str();
            if (outline) {
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dy = -1; dy <= 1; ++dy)
                        if (dx || dy) dl->AddText(font, px, ImVec2(x + dx * o, y + dy * o), dark, t);
                dl->AddText(font, px, ImVec2(x + 2 * o, y + 2 * o), fade(IM_COL32(0, 0, 0, 150)), t);  // shadow
            }
            dl->AddText(font, px, ImVec2(x, y), words[i].color, t);
            x += words[i].width + space;
        }
    }
    bottom = top - pad * 2.5f;  // the next row above this one
}

}  // namespace

void DrawSpeechSubtitles() {
    const game::Options& o = game::Opt();
    if (!AnyCategory(o) || g_state.load(std::memory_order_acquire) != 1) return;
    // paused (the game's pause menu, or this menu over it): nothing shown and the subtitles' time stopped, so the
    // line goes on with the game's voice after it
    const bool paused = GamePaused() || MenuOpen();
    const double wall = Wall();
    std::vector<speech::Shown> rows;
    double now;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (paused != g_clock.paused() && g_pause_logged.fetch_add(1) < 80)
            LOGR("speech: %s (pause count %u, menu %d)", paused ? "paused" : "resumed",
                 mem::IsCommitted(kPauseDepth) ? kernel::R32(kPauseDepth) : 0u, int(MenuOpen()));
        g_clock.Set(paused, wall);
        g_phone_clock.Set(MenuOpen(), wall);
        now = g_clock.Now(wall);
        // a call's rows on its own clock: their since and until are moved onto the radio's for the fades
        const double phone_now = g_phone_clock.Now(wall);
        std::vector<speech::Shown> phone = g_phone_timeline.Rows(phone_now);
        if (!paused) {
            rows = g_timeline.Rows(now);
            for (auto& r : phone) {
                r.since += now - phone_now;
                if (r.until > 0) r.until += now - phone_now;
                rows.push_back(r);
            }
        }
    }
    if (rows.empty()) return;
    // two rows at most, so the radio does not cover the road: the newest in full, the one before it smaller and
    // fainter above it
    std::stable_sort(rows.begin(), rows.end(), [](const speech::Shown& a, const speech::Shown& b) { return a.since < b.since; });
    if (rows.size() > 2) rows.erase(rows.begin(), rows.end() - 2);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float u = screen.y / 480.0f;
    const float px = 15 * u * float(std::clamp<uint32_t>(o.subtitle_size, 50, 250)) / 100.0f;
    float bottom = screen.y * float(std::clamp<uint32_t>(o.subtitle_position, 40, 95)) / 100.0f;
    const uint32_t style = o.subtitle_style;  // 0 classic, 1 modern, 2 full colour
    const float bg = style == 0 ? 0.0f : float(std::min<uint32_t>(o.subtitle_background, 100)) / 100.0f;
    constexpr double kFadeIn = 0.15, kFadeOut = 0.3;
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
        const bool primary = it == rows.rbegin();
        const float size = primary ? px : px * 0.85f;
        // about 42 characters a line, as film subtitles: wider reads as a block
        const float wrap = std::min(screen.x * 0.62f, font->CalcTextSizeA(size, FLT_MAX, 0, "abcdefghijklmnopqrstuvwxyz abcdefghijklmno").x);
        float alpha = float(std::clamp((now - it->since) / kFadeIn, 0.0, 1.0));
        if (it->until > 0) alpha *= float(std::clamp((it->until - now) / kFadeOut, 0.0, 1.0));
        if (!primary) alpha *= 0.7f;
        if (alpha <= 0.01f) continue;
        speech::Who who = it->line ? speech::Resolve(*it->line, g_speakers) : speech::Who{};
        const bool colored = o.subtitle_colors && style != 0 && who.known;
        const ImU32 white = IM_COL32(255, 255, 255, 255);
        const ImU32 name_color = colored ? Rgba(who.rgb, 1) : white;
        const ImU32 text_color = colored && style == 2 ? Rgba(who.rgb, 1) : white;
        const std::string name = o.subtitle_names && who.known ? who.name : std::string();
        DrawRow(dl, font, size, wrap, screen.x / 2, bottom, name, name_color, it->text, text_color, bg,
                o.subtitle_outline || style == 0, u, alpha);
    }
}

}  // namespace app
