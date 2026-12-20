#pragma once
// Wintainer overview (hub) rules that need no window, socket or VM: which workspaces the overview shows,
// which of them it streams, where their tiles go and what each tile says. Unit-tested
// (tests/native/hub_model_tests.cpp); main.cpp only wires them to Win32.
#include "host/ui_settings.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dbi::hub {
using Json = nlohmann::json;

// A canonical lowercase 8-4-4-4-12 id, the form dbictl uses for workspace and container ids.
inline bool canonical_id(const std::string& text) {
    if (text.size() != 36) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}
// Reads that never throw on a value of the wrong type (dbictl output is ours, but parsed defensively).
inline bool ok_flag(const Json& json) {
    return json.is_object() && json.contains("ok") && json["ok"].is_boolean() && json["ok"].get<bool>();
}
inline std::string text_field(const Json& json, const char* key) {
    return json.is_object() && json.contains(key) && json[key].is_string() ? json[key].get<std::string>() : std::string();
}
inline std::string error_code(const Json& json) {
    return json.is_object() && json.contains("error") ? text_field(json["error"], "code") : std::string();
}
// Cuts UTF-8 text to at most `limit` bytes without splitting a character.
inline void truncate_utf8(std::string& text, size_t limit) {
    if (text.size() <= limit) return;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    text.resize(end);
}

struct VmRow {
    std::string id, state, container, label, created_at;
};
// States in which a workspace is gone or never came up: the overview leaves those out.
inline bool finished(const std::string& state) {
    return state == "Stopped" || state == "Failed" || state == "NeedsReconcile";
}
// What a `dbictl workspace list` result means for the tiles: a list, no broker (nothing runs), or a
// failure that says nothing about the workspaces (a busy broker pipe, a timeout) and keeps the tiles.
enum class ListState { ok, no_broker, failed };
inline ListState list_state(const Json& response) {
    if (ok_flag(response)) return ListState::ok;
    return error_code(response) == "broker_unavailable" ? ListState::no_broker : ListState::failed;
}
// The workspaces in progress, oldest first. Records that are not objects or lack a canonical id are
// skipped; a container id is kept only in canonical form.
inline std::vector<VmRow> rows_from_list(const Json& response) {
    std::vector<VmRow> rows;
    if (!ok_flag(response) || !response.contains("result")) return rows;
    const auto& result = response["result"];
    if (!result.is_object() || !result.contains("workspaces") || !result["workspaces"].is_array()) return rows;
    for (const auto& record : result["workspaces"]) {
        if (!record.is_object()) continue;
        VmRow row{text_field(record, "id"), text_field(record, "state"), text_field(record, "container_id"),
                  text_field(record, "label"), text_field(record, "created_at")};
        if (!canonical_id(row.id) || row.state.empty() || finished(row.state)) continue;
        if (!canonical_id(row.container)) row.container.clear();
        if (row.label.empty()) row.label = row.id.substr(0, 8);
        truncate_utf8(row.label, 64);
        truncate_utf8(row.state, 32);
        rows.push_back(std::move(row));
    }
    std::sort(rows.begin(), rows.end(), [](const VmRow& a, const VmRow& b) {
        return a.created_at != b.created_at ? a.created_at < b.created_at : a.id < b.id;
    });
    return rows;
}

// The overview takes a workspace's live-view stream only while it runs, has a container, and no window
// of its own shows it (the guest streams to one viewer at a time).
inline bool should_stream(const VmRow& row, bool window_open, bool opening) {
    return row.state == "Running" && !row.container.empty() && !window_open && !opening;
}
// Wait before binding again after `failures` failed binds in a row: 1, 2, 4, 8, then 10 s.
inline unsigned retry_ms(unsigned failures) {
    return failures == 0 ? 0u : (std::min)(10000u, 1000u << (std::min)(failures - 1, 4u));
}

