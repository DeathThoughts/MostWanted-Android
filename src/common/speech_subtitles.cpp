// The cop radio's subtitles: the kernel's reads (sdk/runtime/kernel/files.cpp calls app::OnGuestFileRead) matched
// against the transcript table, drawn by app::DrawUi. See src/common/speech_subtitles.h for the format.
#include "common/speech_subtitles.h"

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

std::filesystem::path TablePath() {
#ifdef __ANDROID__
    return std::filesystem::path("/storage/emulated/0/MostWanted/subtitles") / kTableName;
#else
    return app::ExeDir() / "subtitles" / kTableName;
#endif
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
    size_t shown = 0;
    for (auto& l : g_table.lines()) shown += !l.segments.empty();
    LOGR("speech: %zu lines (%zu with text), bank in ZZDATA%u.BIN at 0x%llX", g_table.lines().size(), shown,
         g_bank.archive, (unsigned long long)g_bank.start);
    g_state = 1;
}

}  // namespace

namespace app {

// every read of a guest file, on the thread that reads: cheap unless it is the bank's archive
void OnGuestFileRead(const std::string& xbox, uint64_t pos, uint32_t n, const uint8_t* data) {
    if (!game::Opt().police_subtitles || g_state.load(std::memory_order_relaxed) == 2 || !n) return;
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
    if (line) {
        g_timeline.Add(line, Now());
        if (g_logged.fetch_add(1) < 300)
            LOGR("speech: line at 0x%llX (read 0x%llX+0x%llX) %ums: %s", (unsigned long long)line->offset,
                 (unsigned long long)(from - lo), (unsigned long long)(to - from), line->duration_ms,
                 line->segments.empty() ? "(no text)" : line->segments.front().text.c_str());
    } else if (from - lo != 0 && g_missed.fetch_add(1) < 100) {
        // the reads that start no line: their sizes and places tell how the game streams speech
        LOGR("speech: read 0x%llX+0x%llX starts no line", (unsigned long long)(from - lo),
             (unsigned long long)(to - from));
    }
}

void DrawSpeechSubtitles() {
    if (!game::Opt().police_subtitles || g_state.load(std::memory_order_acquire) != 1) return;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        text = std::string(g_timeline.Text(Now()));
    }
    if (text.empty() || MenuOpen()) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float u = screen.y / 480.0f, px = 15 * u, wrap = screen.x * 0.7f;
    const ImVec2 size = font->CalcTextSizeA(px, FLT_MAX, wrap, text.c_str());
    const float pad = 6 * u;
    const ImVec2 p0((screen.x - size.x) / 2 - pad, screen.y * 0.80f - size.y / 2 - pad),
        p1((screen.x + size.x) / 2 + pad, screen.y * 0.80f + size.y / 2 + pad);
    dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 140), 4 * u);
    const ImVec2 at(p0.x + pad, p0.y + pad);
    dl->AddText(font, px, ImVec2(at.x + u, at.y + u), IM_COL32(0, 0, 0, 220), text.c_str(), nullptr, wrap);
    dl->AddText(font, px, at, IM_COL32(255, 255, 255, 255), text.c_str(), nullptr, wrap);
}

}  // namespace app
