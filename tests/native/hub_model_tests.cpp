// Wintainer overview rules (host/Wintainer/hub_model.hpp): which workspaces it lists and streams, tile
// layout and hit testing, and what each tile says. Pure data; no window, socket or VM.
#include "host/Wintainer/hub_model.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace dbi::hub;
int checks = 0;
void expect(bool condition, const char* what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}
Json record(const std::string& id, const std::string& state, const Json& container, const std::string& created,
            const std::string& label = "") {
    return {{"id", id}, {"state", state}, {"container_id", container}, {"created_at", created}, {"label", label}};
}
const std::string kA = "11111111-2222-3333-4444-555555555555";
const std::string kB = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
const std::string kC = "0e88d243-7642-4970-a677-3cad8f7e6bc1";
const std::string kContainer = "2d06a78b-2879-4be3-96c7-7f1928281469";
}

int main() {
    try {
        // Ids: dbictl's canonical lowercase form only.
        expect(canonical_id(kA) && canonical_id(kContainer), "canonical ids accepted");
        expect(!canonical_id("2D06A78B-2879-4BE3-96C7-7F1928281469"), "uppercase refused");
        expect(!canonical_id("{" + kA + "}") && !canonical_id(kA.substr(1)), "braces and short ids refused");
        expect(!canonical_id("11111111x2222-3333-4444-555555555555"), "misplaced separator refused");

        // The list: only workspaces in progress, oldest first; malformed records skipped.
        const Json list{{"ok", true}, {"result", {{"workspaces", Json::array({
            record(kB, "Running", kContainer, "2026-10-29T12:00:00Z", "작업 B"),
            Json{{"id", kA}, {"state", "Preparing"}, {"container_id", nullptr}, {"created_at", "2026-10-29T11:00:00Z"}},
            record(kC, "Stopped", kContainer, "2026-10-29T10:00:00Z"),
            record("not-an-id", "Running", kContainer, "2026-10-29T09:00:00Z"),
            record("cccccccc-bbbb-cccc-dddd-eeeeeeeeeeee", "Failed", nullptr, "2026-10-29T08:00:00Z"),
            record("dddddddd-bbbb-cccc-dddd-eeeeeeeeeeee", "NeedsReconcile", nullptr, "2026-10-29T07:00:00Z"),
            Json("garbage"),
            record("eeeeeeee-bbbb-cccc-dddd-eeeeeeeeeeee", "Running", "{" + kContainer + "}", "2026-10-29T13:00:00Z")})}}}};
        const auto rows = rows_from_list(list);
        expect(rows.size() == 3, "three workspaces in progress");
        expect(rows[0].id == kA && rows[1].id == kB, "oldest first");
        expect(rows[0].label == kA.substr(0, 8), "a record without a label shows the short id");
        expect(rows[1].label == "작업 B" && rows[1].container == kContainer, "label and container kept");
        expect(rows[0].container.empty(), "a null container stays empty");
        expect(rows[2].container.empty(), "a non-canonical container id is dropped");
        expect(rows_from_list(Json{{"ok", false}, {"error", {{"code", "broker_unavailable"}}}}).empty(), "refusal lists nothing");
        expect(rows_from_list(Json()).empty() && rows_from_list(Json{{"ok", true}}).empty(), "malformed responses list nothing");
        expect(rows_from_list(Json{{"ok", true}, {"result", {{"workspaces", "x"}}}}).empty(), "non-array workspaces list nothing");
        Json long_label = list;
        long_label["result"]["workspaces"] = Json::array({record(kA, "Running", kContainer, "t", std::string(200, 'x'))});
        const auto capped = rows_from_list(long_label);
        expect(capped.size() == 1 && capped[0].label.size() == 64, "labels are capped");
        // Korean is 3 bytes a character: 64 bytes would split one; the cut stays on a character boundary
        // and the result serializes (the report's strict UTF-8 dump would throw otherwise).
        std::string korean;
        for (int i = 0; i < 30; ++i) korean += "가";
        long_label["result"]["workspaces"] = Json::array({record(kA, "Running", kContainer, "t", korean)});
        const auto cut = rows_from_list(long_label);
        expect(cut.size() == 1 && cut[0].label.size() == 63 && cut[0].label.size() % 3 == 0, "a Korean label is cut between characters");
        bool dumped = true;
        try { (void)Json(cut[0].label).dump(); } catch (...) { dumped = false; }
        expect(dumped, "a cut label is still valid UTF-8");
        std::string text = "ab가";
        truncate_utf8(text, 4);
        expect(text == "ab", "truncation never keeps half a character");
        // Responses whose fields have the wrong type read as failures instead of throwing.
        expect(!ok_flag(Json{{"ok", "true"}}) && !ok_flag(Json{{"ok", 1}}) && ok_flag(Json{{"ok", true}}), "ok must be the boolean true");
        expect(rows_from_list(Json{{"ok", "yes"}, {"result", list["result"]}}).empty(), "a non-boolean ok lists nothing");
        expect(error_code(Json{{"error", {{"code", 5}}}}).empty() && error_code(Json{{"error", "x"}}).empty(), "odd error shapes read as no code");
        expect(list_state(list) == ListState::ok, "a list is ok");
        expect(list_state(Json{{"error", {{"code", "broker_unavailable"}}}}) == ListState::no_broker, "no broker: nothing runs");
        expect(list_state(Json{{"error", {{"code", "broker_busy"}}}}) == ListState::failed, "a busy broker keeps the tiles");
        expect(list_state(Json()) == ListState::failed, "no output keeps the tiles");

        // Streaming: Running, with a container, and no window of its own showing it.
        const VmRow running{kB, "Running", kContainer, "B", ""};
        expect(should_stream(running, false, false), "a running workspace is streamed");
        expect(!should_stream(running, true, false), "not while its DbiView window is open");
        expect(!should_stream(running, false, true), "not while its window is being opened");
        expect(!should_stream({kB, "Starting", kContainer, "B", ""}, false, false), "not before Running");
        expect(!should_stream({kB, "Running", "", "B", ""}, false, false), "not without a container");

        // Tile text.
        expect(state_text("Preparing", false, false, false, Picture::none) == L"이미지 준비 중", "preparing");
        expect(state_text("Starting", false, false, false, Picture::none) == L"시작 중", "starting");
        expect(state_text("Stopping", false, false, false, Picture::none) == L"끄는 중", "stopping");
        expect(state_text("Running", false, true, true, Picture::screen) == L"창을 여는 중", "opening wins");
        expect(state_text("Running", true, false, false, Picture::none) == L"창에서 보는 중", "window open");
        expect(state_text("Running", false, false, false, Picture::none) == L"VM 화면을 기다리는 중", "waiting for the stream");
        expect(state_text("Running", false, false, true, Picture::none) == L"VM 화면을 기다리는 중",
               "a connection without a first frame is still waiting");
        expect(state_text("Running", false, false, true, Picture::screen) == L"진짜 바탕화면", "logged-on desktop");
        expect(state_text("Running", false, false, true, Picture::windows) == L"AI 창 보기", "composed windows");
        expect(state_text("Odd", false, false, false, Picture::none) == L"상태: Odd", "unknown state shown as is");
        expect(state_text("\xEA\xB0\x80", false, false, false, Picture::none) == L"상태: ???", "non-ASCII state bytes are not widened");

        // Bind retries back off; thumbnails keep the frame's shape and never grow.
        expect(retry_ms(0) == 0 && retry_ms(1) == 1000 && retry_ms(2) == 2000 && retry_ms(4) == 8000, "retry wait doubles");
        expect(retry_ms(5) == 10000 && retry_ms(40) == 10000, "retry wait is capped at 10 s");
        const auto thumb = thumbnail_size(1920, 1080, 640, 480);
        expect(thumb.width == 640 && thumb.height == 360, "a wide frame fits the width");
        const auto small = thumbnail_size(320, 240, 640, 480);
        expect(small.width == 320 && small.height == 240, "a small frame is kept as is");
        const auto tall = thumbnail_size(480, 4000, 640, 480);
        expect(tall.height == 480 && tall.width == 58, "a tall frame fits the height (rounded)");
        expect(thumbnail_size(0, 10, 640, 480).width == 0, "an empty frame has no thumbnail");

        // Layout: one tile fills the area at 4:3; more tiles pick the column count with the largest picture.
        expect(layout(0, 0, 800, 600, 0, 10, 40).empty(), "no tiles for no workspaces");
        expect(layout(0, 0, 0, 600, 3, 10, 40).empty() && layout(0, 0, 20, 20, 1, 10, 40).empty(), "nothing fits");
        const auto one = layout(0, 50, 1000, 650, 1, 10, 40);
        expect(one.size() == 1 && one[0].left == 10 && one[0].top == 60, "single tile placed after the gap");
        const int picture = one[0].right - one[0].left, height = one[0].bottom - one[0].top - 40;
        expect(picture == 1000 - 20 || height + 1 >= 650 - 20 - 40, "single tile as large as the area allows (4:3 rounding)");
        expect(picture * 3 / 4 == height, "picture is 4:3");
        const auto four = layout(0, 0, 1000, 800, 4, 10, 40);
        expect(four.size() == 4 && four[0].top == four[1].top && four[2].top > four[0].top, "four tiles in two rows");
        const auto wide = layout(0, 0, 2000, 400, 4, 10, 40);
        expect(wide.size() == 4 && wide[0].top == wide[3].top, "a wide area puts four in one row");
        for (const auto& cell : four)
            expect(cell.left >= 0 && cell.top >= 0 && cell.right <= 1000 && cell.bottom <= 800, "tiles stay inside the area");
        expect(four[0].right <= four[1].left && four[0].bottom <= four[2].top, "tiles do not overlap");
        expect(hit(four, four[3].left + 1, four[3].top + 1) == 3, "hit finds the tile");
        expect(hit(four, four[0].right, four[0].top) != 0, "right edge is outside");
        expect(hit(four, 0, 0) == -1, "the gap hits nothing");

        // The 새 VM program text (D-20261105-06).
        expect(trim_program(L"  cmd.exe \t") == L"cmd.exe" && trim_program(L" \t ").empty() && trim_program(L"").empty(), "program trimmed");
        expect(trim_program(L"C:\\Program Files\\앱\\app.exe") == L"C:\\Program Files\\앱\\app.exe", "inner spaces kept");
        expect(trim_program(L"\u3000\u00A0").empty() && trim_program(L"\u3000cmd.exe\u00A0") == L"cmd.exe", "full-width and no-break spaces trimmed too");
        expect(program_problem(L"") != nullptr, "an empty program is refused");
        expect(program_problem(L"cmd.exe") == nullptr && program_problem(L"C:\\Program Files\\앱\\app.exe") == nullptr, "a command or a path with spaces is fine");
        expect(program_problem(L"cmd.exe /c dir C:\\") == nullptr, "arguments without quotes are fine");
        expect(program_problem(L"\"C:\\a b\\x.exe\"") != nullptr, "a double quote is refused");
        expect(program_problem(L"cmd.exe\r\ncalc.exe") != nullptr && program_problem(L"a\tb") != nullptr, "control characters are refused");
        expect(program_problem(std::wstring(1024, L'a')) == nullptr && program_problem(std::wstring(1025, L'a')) != nullptr, "1024 characters at most");

        // English texts (host/ui_settings.hpp): the same rules, other words.
        using dbi::ui::Language;
        expect(start_caption(0, Language::ko) == L"새 VM 준비 중 · 0:00", "a start begins at zero");
        expect(start_caption(59, Language::en) == L"Preparing a new VM · 0:59", "no long check notice in the first minute");
        expect(start_caption(60, Language::ko).find(L"1:00 · Windows 호환성") != std::wstring::npos, "one minute notice");
        expect(start_caption(905, Language::en).find(L"15:05 · Windows compatibility") != std::wstring::npos,
               "elapsed time continues past the estimate");
        expect(state_text("Preparing", false, false, false, Picture::none, Language::en) == L"Preparing the image", "english preparing");
        expect(state_text("Running", false, false, true, Picture::screen, Language::en) == L"Desktop", "english desktop");
        expect(state_text("Running", false, false, true, Picture::screen, Language::en, {1920, 1080}) == L"Desktop · 1920×1080",
               "show the frame size even when the thumbnail is smaller");
        expect(state_text("Running", false, false, true, Picture::windows, Language::ko, {640, 480}) == L"AI 창 보기 · 640×480",
               "a composite labels its own canvas size");
        expect(state_text("Running", false, false, false, Picture::screen, Language::en, {640, 480}) == L"Waiting for the screen",
               "no stale dimensions after disconnect");
        expect(state_text("Running", true, false, true, Picture::screen, Language::en, {640, 480}) == L"Shown in its window",
               "an open viewer takes precedence over the old preview");
        expect(state_text("Running", false, false, true, Picture::none, Language::en, {640, 480}) == L"Waiting for the screen",
               "no dimensions until a frame arrives");
        expect(resize_message(L"1280x720", true, true, 0, Language::en) == L"Screen size set to 1280x720.", "confirmed size");
        expect(resize_message(L"1280x720", true, false, 0, Language::en).find(L"still be in progress") != std::wstring::npos,
               "an expired wait is not a confirmed resize failure");
        expect(resize_message(L"1280x720", false, false, 0, Language::ko).find(L"시작하지 못했습니다") != std::wstring::npos,
               "launch failure is not a timeout");
        expect(resize_message(L"1280x720", true, true, 1, Language::en).find(L"exit code 1") != std::wstring::npos,
               "an unconfirmed size retains the launcher exit code");
        expect(state_text("Odd", false, false, false, Picture::none, Language::en) == L"State: Odd", "english unknown state");
        expect(std::wstring(program_problem(L"", Language::en)) == L"Type a program or pick one with Browse.", "english program problem");
        expect(std::wstring(program_problem(L"", Language::ko)) == L"띄울 프로그램을 적거나 '찾아보기'로 고르세요.", "korean stays the default");

        // The dot before the state text.
        expect(state_tone("Preparing", false, false, false, Picture::none) == Tone::busy &&
               state_tone("Starting", false, false, false, Picture::none) == Tone::busy, "preparing is busy");
        expect(state_tone("Running", false, false, true, Picture::screen) == Tone::good, "a live picture is good");
        expect(state_tone("Running", false, false, true, Picture::none) == Tone::busy, "still waiting for the first frame");
        expect(state_tone("Running", false, false, false, Picture::screen) == Tone::busy, "a disconnected picture is not live");
        expect(state_tone("Running", true, false, true, Picture::screen) == Tone::info &&
               state_tone("Running", false, true, false, Picture::none) == Tone::info, "window is info");
        expect(state_tone("Stopping", false, false, false, Picture::none) == Tone::idle &&
               state_tone("Odd", false, false, false, Picture::none) == Tone::bad, "stopping idle, odd bad");

        // Keyboard moves between cards: reading order, rows of `columns`, clamped, no wrap into a missing row.
        expect(neighbor(-1, 5, 3, 1, 0) == 0 && neighbor(-1, 0, 3, 1, 0) == -1, "nothing selected: the first card");
        expect(neighbor(0, 5, 3, 1, 0) == 1 && neighbor(4, 5, 3, 1, 0) == 4 && neighbor(0, 5, 3, -1, 0) == 0, "left/right clamped");
        expect(neighbor(1, 5, 3, 0, 1) == 4 && neighbor(2, 5, 3, 0, 1) == 2 && neighbor(4, 5, 3, 0, -1) == 1, "up/down by a row, staying when no card is there");
        expect(columns_of(layout(0, 0, 900, 700, 4, 10, 20)) == 2, "four cards in a 900x700 area: two columns");
        expect(columns_of({{0, 0, 10, 10}, {12, 0, 22, 10}, {0, 12, 10, 22}}) == 2 && columns_of({}) == 1, "columns of a grid");
        std::vector<Rect> grid{{10, 0, 110, 50}, {120, 0, 220, 50}, {10, 60, 110, 110}};
        center(grid, 0, 430);
        expect(grid[0].left == 110 && grid[1].right == 320 && grid[2].left == 110 && grid[0].right - grid[0].left == 100, "grid centred, sizes kept");

        // Language choice: WINTAINER_LANG, then settings.json, then Windows.
        using dbi::ui::parse_language;
        using dbi::ui::resolve_language;
        expect(parse_language(std::string_view("EN")) == Language::en && parse_language(std::string_view("ko")) == Language::ko, "codes any case");
        expect(!parse_language(std::string_view("auto")) && !parse_language(std::string_view("")) && !parse_language(std::wstring_view(L"한국어")), "others are no choice");
        expect(resolve_language(Language::en, "ko", true) == Language::en, "environment first");
        expect(resolve_language(std::nullopt, "en", true) == Language::en && resolve_language(std::nullopt, "ko", false) == Language::ko, "then the setting");
        expect(resolve_language(std::nullopt, "auto", true) == Language::ko && resolve_language(std::nullopt, "auto", false) == Language::en, "then Windows");
        using dbi::ui::with_language;
        using dbi::ui::language_setting;
        expect(language_setting(R"({"language":"EN"})") == "en" && language_setting(R"({"language":"fr"})") == "auto", "setting read");
        expect(language_setting("") == "auto" && language_setting("not json") == "auto" && language_setting("[1]") == "auto", "bad files are auto");
        const auto kept = Json::parse(with_language(R"({"trial":true,"language":"ko"})", "en"));
        expect(kept["language"] == "en" && kept["trial"] == true, "other fields kept");
        expect(Json::parse(with_language("", "auto"))["language"] == "auto", "a new file");
        expect(Json::parse(with_language("{}", "xx"))["language"] == "auto", "an odd choice is auto");
        expect(with_language("[1,2]", "en").empty() && with_language("garbage", "en").empty(), "a file that is not an object is left alone");
        // Theme: WINTAINER_THEME, then settings.json, then the Windows app mode; both settings live in one file.
        using dbi::ui::parse_dark;
        using dbi::ui::resolve_dark;
        expect(parse_dark("Dark") == true && parse_dark("LIGHT") == false && !parse_dark("auto") && !parse_dark(""), "theme words");
        expect(resolve_dark(false, "dark", true) == false && resolve_dark(std::nullopt, "dark", false) == true, "environment, then setting");
        expect(resolve_dark(std::nullopt, "auto", true) == true && resolve_dark(std::nullopt, "auto", false) == false, "then Windows");
        const auto both = Json::parse(dbi::ui::with_theme(with_language("", "en"), "Dark"));
        expect(both["language"] == "en" && both["theme"] == "dark", "language and theme side by side");
        expect(dbi::ui::theme_setting(both.dump()) == "dark" && language_setting(both.dump()) == "en", "both read back");
        expect(dbi::ui::theme_setting(R"({"theme":"blue"})") == "auto", "an odd theme is auto");
        expect(parse_language(std::string_view(" EN ")) == Language::en && parse_dark("\tDark ") == true && language_setting(R"({"language":" Ko "})") == "ko",
               "spaces around a value are ignored, as in the launcher");

        // The start record: blocks while that launcher runs or cannot be checked, never when it is gone or old.
        const StartRecord start{4242, 1000};
        expect(parse_start_record(start_record_text(start)).has_value() && parse_start_record(start_record_text(start))->pid == 4242 &&
               parse_start_record(start_record_text(start))->created == 1000, "record round trip");
        expect(!parse_start_record("") && !parse_start_record(R"({"pid":0,"created":1})") && !parse_start_record(R"({"pid":-1,"created":1})") &&
               !parse_start_record(R"({"pid":5000000000,"created":1})") && !parse_start_record(R"({"pid":5})"), "bad records refused");
        const uint64_t hour = 3600ull * 10000000;
        expect(start_blocks(start, ProcessProbe::running, 1000 + hour) && start_blocks(start, ProcessProbe::unknown, 1000 + hour), "running or unknown blocks");
        expect(!start_blocks(start, ProcessProbe::gone, 1000) && !start_blocks(start, ProcessProbe::exited, 1000) &&
               !start_blocks(start, ProcessProbe::other_process, 1000), "gone, exited or a reused pid does not");
        expect(!start_blocks(start, ProcessProbe::running, 1000 + 4 * hour) && !start_blocks(start, ProcessProbe::unknown, 1000 + 4 * hour),
               "a record older than 3 hours does not");

        // The prepare state (2026-11-13): the launcher's PowerShell writes it (ConvertTo-Json, a BOM possible).
        const auto prepared = parse_prepare_state(
            "\xEF\xBB\xBF{\"kind\":\"wintainer.prepare-state\",\"phase\":\"qualifying\",\"message\":\"Windows 업데이트 반영 중\",\"notice\":false,"
            "\"at\":\"2026-11-13T01:00:00+09:00\",\"pid\":4242,\"created\":134077000000000000}");
        expect(prepared && prepared->phase == "qualifying" && prepared->message == "Windows 업데이트 반영 중" && !prepared->notice &&
                   prepared->pid == 4242 && prepared->created == 134077000000000000ull && prepare_working(*prepared),
               "prepare state read, BOM and Korean included");
        const auto done = parse_prepare_state(R"({"kind":"wintainer.prepare-state","phase":"done","message":"ok","notice":true,"at":"x","pid":1,"created":1})");
        expect(done && done->notice && !prepare_working(*done), "a done state is not working and carries its notice");
        expect(!parse_prepare_state("") && !parse_prepare_state("{\"kind\":\"other\",\"phase\":\"qualifying\"}") && !parse_prepare_state("[1]"),
               "other files are not prepare states");
        const auto odd = parse_prepare_state(R"({"kind":"wintainer.prepare-state","phase":"cleaning","notice":"yes","pid":-3,"created":"1"})");
        expect(odd && odd->phase == "cleaning" && !odd->notice && odd->pid == 0 && odd->created == 0, "odd fields read as nothing");
        const auto big = parse_prepare_state(R"({"kind":"wintainer.prepare-state","phase":"checking","pid":5000000000})");
        expect(big && big->pid == 0 && !prepare_working(*big), "a pid beyond 32 bits is dropped; checking is not a working step");
        const auto torn = parse_prepare_state(R"({"kind":"wintainer.prepare-state","phase":"qualif)");
        expect(!torn, "a half-written file is ignored");
        expect(same_creation(1000, 1000) && same_creation(20000000, 29999999) && same_creation(29999999, 20000000), "within a second is the same process");
        expect(!same_creation(1000, 20000000) && !same_creation(0, 0), "further apart, or no time at all, is not");
        expect(same_creation(30000000, 40000000) && !same_creation(30000000, 40000001), "exactly a second apart still counts, one tick more does not");
        // What Windows PowerShell 5.1's ConvertTo-Json writes (Set-PrepareState, captured 2026-11-13): CRLF, two spaces
        // after each colon, escaped quotes and backslashes, a 64-bit created.
        const auto ps51 = parse_prepare_state(
            "{\r\n    \"kind\":  \"wintainer.prepare-state\",\r\n    \"phase\":  \"done\",\r\n"
            "    \"message\":  \"Windows 업데이트를 반영했습니다. \\\"따옴표\\\" C:\\\\x\",\r\n    \"notice\":  true,\r\n"
            "    \"at\":  \"2026-11-13T01:39:01.0011805+09:00\",\r\n    \"pid\":  19776,\r\n    \"created\":  134389751402362742,\r\n"
            "    \"failures\":  2,\r\n    \"failed_at\":  \"2026-11-13T01:00:00.0000000+09:00\"\r\n}");
        expect(ps51 && ps51->phase == "done" && ps51->notice && ps51->pid == 19776 && ps51->created == 134389751402362742ull &&
                   ps51->message == "Windows 업데이트를 반영했습니다. \"따옴표\" C:\\x" && ps51->at == "2026-11-13T01:39:01.0011805+09:00",
               "a state file as PowerShell 5.1 writes it");

        // A finished prepare run: its log is kept when it did something or went wrong; a failure is reported by the
        // overview only when the run's own state does not say it.
        PrepareRun run;
        run.started = run.finished = true;
        run.pid = 19776;
        run.created = 134389751402362742ull;
        expect(keep_prepare_log(ps51, run) && !report_prepare_failure(ps51, run), "its own done notice: log kept, nothing more to report");
        PrepareRun other = run;
        other.pid = 19777;
        expect(!keep_prepare_log(ps51, other) && !report_prepare_failure(ps51, other), "a state from another run is not this run's (nothing done: no log)");
        other.created = run.created + 20000000;
        other.pid = run.pid;
        expect(!keep_prepare_log(ps51, other), "the same pid created later is another process");
        auto quiet = ps51;
        quiet->notice = false;
        expect(!keep_prepare_log(quiet, run) && !report_prepare_failure(quiet, run), "nothing done: no log, nothing to report");
        PrepareRun failed = run;
        failed.code = 1;
        expect(keep_prepare_log(quiet, failed) && report_prepare_failure(quiet, failed), "a non-zero exit without its own notice: kept and reported");
        expect(keep_prepare_log(ps51, failed) && !report_prepare_failure(ps51, failed), "a failed check that says so itself: kept, not reported twice");
        PrepareRun unstarted;
        expect(keep_prepare_log(std::nullopt, unstarted) && report_prepare_failure(std::nullopt, unstarted), "a launcher that did not start: reported");
        PrepareRun lost = run;
        lost.finished = false;
        expect(report_prepare_failure(std::nullopt, lost), "an end not seen: reported");

        // Which done message is shown (times in ms of a monotonic clock).
        const uint64_t minute = 60000;
        PrepareNotices notices;
        expect(!notices.next(false, ps51, 0), "an unreadable or half-written file decides nothing");
        expect(!notices.next(true, ps51, minute), "the state found on opening is not shown");
        expect(!notices.next(true, ps51, 2 * minute), "nor later while it is the same");
        auto fresh = ps51;
        fresh->at = "2026-11-13T02:09:01+09:00";
        fresh->message = "옛 레이어 1개를 지웠습니다.";
        const auto shown = notices.next(true, fresh, 30 * minute);
        expect(shown && *shown == "옛 레이어 1개를 지웠습니다.", "a new done notice is shown");
        expect(!notices.next(true, fresh, 31 * minute), "once");
        auto again = fresh;
        again->at = "2026-11-13T02:39:01+09:00";
        expect(!notices.next(true, again, 60 * minute), "the same text from a run half an hour later is not shown again");
        auto weeks = fresh;
        weeks->at = "2026-11-27T02:39:01+09:00";
        expect(notices.next(true, weeks, 30 * minute + 7 * 60 * minute).has_value(), "the same text 7 hours later is (the next update)");
        auto working = fresh;
        working->at = "2026-11-28T03:09:01+09:00";
        working->phase = "qualifying";
        expect(!notices.next(true, working, 900 * minute), "a working state is never a notice");
        auto silent = fresh;
        silent->at = "2026-11-28T03:39:01+09:00";
        silent->message = "x";
        silent->notice = false;
        expect(!notices.next(true, silent, 901 * minute), "a done state without notice is not shown");
        PrepareNotices from_nothing;
        expect(!from_nothing.next(true, std::nullopt, 0), "no file on opening counts as seen");
        expect(from_nothing.next(true, fresh, minute).has_value(), "so the first notice written afterwards is shown");
        PrepareNotices torn_first;
        expect(!torn_first.next(false, std::nullopt, 0), "a half-written file on opening is not yet seen");
        expect(!torn_first.next(true, ps51, minute), "so the state then read whole still counts as found on opening");

        std::cout << checks << " overview checks passed (synthetic data only)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << checks << " checks: " << error.what() << "\n";
        return 1;
    }
}