// Elapsed time for a start requested in this window. The duration of setup is not known in advance.
inline std::wstring start_caption(uint64_t seconds, ui::Language language) {
    auto text = std::wstring(ui::pick(language, L"새 VM 준비 중", L"Preparing a new VM"));
    text += L" · " + std::to_wstring(seconds / 60) + (seconds % 60 < 10 ? L":0" : L":") + std::to_wstring(seconds % 60);
    if (seconds >= 60) text += ui::pick(language, L" · Windows 호환성 검증 시 15분 이상 걸릴 수 있습니다",
                                      L" · Windows compatibility checks can take 15 minutes or more");
    return text;
}

// What a tile says under its picture.
struct Size { uint32_t width, height; };
enum class Picture { none, screen, windows };
inline std::wstring state_text(const std::string& state, bool window_open, bool opening, bool connected, Picture picture,
                               ui::Language language = ui::Language::ko, Size frame = {}) {
    const auto say = [language](const wchar_t* ko, const wchar_t* en) { return std::wstring(ui::pick(language, ko, en)); };
    if (state == "Preparing") return say(L"이미지 준비 중", L"Preparing the image");
    if (state == "Starting") return say(L"시작 중", L"Starting");
    if (state == "Stopping") return say(L"끄는 중", L"Stopping");
    if (state != "Running") {
        std::wstring shown = say(L"상태: ", L"State: ");
        for (const char c : state) shown += static_cast<unsigned char>(c) < 0x80 ? static_cast<wchar_t>(c) : L'?';
        return shown;
    }
    if (opening) return say(L"창을 여는 중", L"Opening its window");
    if (window_open) return say(L"창에서 보는 중", L"Shown in its window");
    if (!connected || picture == Picture::none) return say(L"VM 화면을 기다리는 중", L"Waiting for the screen");
    auto caption = picture == Picture::screen ? say(L"진짜 바탕화면", L"Desktop") : say(L"AI 창 보기", L"AI windows");
    if (frame.width && frame.height)
        caption += L" · " + std::to_wstring(frame.width) + L"×" + std::to_wstring(frame.height);
    return caption;
}
// The color of the dot before that text.
enum class Tone { good, busy, idle, info, bad };
inline Tone state_tone(const std::string& state, bool window_open, bool opening, bool connected, Picture picture) {
    if (state == "Preparing" || state == "Starting") return Tone::busy;
    if (state == "Stopping") return Tone::idle;
    if (state != "Running") return Tone::bad;
    if (opening || window_open) return Tone::info;
    return connected && picture != Picture::none ? Tone::good : Tone::busy;
}

// Set-VmResolution allows 240 s for the change. Leave time for launcher startup and reporting too.
inline constexpr uint32_t kResizeWaitMs = (240 + 60) * 1000;
inline std::wstring resize_message(const std::wstring& size, bool started, bool finished, uint32_t code, ui::Language language) {
    const auto say = [language](const wchar_t* ko, const wchar_t* en) { return std::wstring(ui::pick(language, ko, en)); };
    if (!started) return say(L"화면 크기 변경을 시작하지 못했습니다.", L"Could not start the screen size change.");
    if (!finished) return say(L"화면 크기 변경 결과를 아직 확인하지 못했습니다. 작업이 계속될 수 있습니다.",
                              L"Screen size unconfirmed. The change may still be in progress.");
    if (code != 0) return say(L"화면 크기를 확인하지 못했습니다(종료 코드 ", L"Could not confirm the screen size (exit code ") +
                          std::to_wstring(code) + L").";
    return say(L"화면 크기를 ", L"Screen size set to ") + size + say(L"로 바꿨습니다.", L".");
}

