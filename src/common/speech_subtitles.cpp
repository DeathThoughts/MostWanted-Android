// The cop radio's subtitles: the kernel's reads (sdk/runtime/kernel/files.cpp calls app::OnGuestFileRead) matched
// against the transcript table, drawn by app::DrawUi. See src/common/speech_subtitles.h for the format.
#include "common/speech_subtitles.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>

#include "app/app.h"
#include "common/menu.h"
#include "common/options.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace {

constexpr const char* kTableName = "copspeech_ptbr.tsv";
constexpr const char* kSpeakersName = "speakers.tsv";

std::filesystem::path SubtitleDir() {
#ifdef __ANDROID__
    return std::filesystem::path("/storage/emulated/0/MostWanted/subtitles");
#else
    return app::ExeDir() / "subtitles";
#endif
}
std::filesystem::path TablePath() { return SubtitleDir() / kTableName; }

bool AnyCategory(const game::Options& o) { return o.police_subtitles || o.call_subtitles || o.gameplay_subtitles; }

// a line's category on: police (the default), calls, gameplay; cutscenes stay the game's own (force_subtitles)
bool CategoryOn(const speech::Line& l, const game::Options& o) {
    if (l.category == "calls") return o.call_subtitles;
    if (l.category == "gameplay") return o.gameplay_subtitles;
    return o.police_subtitles;
}

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// 0 not tried yet, 1 ready, 2 off for this run (no table, or no bank of its size)
std::atomic<int> g_state{0};
std::once_flag g_once;
speech::Table g_table;
speech::BankPlace g_bank;
std::mutex g_lock;  // the matcher and the timeline: file threads add, the render thread reads
speech::Matcher g_matcher(&g_table);
speech::Timeline g_timeline;
speech::Speakers g_speakers;  // written once in Setup, before g_state turns 1
std::atomic<int> g_logged{0}, g_missed{0};