// Keyboard moves between tiles: the tile `step` away in reading order (left/right) or one row away (up/down,
// `columns` tiles), clamped to the first and last tile. With none selected (current -1) it is the first tile.
inline int neighbor(int current, int count, int columns, int dx, int dy) {
    if (count <= 0) return -1;
    if (current < 0 || current >= count) return 0;
    columns = (std::max)(1, columns);
    int next = current + dx + dy * columns;
    if (dy != 0 && (next < 0 || next >= count)) return current;  // no row there: stay
    return (std::min)(count - 1, (std::max)(0, next));
}

// The kept thumbnail: the frame scaled to fit max_width x max_height, never enlarged, at least 1x1.
inline Size thumbnail_size(uint32_t width, uint32_t height, uint32_t max_width, uint32_t max_height) {
    if (!width || !height || !max_width || !max_height) return {0, 0};
    if (width <= max_width && height <= max_height) return {width, height};
    const double scale = (std::min)(static_cast<double>(max_width) / width, static_cast<double>(max_height) / height);
    const auto fit = [scale](uint32_t value, uint32_t limit) {
        return (std::min)(limit, (std::max)(1u, static_cast<uint32_t>(value * scale + 0.5)));
    };
    return {fit(width, max_width), fit(height, max_height)};
}

struct Rect {
    int left, top, right, bottom;
    bool contains(int x, int y) const { return x >= left && x < right && y >= top && y < bottom; }
};
// Cells for `count` tiles in an area of width x height starting at (left, top): the column count that
// makes the 4:3 picture largest, `gap` around every cell, `caption` pixels under each picture. Empty
// when nothing fits.
inline std::vector<Rect> layout(int left, int top, int width, int height, size_t count, int gap, int caption) {
    std::vector<Rect> cells;
    if (count == 0 || width <= 0 || height <= 0) return cells;
    int best_columns = 0, best_picture = 0;
    for (size_t columns = 1; columns <= count; ++columns) {
        const size_t rows = (count + columns - 1) / columns;
        const int cell_width = (width - gap * static_cast<int>(columns + 1)) / static_cast<int>(columns);
        const int cell_height = (height - gap * static_cast<int>(rows + 1)) / static_cast<int>(rows);
        const int picture_height = cell_height - caption;
        if (cell_width <= 0 || picture_height <= 0) continue;
        const int picture_width = (std::min)(cell_width, picture_height * 4 / 3);
        if (picture_width > best_picture) { best_picture = picture_width; best_columns = static_cast<int>(columns); }
    }
    if (best_columns == 0) return cells;
    const int picture_height = best_picture * 3 / 4;
    const int cell_width = best_picture, cell_height = picture_height + caption;
    for (size_t i = 0; i < count; ++i) {
        const int column = static_cast<int>(i) % best_columns, row = static_cast<int>(i) / best_columns;
        const int x = left + gap + column * (cell_width + gap), y = top + gap + row * (cell_height + gap);
        cells.push_back({x, y, x + cell_width, y + cell_height});
    }
    return cells;
}
inline int hit(const std::vector<Rect>& cells, int x, int y) {
    for (size_t i = 0; i < cells.size(); ++i)
        if (cells[i].contains(x, y)) return static_cast<int>(i);
    return -1;
}
// Moves the cells sideways so the grid sits in the middle of an area `width` wide starting at `left`.
inline void center(std::vector<Rect>& cells, int left, int width) {
    if (cells.empty()) return;
    int low = cells.front().left, high = cells.front().right;
    for (const auto& cell : cells) { low = (std::min)(low, cell.left); high = (std::max)(high, cell.right); }
    const int shift = left + (width - (high - low)) / 2 - low;
    for (auto& cell : cells) { cell.left += shift; cell.right += shift; }
}
// Tiles in the first row of a layout (they share its top).
inline int columns_of(const std::vector<Rect>& cells) {
    int columns = 0;
    for (const auto& cell : cells) {
        if (cell.top != cells.front().top) break;
        ++columns;
    }
    return (std::max)(1, columns);
}

// The record of a launcher start (새 VM) that is still running: <root>.launcher\hub-start.json with the launcher
// PowerShell's pid and creation time (FILETIME units), so an overview opened again does not start a second VM.
struct StartRecord { uint32_t pid = 0; uint64_t created = 0; };
inline std::string start_record_text(const StartRecord& record) {
    return Json{{"pid", record.pid}, {"created", record.created}}.dump() + "\n";
}
inline std::optional<StartRecord> parse_start_record(const std::string& text) {
    const auto json = Json::parse(text, nullptr, false);
    if (!json.is_object() || !json.contains("pid") || !json["pid"].is_number_unsigned() || !json.contains("created") ||
        !json["created"].is_number_unsigned())
        return std::nullopt;
    const auto pid = json["pid"].get<uint64_t>();
    if (pid == 0 || pid > 0xFFFFFFFFull) return std::nullopt;
    return StartRecord{static_cast<uint32_t>(pid), json["created"].get<uint64_t>()};
}
// What opening the recorded pid found: no such process, a different process with that pid (reused), the same one
// running or exited, or nothing known (it could not be opened, e.g. no rights).
enum class ProcessProbe { gone, other_process, running, exited, unknown };
// Whether the record still blocks 새 VM. A record older than 3 hours never does (the launcher gives up long before),
// so a record left by a crash or a process this overview cannot inspect does not block forever.
inline bool start_blocks(const StartRecord& record, ProcessProbe probe, uint64_t now) {
    constexpr uint64_t kMaxAge = 3ull * 3600 * 10000000;  // 100 ns units
    if (now > record.created && now - record.created > kMaxAge) return false;
    return probe == ProcessProbe::running || probe == ProcessProbe::unknown;
}

// What the launcher's prepare is doing (2026-11-13): <root>.launcher\prepare-state.json, rewritten by that PowerShell
// at each step and read by the overview every second. phase: checking | qualifying | cleaning | waiting | done;
// message in the person's language; notice: the overview shows a done message once; pid and created (FILETIME, UTC)
// name the PowerShell that wrote it.
struct PrepareState {
    std::string phase, message, at;
    bool notice = false;
    uint32_t pid = 0;
    uint64_t created = 0;
};
inline std::optional<PrepareState> parse_prepare_state(std::string text) {
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    const auto json = Json::parse(text, nullptr, false);
    if (!json.is_object() || text_field(json, "kind") != "wintainer.prepare-state") return std::nullopt;
    PrepareState state;
    state.phase = text_field(json, "phase");
    state.message = text_field(json, "message");
    state.at = text_field(json, "at");
    truncate_utf8(state.message, 2048);
    state.notice = json.contains("notice") && json["notice"].is_boolean() && json["notice"].get<bool>();
    if (json.contains("pid") && json["pid"].is_number_unsigned() && json["pid"].get<uint64_t>() <= 0xFFFFFFFFull)
        state.pid = static_cast<uint32_t>(json["pid"].get<uint64_t>());
    if (json.contains("created") && json["created"].is_number_unsigned()) state.created = json["created"].get<uint64_t>();
    return state;
}
// A step that is still going on in the state's own terms (whether its process still runs is the caller's question).
inline bool prepare_working(const PrepareState& state) { return state.phase == "qualifying" || state.phase == "cleaning"; }
// Whether a process's creation time is the one a state names: PowerShell writes it through a local DateTime, so up to
// a second apart counts as the same process (a reused pid starts later than that).
inline bool same_creation(uint64_t recorded, uint64_t actual) {
    const uint64_t apart = recorded > actual ? recorded - actual : actual - recorded;
    return recorded != 0 && apart <= 10000000ull;
}
// One prepare child as the overview ran it: whether it started and ended, its exit code, pid and creation time.
struct PrepareRun {
    bool started = false, finished = false;
    uint32_t code = 0, pid = 0;
    uint64_t created = 0;
};
// The run's own done state with a notice: it did something the person should hear of (a check, a delete, a stop).
// A state left by an earlier run, or by another overview's, is not this run's.
inline bool prepare_noticed_itself(const std::optional<PrepareState>& state, const PrepareRun& run) {
    return state && run.pid && state->pid == run.pid && same_creation(state->created, run.created) && state->phase == "done" && state->notice;
}
inline bool prepare_failed(const PrepareRun& run) { return !run.started || !run.finished || run.code != 0; }
// Its log is kept when it did something or went wrong; a run that found nothing to do, or left the work to another
// prepare holding the lock, leaves no log behind.
inline bool keep_prepare_log(const std::optional<PrepareState>& state, const PrepareRun& run) {
    return prepare_noticed_itself(state, run) || prepare_failed(run);
}
// A failure the overview has to say itself: one the run's own done message does not already say (a launcher that
// could not start, or stopped before writing it).
inline bool report_prepare_failure(const std::optional<PrepareState>& state, const PrepareRun& run) {
    return prepare_failed(run) && !prepare_noticed_itself(state, run);
}
// Which done message the overview shows: none on the first read of the file (what was there when the overview opened,
// a missing file included), then each new state with a notice once, and the same text again only after
// kRepeatAfterMs (a failure repeated every 30 minutes stays quiet; the next Windows update, saying the same, is not).
// `file_read`: the file was read whole - missing (empty) or parsed; a half-written one decides nothing. `now_ms`: a
// monotonic clock (GetTickCount64).
struct PrepareNotices {
    static constexpr uint64_t kRepeatAfterMs = 6ull * 3600 * 1000;
    bool seen = false;
    std::string at, message;
    uint64_t shown_at_ms = 0;
    std::optional<std::string> next(bool file_read, const std::optional<PrepareState>& state, uint64_t now_ms) {
        if (!file_read) return std::nullopt;
        if (!seen) {
            seen = true;
            at = state ? state->at : std::string();
            return std::nullopt;
        }
        if (!state || state->phase != "done" || !state->notice || state->message.empty() || state->at == at) return std::nullopt;
        at = state->at;
        if (state->message == message && now_ms - shown_at_ms < kRepeatAfterMs) return std::nullopt;
        message = state->message;
        shown_at_ms = now_ms;
        return message;
    }
};