// once, on the first read of an archive: the table, then the bank's place in ZDIR.BIN beside the archive
void Setup(const std::string& archive_path) {
    std::string text;
    {
        std::ifstream f(TablePath(), std::ios::binary);
        if (!f) {
            LOGR("speech: no subtitle table at %s, cop radio subtitles off", TablePath().string().c_str());
            g_state = 2;
            return;
        }
        text.assign(std::istreambuf_iterator<char>(f), {});
    }
    std::string error;
    if (!g_table.Parse(text, &error)) {
        LOGR("speech: subtitle table %s rejected (%s)", TablePath().string().c_str(), error.c_str());
        g_state = 2;
        return;
    }
    size_t slash = archive_path.find_last_of("\\/");
    std::string zdir = (slash == std::string::npos ? std::string() : archive_path.substr(0, slash + 1)) + "ZDIR.BIN";
    std::vector<uint8_t> dir;
    if (!kernel::ReadGameFile(zdir, dir)) {
        LOGR("speech: %s cannot be read, cop radio subtitles off", zdir.c_str());
        g_state = 2;
        return;
    }
    if (!speech::FindBySize(dir.data(), dir.size(), g_table.bank_size(), &g_bank)) {
        LOGR("speech: no single file of %llu bytes in %s (another language's bank?), cop radio subtitles off",
             (unsigned long long)g_table.bank_size(), zdir.c_str());
        g_state = 2;
        return;
    }
    {
        std::ifstream f(SubtitleDir() / kSpeakersName, std::ios::binary);
        if (f) {
            std::string pal((std::istreambuf_iterator<char>(f)), {});
            LOGR("speech: %zu speakers from %s", g_speakers.Parse(pal), kSpeakersName);
        }
    }
    size_t shown = 0, named = 0;
    for (auto& l : g_table.lines()) {
        shown += !l.segments.empty();
        named += speech::Resolve(l, g_speakers).known;
    }
    LOGR("speech: %zu lines with a named speaker", named);
    LOGR("speech: %zu lines (%zu with text), bank in ZZDATA%u.BIN at 0x%llX", g_table.lines().size(), shown,
         g_bank.archive, (unsigned long long)g_bank.start);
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
    if (g_state.load(std::memory_order_acquire) != 1 || uint32_t(archive) != g_bank.archive) return;
    uint64_t end = pos + n, lo = g_bank.start, hi = g_bank.start + g_bank.size;
    if (end <= lo || pos >= hi) return;
    // the part inside the bank, in bank offsets
    uint64_t from = std::max(pos, lo), to = std::min(end, hi);
    const uint8_t* bytes = data ? data + (from - pos) : nullptr;
    std::lock_guard<std::mutex> lock(g_lock);
    const speech::Line* line = g_matcher.OnRead(from - lo, to - from, bytes);
    if (line && !CategoryOn(*line, game::Opt())) line = nullptr;
    if (line) {
        g_timeline.Add(line, Now());
        if (g_logged.fetch_add(1) < 300)
            LOGR("speech: line at 0x%llX (read 0x%llX+0x%llX) %ums [%s %.2f]: %s", (unsigned long long)line->offset,
                 (unsigned long long)(from - lo), (unsigned long long)(to - from), line->duration_ms,
                 line->speaker.empty() ? "?" : line->speaker.c_str(), double(line->confidence),
                 line->segments.empty() ? "(no text)" : line->segments.front().text.c_str());
    } else if (from - lo != 0 && g_missed.fetch_add(1) < 100) {
        // the reads that start no line: their sizes and places tell how the game streams speech
        LOGR("speech: read 0x%llX+0x%llX starts no line", (unsigned long long)(from - lo),
             (unsigned long long)(to - from));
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
             ImU32 name_color, const std::string& text, ImU32 text_color, float bg, bool outline, float u) {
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
                          IM_COL32(0, 0, 0, int(bg * 255)), 4 * u);
    }
    const ImU32 dark = IM_COL32(0, 0, 0, 230);
    const float o = std::max(1.0f, u);
    for (size_t l = 0; l < lines.size(); ++l) {
        float x = center_x - widths[l] / 2, y = top + line_h * float(l);
        for (size_t i = lines[l].first; i < lines[l].second; ++i) {
            const char* t = words[i].text.c_str();
            if (outline) {
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dy = -1; dy <= 1; ++dy)
                        if (dx || dy) dl->AddText(font, px, ImVec2(x + dx * o, y + dy * o), dark, t);
                dl->AddText(font, px, ImVec2(x + 2 * o, y + 2 * o), IM_COL32(0, 0, 0, 150), t);  // shadow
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
    std::vector<speech::Shown> rows;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        rows = g_timeline.Rows(Now());
    }
    if (rows.empty() || MenuOpen()) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float u = screen.y / 480.0f;
    const float px = 15 * u * float(std::clamp<uint32_t>(o.subtitle_size, 50, 250)) / 100.0f;
    const float wrap = screen.x * 0.7f;
    float bottom = screen.y * float(std::clamp<uint32_t>(o.subtitle_position, 40, 95)) / 100.0f;
    const uint32_t style = o.subtitle_style;  // 0 classic, 1 modern, 2 full colour
    const float bg = style == 0 ? 0.0f : float(std::min<uint32_t>(o.subtitle_background, 100)) / 100.0f;
    // the newest channel lowest, the others stacked above it
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
        speech::Who who = it->line ? speech::Resolve(*it->line, g_speakers) : speech::Who{};
        const bool colored = o.subtitle_colors && style != 0 && who.known;
        const ImU32 white = IM_COL32(255, 255, 255, 255);
        const ImU32 name_color = colored ? Rgba(who.rgb, 1) : white;
        const ImU32 text_color = colored && style == 2 ? Rgba(who.rgb, 1) : white;
        const std::string name = o.subtitle_names && who.known ? who.name : std::string();
        DrawRow(dl, font, px, wrap, screen.x / 2, bottom, name, name_color, it->text, text_color, bg,
                o.subtitle_outline || style == 0, u);
    }
}

}  // namespace app