// The 새 VM program (D-20261105-06): the text without the spaces around it, and why it cannot be used (nullptr when
// it can). The launcher gets it as one argument (-Program), so: something to run, one line, at most 1024
// characters, and no double quote (a path with spaces needs none; a command line with quoted arguments goes
// through wintainer exec).
// The spaces it takes off include the no-break and the full-width (IME) space, as the launcher's .Trim() does.
inline std::wstring trim_program(const std::wstring& text) {
    constexpr const wchar_t* kSpaces = L" \t 　";
    const auto first = text.find_first_not_of(kSpaces);
    if (first == std::wstring::npos) return {};
    const auto last = text.find_last_not_of(kSpaces);
    return text.substr(first, last - first + 1);
}
inline const wchar_t* program_problem(const std::wstring& program, ui::Language language = ui::Language::ko) {
    if (program.empty()) return ui::pick(language, L"띄울 프로그램을 적거나 '찾아보기'로 고르세요.", L"Type a program or pick one with Browse.");
    if (program.size() > 1024) return ui::pick(language, L"프로그램은 1024자까지 적습니다.", L"A program is at most 1024 characters.");
    for (const wchar_t c : program) {
        if (c < 0x20) return ui::pick(language, L"프로그램은 한 줄로 적습니다.", L"Write the program on one line.");
        if (c == L'"')
            return ui::pick(language, L"따옴표 없이 적습니다(경로에 빈칸이 있어도 됩니다). 따옴표가 필요한 명령은 wintainer exec 로 띄우세요.",
                            L"Write it without quotes (spaces in the path are fine). A command that needs quotes goes through wintainer exec.");
    }
    return nullptr;
}
}  // namespace dbi::hub
