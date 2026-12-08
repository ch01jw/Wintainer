// Real Windows pipes/files/threads; the ONLY substituted boundary is VM creation.
// Never loads a VM, services Windows, sends host input, or adopts an HCS system.
#include "host/GuestControl/commands.hpp"
#include "runtime/workspace_broker.hpp"
#include "runtime/workspace_view.hpp"
#include "runtime/workspace_viewer.hpp"
#include <atomic>
#include <iostream>
#include <map>

namespace {
using dbi::Json;
using namespace dbi::workspace;
int passed = 0;
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
    ++passed;
    std::cout << "ok " << message << "\n" << std::flush;
}
template<class F> void rejects(F action, const char* message) {
    bool rejected = false;
    try { action(); } catch (const dbi::Error&) { rejected = true; }
    check(rejected, message);
}
Json wait_for(Manager& manager, const std::string& owner, const std::string& id, const std::string& state) {
    for (int i = 0; i < 500; ++i) {
        auto record = manager.dispatch({{"method", "status"}, {"id", id}}, owner);
        if (record.at("state") == state) return record;
        Sleep(10);
    }
    throw std::runtime_error("workspace did not reach " + state);
}
Runner fake_runner(std::atomic<int>& active, bool cleanup = true) {
    return [&active, cleanup](const Json&, std::stop_token stop, const Events& events) {
        const auto container = new_id();
        events({{"phase", "created"}, {"container_id", container}});
        ++active;
        events({{"phase", "running"}, {"container_id", container}});
        while (!stop.stop_requested()) Sleep(5);
        --active;
        events({{"phase", "releasing"}, {"container_id", container}});
        return Json{{"container_created", true}, {"cleaned_up", cleanup}};
    };
}
// The PC's memory as the code under test sees it (set_host_memory_mb_for_tests). The tests that are not about memory
// run with a large fixed value, so they do not depend on the machine; a memory test sets its own for a scope.
constexpr uint64_t kTestHostMemoryMb = 1024ull * 1024ull;
struct HostMemory {
    explicit HostMemory(std::optional<uint64_t> mb) { set_host_memory_mb_for_tests(mb); }
    ~HostMemory() { set_host_memory_mb_for_tests(kTestHostMemoryMb); }
    HostMemory(const HostMemory&) = delete;
    HostMemory& operator=(const HostMemory&) = delete;
};
// Real pipe protocol, deliberately losing the receipt after a successful claim.
// This models a client timing out/disconnecting after the broker changed state.
Json call_without_receipt(const dbi::fs::path& root, const Json& request, bool receipt_timeout, bool late_ack = false) {
    const auto name = pipe_name(root, current_identity());
    dbi::Handle pipe;
    const auto deadline = GetTickCount64() + 3000;
    while (!pipe && GetTickCount64() < deadline) {
        pipe = dbi::Handle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (!pipe) { WaitNamedPipeW(name.c_str(), 50); Sleep(1); }
    }
    if (!pipe) throw std::runtime_error("fixture pipe connection failed");
    const auto transfer = [&](void* buffer, DWORD length, bool writing) {
        auto* cursor = static_cast<char*>(buffer);
        while (length) {
            dbi::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            OVERLAPPED operation{};
            operation.hEvent = event.get();
            DWORD done{};
            const auto immediate = writing ? WriteFile(pipe.get(), cursor, length, &done, &operation)
                                           : ReadFile(pipe.get(), cursor, length, &done, &operation);
            if (!immediate) {
                if (GetLastError() != ERROR_IO_PENDING) throw std::runtime_error("fixture pipe disconnected");
                if (WaitForSingleObject(event.get(), 3000) != WAIT_OBJECT_0) {
                    CancelIoEx(pipe.get(), &operation);
                    GetOverlappedResult(pipe.get(), &operation, &done, TRUE);
                    throw std::runtime_error("fixture pipe deadline");
                }
                if (!GetOverlappedResult(pipe.get(), &operation, &done, FALSE))
                    throw std::runtime_error("fixture pipe completion failed");
            }
            if (!done) throw std::runtime_error("fixture pipe made no progress");
            cursor += done; length -= done;
        }
    };
    auto body = request.dump();
    DWORD length = static_cast<DWORD>(body.size());
    transfer(&length, sizeof(length), true);
    transfer(body.data(), length, true);
    transfer(&length, sizeof(length), false);
    if (!length || length > 1024 * 1024) throw std::runtime_error("fixture response size");
    body.assign(length, '\0');
    transfer(body.data(), length, false);
    if (receipt_timeout) Sleep(1200); // server's receipt budget is1000ms
    auto result = Json::parse(body);
    if (late_ack) {
        bool written{};
        try {
            unsigned char receipt = 6;
            transfer(&receipt, 1, true);
            written = true;
        } catch (const std::runtime_error&) {}
        result["fixture_ack_written"] = written;
    }
    return result; // closing the pipe without an accepted receipt
}
}
int main() {
    try {
        set_host_memory_mb_for_tests(kTestHostMemoryMb);
        const auto parent = dbi::executable_directory() / L"workspace-tests";
        dbi::fs::create_directories(parent);
        const auto root = parent / dbi::wide(new_id());
        const auto owner = current_identity();
        check(valid_id(new_id()), "fresh IDs are canonical");
        check(!valid_id("../other") && !valid_id("{00000000-0000-0000-0000-000000000000}"), "path/braced IDs refused");
        check(authorized(owner, owner), "same authenticated owner accepted");
        check(!authorized(owner, {"S-1-0-0", owner.integrity}), "different authenticated user denied");
        check(!authorized(owner, {owner.sid, owner.integrity - 1}), "same user lower integrity denied");
        check(pipe_name(root, owner) != pipe_name(parent / L"other", owner), "different roots use different pipe endpoints");
        rejects([&] { validate_action({{"cmd", "click"}, {"x", -1}, {"y", 1}}); }, "invalid guest coordinates refused");
        rejects([&] { validate_action({{"cmd", "type"}, {"text", "hi"}, {"vmid", new_id()}}); }, "action cannot redirect to another VM");
        rejects([&] { validate_action({{"cmd", "key"}, {"vk", 13}, {"down", "false"}}); }, "key state must be boolean");
        rejects([&] { validate_action({{"cmd", "capture"}, {"path", "C:\\Windows\\foreign.png"}}); }, "caller cannot choose capture output path");
        validate_action({{"cmd", "type"}, {"text", "한글\n\"café\" 😀"}});

        // viewer_credential: the guest's one-time viewer account; a bare request only.
        validate_action({{"cmd", "viewer_credential"}});
        validate_action({{"cmd", "viewer_credential"}, {"account", "console"}});
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"account", "x"}}); }, "credential request names only the console account");
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"account", 1}}); }, "credential account must be text");
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"user", "console"}}); }, "credential request takes no other fields");
        validate_action({{"cmd", "viewer_detach"}});
        rejects([&] { validate_action({{"cmd", "viewer_detach"}, {"account", "console"}}); }, "detach request takes no fields");
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"hwnd", 131234}, {"pid", 3628}}); }, "credential request cannot be targeted");
        // accept_unverified_part (D-20261129-01): a boolean on the console logon request, nowhere else.
        validate_action({{"cmd", "console_logon"}});
        validate_action({{"cmd", "console_logon"}, {"accept_unverified_part", true}});
        validate_action({{"cmd", "console_logon"}, {"accept_unverified_part", false}});
        rejects([&] { validate_action({{"cmd", "console_logon"}, {"accept_unverified_part", 1}}); }, "accept_unverified_part must be boolean");
        rejects([&] { validate_action({{"cmd", "console_logon"}, {"accept_unverified_part", "true"}}); }, "accept_unverified_part must be boolean, not text");
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"accept_unverified_part", true}}); }, "a viewer credential never takes accept_unverified_part");
        rejects([&] { validate_action({{"cmd", "viewer_credential"}, {"account", "console"}, {"accept_unverified_part", true}}); }, "nor with the console account");
        rejects([&] { validate_action({{"cmd", "viewer_detach"}, {"accept_unverified_part", true}}); }, "only the logon requests take accept_unverified_part");
        rejects([&] { validate_action({{"cmd", "console_logoff"}, {"accept_unverified_part", true}}); }, "a logoff takes no accept_unverified_part");
        rejects([&] { validate_action({{"cmd", "info"}, {"accept_unverified_part", true}}); }, "info takes no accept_unverified_part");
        // viewer_logoff: release of the viewer session (D-20261024-01); a bare request only.
        validate_action({{"cmd", "viewer_logoff"}});
        // console_logoff: the logged-on desktop handed to another VM (D-20261104-04); a bare request only.
        validate_action({{"cmd", "console_logoff"}});
        rejects([&] { validate_action({{"cmd", "console_logoff"}, {"session", 2}}); }, "console logoff takes no fields");
        rejects([&] { validate_action({{"cmd", "console_logoff"}, {"hwnd", 131234}, {"pid", 3628}}); }, "console logoff cannot be targeted");
        rejects([&] { validate_action({{"cmd", "viewer_logoff"}, {"session", 2}}); }, "logoff request takes no fields");
        rejects([&] { validate_action({{"cmd", "viewer_logoff"}, {"hwnd", 131234}, {"pid", 3628}}); }, "logoff request cannot be targeted");
        // The WindowsSandboxClient fragment carries the credential verbatim, so only the guest's alphabet is allowed in it.
        const auto fragment = viewer_fragment("750b45fb-5f6a-4b1e-9c1d-0123456789ab", L"DbiViewer", L"abcXYZ019._!Aa1");
        check(fragment == L"<ContainerId>750b45fb-5f6a-4b1e-9c1d-0123456789ab</ContainerId><AccountUser>DbiViewer</AccountUser>"
                          L"<AccountPassword>abcXYZ019._!Aa1</AccountPassword>", "viewer fragment shape");
        check(fragment_safe(L"abcXYZ019._!Aa1") && !fragment_safe(L"") && !fragment_safe(L"a b") && !fragment_safe(L"a<b") &&
              !fragment_safe(L"a&b") && !fragment_safe(L"a\"b") && !fragment_safe(L"a'b") && !fragment_safe(L"한글") &&
              !fragment_safe(std::wstring(1, L'\x7f')), "fragment accepts printable ASCII without XML/blank characters only");
        rejects([&] { (void)viewer_fragment("not-a-guid", L"DbiViewer", L"abc!Aa1"); }, "fragment needs a canonical container id");
        rejects([&] { (void)viewer_fragment("750b45fb-5f6a-4b1e-9c1d-0123456789ab", L"Dbi Viewer", L"abc!Aa1"); }, "fragment refuses an unsafe account");
        rejects([&] { (void)viewer_fragment("750b45fb-5f6a-4b1e-9c1d-0123456789ab", L"DbiViewer", L"a<b"); }, "fragment refuses an unsafe password");
        check(true, "Unicode and newlines accepted as data");
        // --resolution WxH for the hidden logon that stays connected (P2-GUI-05).
        check(parse_resolution(L"1280x800") == std::pair<int, int>{1280, 800} &&
              parse_resolution(L"640x480") == std::pair<int, int>{640, 480} &&
              parse_resolution(L"3840x2160") == std::pair<int, int>{3840, 2160}, "resolution WxH parsed");
        for (const auto* bad : {L"639x480", L"640x479", L"3841x2160", L"1280X800", L"1280x", L"x800", L"+1280x800",
                                L"1280 x800", L"12800x800", L"1280x800x1", L"", L"axb"})
            check(parse_resolution(bad).first == 0, "malformed or out-of-range resolution refused");
        check(resolution_allowed(640, 480) && !resolution_allowed(8192, 8192) && !resolution_allowed(1280, 0),
              "resolution range 640x480..3840x2160");
        for (const auto* cmd : {"capture", "click", "type", "key"}) {
            Json action{{"cmd", cmd}, {"hwnd", uint64_t{131234}}, {"pid", 3628}};
            if (std::string_view(cmd) == "click") { action["x"] = 300; action["y"] = 200; }
            if (std::string_view(cmd) == "type") action["text"] = "한글";
            if (std::string_view(cmd) == "key") { action["vk"] = 13; action["down"] = true; }
            validate_action(action);
        }
        check(true, "window target accepted on capture/click/type/key");
        // Freshness of coordinates (P2-GUI-05). Values come as parsed JSON text does (unsigned for a
        // non-negative literal), and each refusal must come from its own rule, so the message is checked.
        const auto refuses_with = [&](const Json& action, std::string_view expected, const char* name) {
            std::string message;
            try { validate_action(action); } catch (const dbi::Error& error) { message = error.what(); }
            check(!message.empty() && message.find(expected) != std::string::npos, name);
        };
        const auto parsed = [](const char* text) { return Json::parse(text); };
        validate_action(parsed(R"({"cmd":"click","x":300,"y":200,"epoch":1048576})"));
        validate_action(parsed(R"({"cmd":"move","x":0,"y":0,"epoch":9007199254740991})"));
        validate_action({{"cmd", "click"}, {"x", 1}, {"y", 1}, {"epoch", 1048576}});  // a positive signed value, like hwnd/pid
        validate_action(parsed(R"({"cmd":"display"})"));
        validate_action(parsed(R"({"cmd":"click","x":30,"y":40,"hwnd":131234,"pid":3628,"frame_width":400,"frame_height":300})"));
        check(true, "epoch on a screen click/move, frame size on a window click, display action accepted");
        const char* epoch_range = "Display epoch must be a positive integer below 2^53";
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":0})"), epoch_range, "epoch zero refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":-5})"), epoch_range, "negative epoch refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":"1048576"})"), epoch_range, "text epoch refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":1048576.0})"), epoch_range, "float epoch refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":true})"), epoch_range, "boolean epoch refused");
        refuses_with(parsed(R"({"cmd":"move","x":1,"y":1,"epoch":9007199254740992})"), epoch_range, "epoch at 2^53 refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"epoch":1048576,"hwnd":131234,"pid":3628})"),
                     "window-targeted action takes no display epoch", "window click takes no display epoch");
        for (const auto* text : {R"({"cmd":"capture","epoch":1048576})", R"({"cmd":"key","vk":13,"down":true,"epoch":1048576})",
                                 R"({"cmd":"type","text":"a","epoch":1048576})", R"({"cmd":"display","epoch":1048576})",
                                 R"({"cmd":"display","hwnd":131234,"pid":3628})"})
            refuses_with(parsed(text), "Unexpected guest action field", "epoch only on click/move; display takes no fields");
        const char* frame_range = "Frame size must be a positive integer up to 16384";
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"frame_width":400,"frame_height":300})"),
                     "Only a window-targeted click names a frame size", "screen click takes no frame size");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"hwnd":131234,"pid":3628,"frame_width":400})"),
                     "needs both frame_width and frame_height", "frame size needs both sides");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"hwnd":131234,"pid":3628,"frame_width":0,"frame_height":300})"),
                     frame_range, "zero frame side refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"hwnd":131234,"pid":3628,"frame_width":16385,"frame_height":300})"),
                     frame_range, "frame side above 16384 refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"hwnd":131234,"pid":3628,"frame_width":"400","frame_height":300})"),
                     frame_range, "text frame side refused");
        refuses_with(parsed(R"({"cmd":"type","text":"a","hwnd":131234,"pid":3628,"frame_width":400,"frame_height":300})"),
                     "Unexpected guest action field", "frame size only on a window click");
        // Agent protocol 3: double click, wheel, drag, chords, the VM's clipboard (screen only).
        validate_action(parsed(R"({"cmd":"click","x":10,"y":20,"count":2,"epoch":1048576})"));
        validate_action(parsed(R"({"cmd":"scroll","x":10,"y":20,"delta":-3})"));
        validate_action(parsed(R"({"cmd":"scroll","x":10,"y":20,"delta":30,"horizontal":true,"epoch":1048576})"));
        validate_action(parsed(R"({"cmd":"drag","x":10,"y":20,"x2":300,"y2":200,"epoch":1048576})"));
        validate_action(parsed(R"({"cmd":"keys","vks":[17,16,27]})"));
        validate_action(parsed(R"({"cmd":"keys","vks":[91,82]})"));  // Win+R passes here; the agent refuses only Win+L
        validate_action(parsed(R"({"cmd":"clipboard_set","text":"줄\r\n\ttab \"q\""})"));
        validate_action(parsed(R"({"cmd":"clipboard_get"})"));
        check(true, "protocol-3 actions accepted (double click, wheel, drag, chord, clipboard)");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"count":3})"), "Click count must be 1 or 2", "triple click refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"count":"2"})"), "Click count must be 1 or 2", "text click count refused");
        refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"count":2,"hwnd":131234,"pid":3628})"),
                     "window-targeted click takes no count", "window click takes no count");
        const char* delta_range = "Scroll delta must be a nonzero integer from -30 to 30";
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1,"delta":0})"), delta_range, "zero wheel delta refused");
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1,"delta":31})"), delta_range, "wheel delta above 30 refused");
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1,"delta":1.5})"), delta_range, "fractional wheel delta refused");
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1,"delta":1,"horizontal":1})"), "horizontal must be boolean", "horizontal must be boolean");
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1})"), "Missing guest action field: delta", "scroll needs a delta");
        refuses_with(parsed(R"({"cmd":"drag","x":1,"y":1,"x2":-1,"y2":5})"), "Guest input value out of range", "drag end off screen refused");
        refuses_with(parsed(R"({"cmd":"drag","x":1,"y":1,"x2":2})"), "Missing guest action field: y2", "drag needs both ends");
        refuses_with(parsed(R"({"cmd":"drag","x":1,"y":1,"x2":2,"y2":2,"button":"right"})"), "Unexpected guest action field", "drag button is GuestControl only");
        refuses_with(parsed(R"({"cmd":"scroll","x":1,"y":1,"delta":1,"hwnd":131234,"pid":3628})"), "Unexpected guest action field", "scroll cannot be window-targeted");
        refuses_with(parsed(R"({"cmd":"keys","vks":[]})"), "vks must list 1 to 6 keys", "empty chord refused");
        refuses_with(parsed(R"({"cmd":"keys","vks":[1,2,3,4,5,6,7]})"), "vks must list 1 to 6 keys", "seven-key chord refused");
        refuses_with(parsed(R"({"cmd":"keys","vks":[17,17]})"), "vks must not repeat a key", "repeated chord key refused");
        refuses_with(parsed(R"({"cmd":"keys","vks":[17,255]})"), "virtual-key codes 1 to 254", "chord key out of range refused");
        refuses_with(parsed(R"({"cmd":"keys","vks":"17+67"})"), "vks must list 1 to 6 keys", "chord as text refused");
        refuses_with(parsed(R"({"cmd":"clipboard_set","text":""})"), "Guest text is empty or too large", "empty clipboard text refused");
        refuses_with(parsed(R"({"cmd":"clipboard_get","text":"x"})"), "Unexpected guest action field", "clipboard read takes no fields");
        refuses_with(parsed(R"({"cmd":"clipboard_set","text":"x","hwnd":131234,"pid":3628})"), "Unexpected guest action field", "clipboard cannot be window-targeted");
        refuses_with(parsed(R"({"cmd":"keys","vks":[76,91]})"), "Win+L would lock the session", "Win+L refused before it reaches the VM");
        refuses_with(parsed(R"({"cmd":"keys","vks":[92,16,76]})"), "Win+L would lock the session", "right Win+Shift+L refused too");
        {
            // The broker's GuestControl words for each protocol-3 action, and GuestControl's own parser accepts them.
            const auto words = [&](const char* text) { return guest_control_arguments(parsed(text), L"C:\\frames\\f.png"); };
            const auto accepted_by_guest_control = [](std::vector<std::wstring> args) { return dbi::guest_control::valid_commands(args); };
            const auto dbl = words(R"({"cmd":"click","x":10,"y":20,"count":2,"epoch":1048576})");
            check(dbl == std::vector<std::wstring>{L"--epoch", L"1048576", L"--dblclick", L"10", L"20"} && accepted_by_guest_control(dbl),
                  "a counted click is --epoch N --dblclick X Y");
            check(words(R"({"cmd":"click","x":10,"y":20,"count":1})") == std::vector<std::wstring>{L"--click", L"10", L"20"},
                  "count 1 stays a plain click");
            const auto chord = words(R"({"cmd":"keys","vks":[16,9]})");
            check(chord == std::vector<std::wstring>{L"--keys", L"016+009"} && accepted_by_guest_control(chord) &&
                  dbi::guest_control::chord_keys(chord[1]) == std::vector<int>{16, 9}, "Shift+Tab goes as three-digit codes and reads back as 16, 9");
            const auto wheel = words(R"({"cmd":"scroll","x":5,"y":6,"delta":-3,"horizontal":true})");
            check(wheel == std::vector<std::wstring>{L"--scroll", L"5", L"6", L"-3", L"h"} && accepted_by_guest_control(wheel),
                  "a horizontal wheel is --scroll X Y N h");
            const auto pull = words(R"({"cmd":"drag","x":1,"y":2,"x2":30,"y2":40,"epoch":1048576})");
            check(pull == std::vector<std::wstring>{L"--epoch", L"1048576", L"--drag", L"1", L"2", L"30", L"40"} && accepted_by_guest_control(pull),
                  "a drag is --epoch N --drag X1 Y1 X2 Y2");
            const auto set = words(R"({"cmd":"clipboard_set","text":"줄\r\n"})");
            check(set == std::vector<std::wstring>{L"--clip-set", L"줄\r\n"} && accepted_by_guest_control(set), "clipboard text goes as one operand");
            check(words(R"({"cmd":"clipboard_get"})") == std::vector<std::wstring>{L"--clip-get"}, "clipboard read");
            // The logon requests and the caller's word for an unverified Windows part (D-20261129-01).
            const auto logon = words(R"({"cmd":"console_logon"})");
            const auto logon_accept = words(R"({"cmd":"console_logon","accept_unverified_part":true})");
            check(logon == std::vector<std::wstring>{L"--console-logon"} && accepted_by_guest_control(logon) &&
                  words(R"({"cmd":"console_logon","accept_unverified_part":false})") == logon, "a console logon without the word is the bare command");
            check(logon_accept == std::vector<std::wstring>{L"--console-logon", L"accept-unverified"} && accepted_by_guest_control(logon_accept),
                  "a console logon that accepts an unverified part says so");
            check(words(R"({"cmd":"viewer_credential","account":"console"})") == std::vector<std::wstring>{L"--viewer-credential", L"console"} &&
                  !accepted_by_guest_control({L"--viewer-credential", L"console", L"accept-unverified"}) &&
                  !accepted_by_guest_control({L"--viewer-credential", L"accept-unverified"}),
                  "a credential request has no such word, and GuestControl refuses one");
            check(words(R"({"cmd":"capture"})") == std::vector<std::wstring>{L"--capture", L"C:\\frames\\f.png"}, "a capture names the broker's own file");
            for (int vk = 1; vk <= 254; ++vk) {
                const auto one = guest_control_arguments(Json{{"cmd", "keys"}, {"vks", Json::array({vk})}}, L"");
                if (one.size() != 2 || dbi::guest_control::chord_keys(one[1]) != std::vector<int>{vk})
                    throw std::runtime_error("a key code does not read back as itself");
            }
            check(true, "every single-key chord 1-254 reads back as that key");
        }
        {
            // The job family (guest_jobs.hpp): a program read back, a copy through a share, their state.
            validate_action(parsed(R"({"cmd":"exec_start","line":"cmd.exe /c dir"})"));
            validate_action(parsed(R"({"cmd":"exec_start","line":"cmd.exe /c dir","cwd":"C:\\Users\\Public","wait_ms":1500})"));
            validate_action(parsed(R"({"cmd":"copy_start","share":"11111111-2222-3333-4444-555555555555","direction":"to_vm","name":"report.pdf","path":"C:\\Users\\Public\\Desktop\\"})"));
            validate_action(parsed(R"({"cmd":"job_status","job_id":1025,"stdout_offset":10,"stderr_offset":0,"max_bytes":196608,"wait_ms":1000})"));
            validate_action(parsed(R"({"cmd":"job_kill","job_id":1025})"));
            validate_action(parsed(R"({"cmd":"job_release","job_id":1025})"));
            validate_action(parsed(R"({"cmd":"exec_start","line":"a","token":"3f2c1b9e-0d4a-4b7e-9a51-6c2f0e8d7a10"})"));
            validate_action(parsed(R"({"cmd":"copy_start","share":"11111111-2222-3333-4444-555555555555","direction":"from_vm","name":"item","path":"C:\\a","token":"t1"})"));
            refuses_with(parsed(R"({"cmd":"exec_start","line":"a","token":"has space"})"), "token must be 1 to 64 letters, digits or '-'", "a token is letters, digits and '-'");
            refuses_with(parsed(R"({"cmd":"exec_start","line":"a","token":7})"), "token must be text", "a token is text");
            refuses_with(parsed(R"({"cmd":"job_status","job_id":1,"token":"t"})"), "Unexpected guest action field", "only a start carries a token");
            refuses_with(parsed(R"({"cmd":"job_release"})"), "Missing guest action field: job_id", "a release names its job");
            refuses_with(parsed(R"({"cmd":"exec_start","line":""})"), "exec_start needs a command line", "an empty command line is refused");
            refuses_with(parsed(R"({"cmd":"exec_start","line":"a","wait_ms":1501})"), "wait_ms must be a whole number within its limit", "a long wait is refused");
            refuses_with(parsed(R"({"cmd":"exec_start","line":"a","hwnd":1,"pid":2})"), "Unexpected guest action field", "a program start names no window");
            refuses_with(Json{{"cmd", "exec_start"}, {"line", std::string(8193, 'a')}}, "line must be text within its limit", "a command line above 8192 bytes is refused");
            refuses_with(parsed(R"({"cmd":"copy_start","share":"x","direction":"to_vm","name":"a","path":"C:\\a"})"), "canonical id of a share", "a copy names a share id");
            refuses_with(parsed(R"({"cmd":"copy_start","share":"11111111-2222-3333-4444-555555555555","direction":"sideways","name":"a","path":"C:\\a"})"),
                         "direction is to_vm or from_vm", "a copy goes one of two ways");
            refuses_with(parsed(R"({"cmd":"copy_start","share":"11111111-2222-3333-4444-555555555555","direction":"to_vm","name":"..\\a","path":"C:\\a"})"),
                         "one file name in the share", "the share end of a copy is one name");
            refuses_with(parsed(R"({"cmd":"job_status"})"), "Missing guest action field: job_id", "a status names its job");
            refuses_with(parsed(R"({"cmd":"job_status","job_id":-1})"), "job_id must be a whole number within its limit", "a negative job id is refused");
            refuses_with(parsed(R"({"cmd":"job_status","job_id":1,"max_bytes":196609})"), "max_bytes must be a whole number within its limit", "a part above 192 KiB is refused");
            refuses_with(parsed(R"({"cmd":"job_kill","job_id":1,"wait_ms":10})"), "Unexpected guest action field", "a kill takes only the job");
            // They go to GuestControl as one --request operand that its own parser accepts, and only they do.
            const auto request = guest_control_arguments(parsed(R"({"cmd":"exec_start","line":"cmd.exe /c \"echo 한글\""})"), L"");
            check(request.size() == 2 && request[0] == L"--request" && dbi::guest_control::valid_commands(request) &&
                  Json::parse(dbi::utf8(request[1])) == parsed(R"({"cmd":"exec_start","line":"cmd.exe /c \"echo 한글\""})"),
                  "a job request goes as --request with its own JSON");
            check(dbi::guest_control::job_command("exec_start") && dbi::guest_control::job_command("copy_start") &&
                  dbi::guest_control::job_command("job_status") && dbi::guest_control::job_command("job_kill") &&
                  dbi::guest_control::job_command("job_release") &&
                  !dbi::guest_control::job_command("run") && !dbi::guest_control::job_command("viewer_credential") &&
                  !dbi::guest_control::job_command("console_logon"), "--request carries the job family only");
            check(!dbi::guest_control::valid_commands({L"--target", L"131234", L"3628", L"--request", L"{}"}), "--request is never window-targeted");
            // The right button: a single screen click.
            validate_action(parsed(R"({"cmd":"click","x":10,"y":20,"button":"right"})"));
            validate_action(parsed(R"({"cmd":"click","x":10,"y":20,"button":"left","count":2})"));
            refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"button":"middle"})"), "Click button must be left or right", "only the left and right buttons");
            refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"button":"right","count":2})"), "A right click is a single click", "no right double click");
            refuses_with(parsed(R"({"cmd":"click","x":1,"y":1,"button":"right","hwnd":131234,"pid":3628})"), "window-targeted click takes no button", "a window click names no button");
            refuses_with(parsed(R"({"cmd":"move","x":1,"y":1,"button":"right"})"), "Unexpected guest action field", "only a click names a button");
            const auto right = guest_control_arguments(parsed(R"({"cmd":"click","x":10,"y":20,"button":"right"})"), L"");
            check(right == std::vector<std::wstring>{L"--click", L"10", L"20", L"right"} && dbi::guest_control::valid_commands(right),
                  "a right click is --click X Y right");
            check(guest_control_arguments(parsed(R"({"cmd":"click","x":10,"y":20,"button":"left"})"), L"") == std::vector<std::wstring>{L"--click", L"10", L"20"},
                  "a left click stays the plain click");
        }
        {
            // Viewer HTTP pieces: parsing, host/token checks, frame path and input mapping.
            namespace vh = view_http;
            vh::Request r;
            check(vh::parse_head("GET /frame?hwnd=131234&pid=3628&t=ab%20cd HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nX-A:  v \r\n\r\n", r) &&
                  r.method == "GET" && r.path == "/frame" && r.query.at("hwnd") == "131234" && r.query.at("t") == "ab cd" &&
                  r.headers.at("host") == "127.0.0.1:8080" && r.headers.at("x-a") == "v ", "request head parsed");
            check(!vh::parse_head("GET\r\n\r\n", r) && !vh::parse_head("GET frame HTTP/1.1\r\n\r\n", r) &&
                  !vh::parse_head("GET / HTTP/1.1\r\n:bad\r\n\r\n", r), "malformed request heads refused");
            check(vh::host_allowed("127.0.0.1:8080", 8080) && vh::host_allowed("localhost:8080", 8080) &&
                  !vh::host_allowed("127.0.0.1:8081", 8080) && !vh::host_allowed("example.com:8080", 8080) &&
                  !vh::host_allowed("127.0.0.1", 8080), "only loopback hosts with the bound port");
            check(vh::token_matches("abcd", "abcd") && !vh::token_matches("abce", "abcd") &&
                  !vh::token_matches("", "") && !vh::token_matches("abc", "abcd"), "token comparison");
            const auto ws = new_id();
            check(vh::frame_path_inside(root, ws, root / L"workspaces" / dbi::wide(ws) / (dbi::wide(new_id()) + L".png")), "own frame accepted");
            check(!vh::frame_path_inside(root, ws, root / L"workspaces" / dbi::wide(new_id()) / (dbi::wide(new_id()) + L".png")) &&
                  !vh::frame_path_inside(root, ws, root / L"workspaces" / dbi::wide(ws) / L"x.png") &&
                  !vh::frame_path_inside(root, ws, root / L"workspaces" / dbi::wide(ws) / L".." / (dbi::wide(new_id()) + L".png")) &&
                  !vh::frame_path_inside(root, ws, root / L"workspaces" / dbi::wide(ws) / (dbi::wide(new_id()) + L".txt")),
                  "foreign, non-GUID, traversal and non-png frame paths refused");
            const auto click = vh::input_action({{"cmd", "click"}, {"hwnd", 131234}, {"pid", 3628}, {"x", 10}, {"y", 20}});
            check(click.at("cmd") == "click" && click.at("hwnd") == 131234 && click.at("x") == 10, "viewer click maps to a window-targeted action");
            check(vh::input_action({{"cmd", "type"}, {"hwnd", 131234}, {"pid", 3628}, {"text", "한글"}}).at("text") == "한글", "viewer type keeps text");
            rejects([&] { vh::input_action({{"cmd", "run"}, {"hwnd", 131234}, {"pid", 3628}, {"exe", "cmd.exe"}}); }, "viewer cannot run programs");
            rejects([&] { vh::input_action({{"cmd", "click"}, {"x", 1}, {"y", 1}}); }, "viewer input must name a window");
            rejects([&] { vh::input_action({{"cmd", "click"}, {"hwnd", 131234}, {"pid", 3628}, {"x", 1}, {"y", 1}, {"path", "C:\\x"}}); }, "unknown fields reach validate_action and are refused");
            rejects([&] { vh::input_action({{"cmd", "capture"}, {"hwnd", 131234}, {"pid", 3628}}); }, "viewer input endpoint does not capture");
            const auto page = view_page("deadbeef", ws);
            check(page.find("nonce=\"deadbeef\"") != std::string::npos && page.find(ws) != std::string::npos &&
                  page.find("%TOKEN%") == std::string::npos && page.find("%ID%") == std::string::npos, "page substitutes token and id");
        }
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234}}); }, "hwnd without pid refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"pid", 3628}}); }, "pid without hwnd refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 0}, {"pid", 3628}}); }, "null window refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", -1}, {"pid", 3628}}); }, "negative window refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", "131234"}, {"pid", 3628}}); }, "string window refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234}, {"pid", uint64_t{0x100000000}}}); }, "pid above 32 bits refused");
        rejects([&] { validate_action({{"cmd", "move"}, {"x", 1}, {"y", 1}, {"hwnd", 131234}, {"pid", 3628}}); }, "move has no window form");
        rejects([&] { validate_action({{"cmd", "run"}, {"exe", "x"}, {"hwnd", 131234}, {"pid", 3628}}); }, "run cannot be targeted");
        rejects([&] { validate_action({{"cmd", "info"}, {"hwnd", 131234}, {"pid", 3628}}); }, "info cannot be targeted");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234.5}, {"pid", 3628}}); }, "fractional window refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234}, {"pid", true}}); }, "boolean pid refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234}, {"pid", 0}}); }, "zero pid refused");
        rejects([&] { validate_action({{"cmd", "capture"}, {"hwnd", 131234}, {"pid", -3628}}); }, "negative pid refused");
        validate_action({{"cmd", "capture"}, {"hwnd", UINT64_MAX}, {"pid", uint64_t{0xFFFFFFFF}}});
        check(true, "largest window handle and pid accepted");
        std::string hangul;  // 4097 syllables: 12291 UTF-8 bytes, 4097 UTF-16 units
        for (int i = 0; i < 4097; ++i) hangul += "한";
        validate_action({{"cmd", "type"}, {"text", hangul}});
        check(true, "untargeted type keeps the 16384-byte limit");
        rejects([&] { validate_action({{"cmd", "type"}, {"text", hangul}, {"hwnd", 131234}, {"pid", 3628}}); },
                "targeted type limited to 4096 UTF-16 units on the host");
        validate_action({{"cmd", "type"}, {"text", hangul.substr(3)}, {"hwnd", 131234}, {"pid", 3628}});
        check(true, "targeted type at 4096 UTF-16 units accepted");
        std::atomic<int> active = 0;
        {
            const auto race_root = parent / dbi::wide(new_id());
            const std::string key(64, 'c');
            const auto cache = race_root / L"images" / dbi::wide(key);
            dbi::fs::create_directories(cache);
            std::atomic<int> writes = 0;
            std::atomic<bool> write_failed = false;
            Manager manager(race_root, owner.sid,
                [&](const Json&, std::stop_token stop, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", key},
                        {"image_cache_directory", dbi::path_utf8(cache)}});
                    while (!stop.stop_requested()) {
                        dbi::Handle file(CreateFileW((cache / L"operations.jsonl").c_str(), GENERIC_WRITE, 0,
                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                        DWORD count{};
                        if (!file || !WriteFile(file.get(), "{}\n", 3, &count, nullptr) || count != 3) write_failed = true;
                        else ++writes;
                        Sleep(1);
                    }
                    events({{"phase", "prepared"}, {"layer_id", new_id()}});
                    return {{"cleaned_up", true}, {"cancelled_before_create", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            for (int i = 0; i < 100; ++i) {
                const auto plan = manager.dispatch({{"method", "image_cleanup_plan"}, {"image_key", key}}, owner.sid);
                check(plan["metadata_inspected"] == false && plan["can_execute"] == false,
                    "concurrent preparation is refused before pinning metadata");
                Sleep(1);
            }
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            wait_for(manager, owner.sid, id, "Stopped");
            check(writes > 0 && !write_failed, "cleanup inspection never obstructs the concurrent cache writer");
        }
        {
            Manager manager(root, owner.sid, fake_runner(active));
            rejects([&] { manager.dispatch({{"method", "list"}}, "S-1-0-0"); }, "request cannot impersonate owner");
            rejects([&] { manager.dispatch({{"method", "start"}, {"owner_sid", owner.sid}}, owner.sid); }, "owner field cannot be supplied");
            rejects([&] { manager.dispatch({{"method", "start"}, {"container_id", new_id()}}, owner.sid); }, "client cannot choose a VM to adopt");
            rejects([&] { manager.dispatch({{"method", "start"}, {"memory_mb", -1}}, owner.sid); }, "negative memory denied");
            rejects([&] { manager.dispatch({{"method", "start"}, {"startup_timeout_ms", 9999999}}, owner.sid); }, "unbounded startup timeout denied");
            rejects([&] { manager.dispatch({{"method", "start"}, {"viewer", "yes"}}, owner.sid); }, "viewer flag must be boolean");
            rejects([&] { manager.dispatch({{"method", "start"}, {"allow_extra_image", "yes"}}, owner.sid); }, "allow_extra_image must be boolean");
            rejects([&] { manager.dispatch({{"method", "stop"}, {"id", new_id()}}, owner.sid); }, "foreign VM stop denied");
            const auto a = manager.dispatch({{"method", "start"}, {"label", "한글 café 😀"}}, owner.sid).at("id").get<std::string>();
            const auto b = manager.dispatch({{"method", "start"}, {"label", "B"}, {"viewer", true}}, owner.sid).at("id").get<std::string>();
            const auto ar = wait_for(manager, owner.sid, a, "Running");
            const auto br = wait_for(manager, owner.sid, b, "Running");
            check(active == 2 && ar["container_id"] != br["container_id"], "two environments have independent identities");
            check(ar["viewer"] == false && br["viewer"] == true, "viewer flag is recorded per workspace and defaults to off");
            check(ar["automation_ready"] == false, "running never implies AutomationReady");
            check(ar["label"] == "한글 café 😀", "Unicode retained in memory");
            check(dbi::read_json(root / L"workspaces" / (dbi::wide(a) + L".json"))["label"] == ar["label"], "Unicode retained on disk");
            rejects([&] { manager.dispatch({{"method", "shutdown"}}, owner.sid); }, "active workspaces prevent broker shutdown");
            manager.dispatch({{"method", "stop"}, {"id", a}}, owner.sid);
            const auto stopped = wait_for(manager, owner.sid, a, "Stopped");
            check(stopped["cleanup_confirmed"] == true && active == 1, "A stop releases only A");
            check(manager.dispatch({{"method", "status"}, {"id", b}}, owner.sid)["state"] == "Running", "B survives A stop");
            check(manager.dispatch({{"method", "stop"}, {"id", a}}, owner.sid)["state"] == "Stopped", "repeated stop is idempotent");
            manager.dispatch({{"method", "stop"}, {"id", b}}, owner.sid);
            wait_for(manager, owner.sid, b, "Stopped");
            check(manager.idle() && active == 0, "both explicit stops make broker idle");
        }
        {
            // Memory above the old 8192 MB limit (2026-11-26): what the PC has is taken, more is refused by name before
            // any record is made. The PC's memory is set for each case. Its own root: a later block counts the records
            // of `root`.
            std::atomic<int> running = 0;
            std::atomic<unsigned> reached = 0;
            const auto memory_root = parent / dbi::wide(new_id());
            Manager manager(memory_root, owner.sid, [&](const Json& request, std::stop_token stop, const Events& events) -> Json {
                reached = request.at("memory_mb").get<unsigned>();  // as the real worker reads it (workspace_native.cpp)
                return fake_runner(running)(request, stop, events);
            });
            const auto code_of = [&](int memory_mb) {
                try { manager.dispatch({{"method", "start"}, {"memory_mb", memory_mb}}, owner.sid); }
                catch (const dbi::Error& error) { return std::string(error.code()); }
                return std::string("accepted");
            };
            const auto runs = [&](int memory_mb) {
                const auto id = manager.dispatch({{"method", "start"}, {"memory_mb", memory_mb}}, owner.sid).at("id").get<std::string>();
                const auto record = wait_for(manager, owner.sid, id, "Running");
                const bool ok = record["memory_mb"] == memory_mb && reached == static_cast<unsigned>(memory_mb);
                manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
                wait_for(manager, owner.sid, id, "Stopped");
                return ok;
            };
            const auto no_record = [&] {
                const auto folder = memory_root / L"workspaces";
                return manager.dispatch({{"method", "list"}}, owner.sid)["workspaces"].empty() &&
                       (!dbi::fs::exists(folder) || dbi::fs::is_empty(folder));
            };
            {
                HostMemory pc(16384ull);  // a PC of 16 GB
                check(code_of(16385) == "memory_exceeds_host", "more than this PC's memory is refused as memory_exceeds_host");
                check(no_record(), "the refused start leaves no record, in memory or on disk");
                check(runs(16384), "16 GB is taken on a PC of 16 GB (above the old 8192 MB limit) and reaches the worker");
            }
            {
                HostMemory pc(kTestHostMemoryMb);  // more than the limit: only the range decides
                check(code_of(kWorkspaceMemoryMaxMb + 1) == "invalid_request", "memory above the limit is refused as out of range");
                check(code_of(kWorkspaceMemoryMinMb - 1) == "invalid_request", "memory below the guest minimum is refused as out of range");
                check(runs(kWorkspaceMemoryMaxMb), "the limit itself (128 GB) is taken");
            }
            {
                HostMemory pc(0ull);  // the PC's memory cannot be read
                check(runs(20000), "a PC whose memory cannot be read is not refused on that ground");
            }
            {
                HostMemory pc(1024ull);  // a PC of 1 GB: the default (2048 MB) goes through the same rule
                std::string code = "accepted";
                try { manager.dispatch({{"method", "start"}}, owner.sid); } catch (const dbi::Error& error) { code = error.code(); }
                check(code == "memory_exceeds_host", "a start without memory_mb is refused on a PC smaller than the default");
            }
            {
                HostMemory pc(std::nullopt);  // this PC's own
                check(host_memory_mb() >= 1024, "this PC's own memory is read");
            }
            // The CLI parser: the same limits and the same refusal, before any broker is asked.
            const auto cli_code = [&](const wchar_t* memory_mb) {
                std::vector<std::wstring> args{L"workspace", L"start", L"--root", memory_root.native(), L"--memory-mb", memory_mb};
                std::vector<wchar_t*> pointers;
                for (auto& a : args) pointers.push_back(a.data());
                try { (void)cli(static_cast<int>(pointers.size()), pointers.data()); }
                catch (const dbi::Error& error) { return std::string(error.code()); }
                return std::string("ran");
            };
            {
                HostMemory pc(16384ull);
                check(cli_code(L"131073") == "invalid_arguments" && cli_code(L"511") == "invalid_arguments", "the CLI refuses memory outside 512..131072");
                check(cli_code(L"16385") == "memory_exceeds_host", "the CLI refuses more than this PC's memory before a broker is started");
                check(cli_code(L"16384") == "confirmation_required", "the CLI takes 16 GB on a PC of 16 GB (and then asks for --confirm-start)");
            }
            {
                HostMemory pc(kTestHostMemoryMb);
                check(cli_code(L"131072") == "confirmation_required", "the CLI takes the limit itself (128 GB)");
                std::vector<std::wstring> args{L"workspace", L"start", L"--root", memory_root.native(), L"--memory-mb", L"131073"};
                std::vector<wchar_t*> pointers;
                for (auto& a : args) pointers.push_back(a.data());
                std::string said;
                try { (void)cli(static_cast<int>(pointers.size()), pointers.data()); } catch (const dbi::Error& error) { said = error.what(); }
                check(said.find("--memory-mb") != std::string::npos && said.find("512") != std::string::npos && said.find("131072") != std::string::npos,
                      "the CLI's refusal names the option and both limits");
            }
            {
                HostMemory pc(0ull);
                check(cli_code(L"20000") == "confirmation_required", "the CLI does not refuse on a PC whose memory cannot be read");
            }
        }
        {
            // One more image beside other work folders' layers (layer_census.hpp): the request's own choice reaches
            // the worker and the record, the census the worker saw is kept, and a refusal before anything was made
            // ends Failed with its cleanup confirmed (nothing to reconcile).
            std::atomic<int> allowed = -1;
            const auto limit_root = parent / dbi::wide(new_id());  // its own root: the next block counts the records of `root`
            Manager manager(limit_root, owner.sid, [&](const Json& request, std::stop_token, const Events& events) -> Json {
                allowed = request.value("allow_extra_image", false) ? 1 : 0;
                events({{"phase", "layer_census"}, {"layer_census", {{"total", 4}, {"sandbox_base", 1}, {"this_root", 0}, {"other", 3}}}});
                return {{"error", {{"code", "image_limit_reached"}, {"message", "fixture"}}},
                        {"runtime_creation", "not_attempted"}, {"cleanup_scope", "runtime_only"}, {"cleaned_up", true}};
            });
            const auto plain = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto refused = wait_for(manager, owner.sid, plain, "Failed");
            check(allowed == 0 && !refused.contains("allow_extra_image"), "one more image is never the default");
            check(refused["result"]["error"]["code"] == "image_limit_reached" && refused["cleanup_confirmed"] == true &&
                  refused["runtime_creation"] == "not_attempted" && refused["layer_census"]["other"] == 3,
                  "a refused preparation is Failed, cleaned, and keeps the census it saw");
            const auto extra = manager.dispatch({{"method", "start"}, {"allow_extra_image", true}}, owner.sid).at("id").get<std::string>();
            const auto asked = wait_for(manager, owner.sid, extra, "Failed");
            check(allowed == 1 && asked["allow_extra_image"] == true, "the explicit choice reaches the worker and the record");
        }
        {
            Manager reopened(root, owner.sid, fake_runner(active));
            check(reopened.dispatch({{"method", "list"}}, owner.sid)["workspaces"].size() == 2, "records survive client/manager lifetime");
            check(active == 0, "reopening never re-creates or adopts a VM");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid, fake_runner(active, false));
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            wait_for(manager, owner.sid, id, "Running");
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            check(wait_for(manager, owner.sid, id, "NeedsReconcile")["cleanup_confirmed"] == false,
                  "failed cleanup cannot report destroyed/stopped");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events&) -> Json {
                    throw dbi::Error("host_contract_unverified", "fixture refusal before any creation");
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            check(wait_for(manager, owner.sid, id, "Failed")["container_id"].is_null(), "preflight refusal never invents a VM");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                            {"image_cache_directory", "fixture-retained-cache"}});
                    throw dbi::Error("image_preparation_failed", "fixture partial image before VM creation");
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(record["container_id"].is_null() && record["cleanup_confirmed"] == false &&
                  record["image_preparation_pending"] == true && record["image_cache_directory"] == "fixture-retained-cache",
                  "incomplete image before VM creation retains reconciliation identity");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                            {"image_cache_directory", "fixture-retained-cache"}});
                    return {{"cleaned_up", true}}; // runtime cleanup cannot prove an incomplete image clean
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            check(wait_for(manager, owner.sid, id, "NeedsReconcile")["cleanup_confirmed"] == false,
                  "runtime cleanup does not erase image preparation uncertainty");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                            {"image_cache_directory", "fixture-ready-cache"}});
                    events({{"phase", "prepared"}, {"layer_id", new_id()}});
                    throw dbi::Error("host_changed_before_boot", "fixture rejection after image readiness");
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "Failed");
            check(record["image_preparation_pending"] == false && record["container_id"].is_null(),
                  "validated retained image is separate from preboot runtime refusal");
        }
        {
            const auto recovery = parent / dbi::wide(new_id());
            Manager manager(recovery, owner.sid,
                [recovery](const Json& request, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                            {"image_cache_directory", "fixture-retained-cache"}});
                    const auto path = recovery / L"workspaces" / (dbi::wide(request.at("id").get<std::string>()) + L".json");
                    // Allow reads/writes, but deny replacement of just this owned
                    // record until exception unwinding closes our handle.
                    dbi::Handle locked(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                    if (!locked) throw dbi::Error("fixture_lock_failed", "Could not lock owned workspace record");
                    events({{"phase", "prepared"}, {"layer_id", new_id()}});
                    throw dbi::Error("fixture_expected_commit_failure", "Prepared record replacement unexpectedly succeeded");
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "NeedsReconcile");
            const auto saved = dbi::read_json(recovery / L"workspaces" / (dbi::wide(id) + L".json"));
            check(record["image_preparation_pending"] == true && record["cleanup_confirmed"] == false &&
                  record["result"]["error"]["code"] == "record_commit_failed" &&
                  saved["image_preparation_pending"] == true && saved["state"] == "NeedsReconcile" && saved["cleanup_confirmed"] == false,
                  "failed prepared record commit preserves pending state in memory and on disk");
        }
        {
            const auto recovery = parent / dbi::wide(new_id());
            std::string id;
            {
                Manager manager(recovery, owner.sid,
                    [](const Json&, std::stop_token, const Events& events) -> Json {
                        events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                                {"image_cache_directory", "fixture-ready-cache"}});
                        events({{"phase", "prepared"}, {"layer_id", new_id()}});
                        return {{"error", {{"code", "startup_timeout"}}}, {"cleaned_up", true},
                                {"cleanup_scope", "runtime_only"}, {"runtime_creation", "not_attempted"}};
                    });
                id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
                const auto record = wait_for(manager, owner.sid, id, "Failed");
                check(record["cleanup_confirmed"] == true && record["runtime_creation"] == "not_attempted" &&
                      record["image_preparation_pending"] == false && record["container_id"].is_null(),
                      "explicit precreation timeout distinguishes runtime absence from retained ready image");
            }
            Manager reopened(recovery, owner.sid, fake_runner(active));
            const auto record = reopened.dispatch({{"method", "status"}, {"id", id}}, owner.sid);
            check(record["state"] == "Failed" && record["cleanup_confirmed"] == true &&
                  record["runtime_creation"] == "not_attempted" && active == 0,
                  "explicit no-creation outcome survives broker restart without starting or adopting a VM");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "image_preparation_pending"}, {"image_key", "fixture-key"},
                            {"image_cache_directory", "fixture-incomplete-cache"}});
                    return {{"error", {{"code", "image_preparation_failed"}}}, {"cleaned_up", true},
                            {"runtime_creation", "not_attempted"}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(record["cleanup_confirmed"] == false && record["image_preparation_pending"] == true &&
                  record["runtime_creation"] == "not_attempted",
                  "explicit no-runtime attempt cannot clear incomplete image debt");
        }
        for (const bool intent : {false, true}) {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [intent](const Json&, std::stop_token, const Events& events) -> Json {
                    if (intent) events({{"phase", "creating"}});
                    return {{"cleaned_up", true}, {"runtime_creation", "not_attempted"},
                            {"container_maybe_created", !intent}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(record["cleanup_confirmed"] == false && record["runtime_creation"] == "conflicting",
                  "creation intent or possible platform creation overrides contradictory no-attempt claim");
        }
        {
            bool event_sent = false;
            const auto runner = native_runner(parent / dbi::wide(new_id()));
            const auto result = runner({{"startup_deadline_tick", GetTickCount64() - 1}, {"startup_timeout_ms", 1000}},
                std::stop_token{}, [&](const Json&) { event_sent = true; });
            check(result["runtime_creation"] == "not_attempted" && result["cleaned_up"] == true &&
                  result["cleanup_scope"] == "runtime_only" && result["error"]["code"] == "startup_timeout" && !event_sent,
                  "actual native runner rejects expired deadline before any preparation or creation event");
        }
        {
            // Separate budgets: an expired preparation deadline is reported as such, whatever the start budget.
            bool event_sent = false;
            const auto runner = native_runner(parent / dbi::wide(new_id()));
            const auto result = runner({{"preparation_deadline_tick", GetTickCount64() - 1},
                                        {"startup_deadline_tick", GetTickCount64() + 600000}, {"startup_timeout_ms", 600000}},
                std::stop_token{}, [&](const Json&) { event_sent = true; });
            check(result["runtime_creation"] == "not_attempted" && result["error"]["code"] == "preparation_timeout" && !event_sent,
                  "native runner bounds preparation by its own deadline");
        }
        {
            // The manager records both budgets and moves the start deadline when the image is ready.
            ULONGLONG reported = 0;
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [&](const Json& request, std::stop_token stop, const Events& events) -> Json {
                    check(request.contains("preparation_deadline_tick") &&
                          request["startup_deadline_tick"].get<ULONGLONG>() < request["preparation_deadline_tick"].get<ULONGLONG>(),
                          "runner receives the preparation deadline beside a start deadline of its original meaning");
                    Sleep(50);  // the start budget must begin after preparation, not at the request
                    reported = GetTickCount64() + request.at("startup_timeout_ms").get<unsigned>();
                    events({{"phase", "prepared"}, {"layer_id", new_id()}, {"startup_deadline_tick", reported}});
                    while (!stop.stop_requested()) Sleep(5);
                    return {{"cleaned_up", true}, {"cancelled_before_create", true}, {"runtime_creation", "not_attempted"}};
                });
            rejects([&] { manager.dispatch({{"method", "start"}, {"preparation_timeout_ms", 59999}}, owner.sid); },
                    "preparation budget below one minute denied");
            rejects([&] { manager.dispatch({{"method", "start"}, {"preparation_timeout_ms", 7200001}}, owner.sid); },
                    "preparation budget above two hours denied");
            const auto started = manager.dispatch({{"method", "start"}, {"startup_timeout_ms", 1000}}, owner.sid);
            check(started["preparation_timeout_ms"] == 3600000 && started["deadline_phase"] == "preparation" &&
                  started["startup_deadline_tick"] == started["preparation_deadline_tick"],
                  "record starts in the preparation phase with the default one-hour budget");
            const auto id = started.at("id").get<std::string>();
            Json record;
            for (int i = 0; i < 400 && (record = manager.dispatch({{"method", "status"}, {"id", id}}, owner.sid))["deadline_phase"] != "start"; ++i)
                Sleep(5);
            check(record["deadline_phase"] == "start" && record["startup_deadline_tick"] == reported &&
                  record["startup_deadline_tick"].get<ULONGLONG>() < record["preparation_deadline_tick"].get<ULONGLONG>(),
                  "prepared event replaces the start deadline with one measured from image readiness");
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            wait_for(manager, owner.sid, id, "Stopped");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    events({{"phase", "inspection_cleanup_unconfirmed"}, {"query_worker",
                        {{"cleanup_confirmed", false}, {"outcome", "synthetic_uncertainty"}}}});
                    return {{"cleaned_up", true}, {"runtime_creation", "not_attempted"},
                            {"error", {{"code", "startup_timeout"}}}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto record = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(record["cleanup_confirmed"] == false && record["runtime_creation"] == "not_attempted" &&
                  record["inspection_cleanup_unconfirmed"] == true,
                  "explicit no-runtime attempt cannot clear query child cleanup uncertainty");
        }
        {
            const auto recovery = parent / dbi::wide(new_id());
            dbi::fs::create_directories(recovery / L"workspaces");
            const auto id = new_id();
            dbi::write_new_json(recovery / L"workspaces" / (dbi::wide(id) + L".json"),
                {{"kind", "dbi.workspace"}, {"schema_version", 1}, {"id", id}, {"owner_sid", owner.sid},
                 {"state", "Running"}, {"container_id", new_id()}, {"cleanup_confirmed", false}});
            Manager restarted(recovery, owner.sid, fake_runner(active));
            check(restarted.dispatch({{"method", "status"}, {"id", id}}, owner.sid)["state"] == "NeedsReconcile",
                  "crash recovery records uncertainty and performs no cleanup");
            check(active == 0, "crash recovery has no backend calls");
        }
        {
            // Records a previous broker left: settled only by the reconciler's word (VM and storage gone),
            // records that never reached creation are closed, open image preparations are left alone.
            const auto recovery = parent / dbi::wide(new_id());
            dbi::fs::create_directories(recovery / L"workspaces");
            const auto write = [&](const std::string& id, Json fields) {
                Json record{{"kind", "dbi.workspace"}, {"schema_version", 1}, {"id", id}, {"owner_sid", owner.sid},
                            {"cleanup_confirmed", false}, {"container_id", nullptr}};
                for (auto& [key, value] : fields.items()) record[key] = value;
                dbi::write_new_json(recovery / L"workspaces" / (dbi::wide(id) + L".json"), record);
            };
            const auto gone = new_id(), present = new_id(), preparing = new_id(), inspecting = new_id(), shared = new_id(),
                       marked = new_id(), unexpected = new_id(), vanished = new_id();
            const auto gone_disk = new_id(), present_disk = new_id(), shared_disk = new_id(), unexpected_disk = new_id(),
                       vanished_disk = new_id();
            write(gone, {{"state", "Running"}, {"container_id", new_id()}, {"storage_id", gone_disk}, {"layer_id", new_id()},
                         {"creation_attempted", true}});
            write(present, {{"state", "Starting"}, {"container_id", new_id()}, {"storage_id", present_disk}, {"layer_id", new_id()},
                            {"creation_attempted", true}});
            write(unexpected, {{"state", "Running"}, {"container_id", new_id()}, {"storage_id", unexpected_disk}, {"layer_id", new_id()},
                               {"creation_attempted", true}});
            // Its storage was removed by the platform (lab 2026-11-02: the restart that applied a cumulative update).
            write(vanished, {{"state", "Running"}, {"container_id", new_id()}, {"storage_id", vanished_disk}, {"layer_id", new_id()},
                             {"creation_attempted", true}});
            write(preparing, {{"state", "Preparing"}, {"image_key", std::string(64, 'a')}, {"image_preparation_pending", true}});
            write(inspecting, {{"state", "Preparing"}});
            // Marked by an earlier broker version: NeedsReconcile without runtime_creation.
            write(marked, {{"state", "NeedsReconcile"}, {"image_key", std::string(64, 'a')}, {"image_preparation_pending", true}});
            write(shared, {{"state", "Running"}, {"container_id", new_id()}, {"storage_id", shared_disk}, {"layer_id", new_id()},
                           {"creation_attempted", true}, {"host_shares", Json::array({{{"id", new_id()}, {"state", "Attached"}}})}});
            std::vector<std::string> asked;
            std::map<std::string, bool> expectation;  // storage_expected as the broker passed it, per record
            bool fail_reconciler = false, any_dry = false, any_real = false;
            Manager restarted(recovery, owner.sid, fake_runner(active), {}, {}, [&](const Json& record, const Json& options) -> Json {
                const bool dry_run = options.at("dry_run").get<bool>();
                (dry_run ? any_dry : any_real) = true;
                if (fail_reconciler) throw dbi::Error("synthetic", "reconciler failed");
                const auto id = record.at("id").get<std::string>();
                if (!dry_run) { asked.push_back(id); expectation[id] = options.value("storage_expected", false); }
                if (id == present) return {{"settled", false}, {"vm", "present"}};
                // Already gone from the platform: settled without deleting anything, listed or not.
                if (id == vanished)
                    return dry_run ? Json{{"would_settle", true}, {"storage", "absent"}} : Json{{"settled", true}, {"vm", "absent"}, {"storage", "absent"}};
                if (dry_run) return {{"would_settle", true}};
                // As reconcile_stale_runtime: a present storage is deleted only when the dry run listed it.
                if (!options.value("storage_expected", false))
                    return {{"settled", false}, {"vm", "absent"}, {"storage", "present"}, {"reason", "storage_not_expected"}};
                return {{"settled", true}, {"vm", "absent"}, {"storage", "deleted"}};
            });
            const auto status = [&](const std::string& id) { return restarted.dispatch({{"method", "status"}, {"id", id}}, owner.sid); };
            check(status(gone)["runtime_creation"] == "attempted" && status(preparing)["runtime_creation"] == "not_attempted" &&
                  status(inspecting)["runtime_creation"] == "not_attempted" && status(marked)["runtime_creation"] == "not_attempted",
                  "restart derives whether creation began from the durable creating event");
            check(status(gone)["state"] == "NeedsReconcile" && !any_dry && !any_real, "a broker start settles nothing by itself");
            const auto preview = restarted.dispatch({{"method", "reconcile"}, {"dry_run", true}}, owner.sid);
            check(preview["dry_run"] == true && preview["records"].size() == 6 && any_dry && !any_real &&
                  status(gone)["state"] == "NeedsReconcile" && status(inspecting)["state"] == "NeedsReconcile",
                  "a dry run reports what it would settle and changes nothing");
            rejects([&] { restarted.dispatch({{"method", "reconcile"}}, owner.sid); }, "settling without the dry run's storage list is refused");
            const auto rows = restarted.dispatch({{"method", "reconcile"},
                {"expect_storages", Json::array({gone_disk, present_disk, shared_disk})}}, owner.sid)["records"];
            check(asked.size() == 5 && std::find(asked.begin(), asked.end(), preparing) == asked.end() &&
                  expectation[gone] && expectation[present] && expectation[shared] && !expectation[unexpected] && !expectation[vanished],
                  "the reconciler is asked about every record whose VM was created, told which storages the dry run listed");
            check(status(unexpected)["state"] == "NeedsReconcile" && status(unexpected)["reconcile_attempt"]["reason"] == "storage_not_expected",
                  "a storage the dry run did not list is not deleted");
            check(status(vanished)["state"] == "Stopped" && status(vanished)["cleanup_confirmed"] == true &&
                  status(vanished)["reconciled_by"]["previous_broker_ended"]["storage"] == "absent",
                  "a record whose storage the platform already removed settles without being listed");
            check(status(gone)["state"] == "Stopped" && status(gone)["cleanup_confirmed"] == true &&
                  status(gone)["reconciled_by"]["previous_broker_ended"]["storage"] == "deleted",
                  "a record whose VM and storage are gone is settled as stopped");
            check(status(present)["state"] == "NeedsReconcile" && status(present)["reconcile_attempt"]["vm"] == "present",
                  "a record whose VM is present stays uncertain with the attempt recorded");
            check(status(inspecting)["state"] == "Failed" && status(inspecting)["cleanup_confirmed"] == true,
                  "a record that never reached creation and has nothing open is closed");
            check(status(preparing)["state"] == "NeedsReconcile" && status(preparing)["image_preparation_pending"] == true,
                  "an open image preparation is left for its retirement or set-aside");
            check(status(shared)["host_shares"][0]["state"] == "ReleasedByVmStop", "a settled record's shares end with its VM");
            check(dbi::read_json(recovery / L"workspaces" / (dbi::wide(gone) + L".json"))["state"] == "Stopped" && rows.size() == 6,
                  "settlement is persisted");
            fail_reconciler = true;
            restarted.dispatch({{"method", "reconcile"}, {"expect_storages", Json::array({present_disk})}}, owner.sid);
            check(status(present)["state"] == "NeedsReconcile" && status(present)["reconcile_attempt"]["error"]["code"] == "synthetic",
                  "a failing reconciler leaves the record uncertain");
            // A new start that sets the cut-off image aside settles that preparation's stale record.
            Manager again(recovery, owner.sid, [](const Json&, std::stop_token, const Events& events) -> Json {
                events({{"phase", "image_interrupted_set_aside"}, {"image_key", std::string(64, 'a')},
                        {"interrupted", {{"set_aside", true}, {"moved_to", "aside"}}}});
                return {{"cleaned_up", true}, {"runtime_creation", "not_attempted"}, {"error", {{"code", "synthetic_stop"}}}};
            });
            const auto id = again.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            wait_for(again, owner.sid, id, "Failed");
            const auto settled = again.dispatch({{"method", "status"}, {"id", preparing}}, owner.sid);
            check(settled["state"] == "Failed" && settled["image_preparation_pending"] == false &&
                  settled["reconciled_by"]["by_workspace"] == id &&
                  again.dispatch({{"method", "status"}, {"id", marked}}, owner.sid)["state"] == "Failed",
                  "set-aside of the cut-off image settles its stale preparation records");
        }
        {
            std::string controlled_id;
            Json controlled_action;
            Manager manager(parent / dbi::wide(new_id()), owner.sid, fake_runner(active),
                [&](const Json& record, const Json& action, std::stop_token) {
                    controlled_id = record.at("container_id").get<std::string>();
                    controlled_action = action;
                    return Json{{"acknowledged", true}, {"task_completed", false}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto running = wait_for(manager, owner.sid, id, "Running");
            const Json action{{"cmd", "type"}, {"text", "한글\ncafé 😀"}};
            const auto reply = manager.dispatch({{"method", "control"}, {"id", id}, {"action", action}}, owner.sid);
            check(controlled_id == running["container_id"].get<std::string>() && controlled_action == action, "control uses owned VM identity and lossless text");
            check(reply["task_completed"] == false, "input acknowledgement does not imply task completion");
            rejects([&] { manager.dispatch({{"method", "control"}, {"id", new_id()}, {"action", action}}, owner.sid); },
                    "control of unowned workspace refused");
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            wait_for(manager, owner.sid, id, "Stopped");
            rejects([&] { manager.dispatch({{"method", "control"}, {"id", id}, {"action", action}}, owner.sid); },
                    "stopped workspace cannot receive input");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token stop, const Events&) {
                    while (!stop.stop_requested()) Sleep(5);
                    return Json{{"cleaned_up", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            const auto stopped = wait_for(manager, owner.sid, id, "Stopped");
            check(stopped["container_id"].is_null(), "cancellation during preparation creates no VM");
        }
        {
            const auto query_root = parent / dbi::wide(new_id());
            std::string query_id;
            {
            Manager manager(query_root, owner.sid,
                [](const Json&, std::stop_token stop, const Events& events) -> Json {
                    while (!stop.stop_requested()) Sleep(5);
                    dbi::inspection::QueryResult query;
                    query.cleanup_confirmed = false;
                    query.outcome = "synthetic_cleanup_unconfirmed";
                    require_inspection_cleanup(query, events);
                    return {{"cleaned_up", true}, {"cancelled_before_create", true}};
                });
            query_id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            manager.dispatch({{"method", "stop"}, {"id", query_id}}, owner.sid);
            const auto uncertain = wait_for(manager, owner.sid, query_id, "NeedsReconcile");
            check(uncertain["container_id"].is_null() && uncertain["cleanup_confirmed"] == false,
                  "pre-VM cancellation cannot hide uncertain query child cleanup");
            check(uncertain["result"]["error"]["code"] == "inspection_worker_cleanup_unconfirmed" &&
                  uncertain["query_worker"]["outcome"] == "synthetic_cleanup_unconfirmed",
                  "query cleanup failure detail survives into workspace record");
            const auto disk = dbi::read_json(query_root / L"workspaces" / (dbi::wide(query_id) + L".json"));
            check(disk["state"] == "NeedsReconcile" && disk["cleanup_confirmed"] == false &&
                  disk["query_worker"] == uncertain["query_worker"],
                  "query cleanup uncertainty is committed to disk");
            }
            Manager reopened(query_root, owner.sid, fake_runner(active));
            const auto recovered = reopened.dispatch({{"method", "status"}, {"id", query_id}}, owner.sid);
            check(recovered["state"] == "NeedsReconcile" && recovered["cleanup_confirmed"] == false &&
                  recovered["query_worker"]["outcome"] == "synthetic_cleanup_unconfirmed" && active == 0,
                  "manager reopen retains query uncertainty without adopting or deleting a process");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) -> Json {
                    dbi::inspection::QueryResult query;
                    query.cleanup_confirmed = false;
                    query.outcome = "synthetic_cleanup_unconfirmed";
                    try { require_inspection_cleanup(query, events); }
                    catch (const dbi::Error&) {
                        throw dbi::Error("synthetic_later_failure", "Later failure cannot erase the query event");
                    }
                    return {{"cleaned_up", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto uncertain = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(uncertain["cleanup_confirmed"] == false &&
                  uncertain["result"]["error"]["code"] == "synthetic_later_failure" &&
                  uncertain["query_worker"]["outcome"] == "synthetic_cleanup_unconfirmed",
                  "subsequent exception cannot erase prior query cleanup uncertainty");
        }
        {
            const auto allocation_root = parent / dbi::wide(new_id());
            Manager manager(allocation_root, owner.sid,
                [](const Json&, std::stop_token, const Events&) -> Json {
                    dbi::inspection::QueryResult query;
                    query.cleanup_confirmed = false;
                    // Model failure before the first event reaches Manager;
                    // no real memory exhaustion or VM creation is performed.
                    require_inspection_cleanup(query, [](const Json&) { throw std::bad_alloc(); });
                    return {{"cleaned_up", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto uncertain = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(uncertain["container_id"].is_null() && uncertain["cleanup_confirmed"] == false &&
                  uncertain["backend_allocation_failed"] == true,
                  "allocation failure before cleanup event delivery requires reconciliation without a VM");
            const auto disk = dbi::read_json(allocation_root / L"workspaces" / (dbi::wide(id) + L".json"));
            check(disk["state"] == "NeedsReconcile" && disk["backend_allocation_failed"] == true,
                  "allocation failure uncertainty survives on disk");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token stop, const Events& events) -> Json {
                    while (!stop.stop_requested()) Sleep(5);
                    events({{"phase", "inspection_cleanup_unconfirmed"}, {"query_worker",
                        {{"cleanup_confirmed", false}, {"outcome", "synthetic_sticky_uncertainty"}}}});
                    return {{"cleaned_up", true}, {"cancelled_before_create", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
            check(wait_for(manager, owner.sid, id, "NeedsReconcile")["cleanup_confirmed"] == false,
                  "manager refuses contradictory cleanup success after uncertainty");
        }
        {
            bool event_sent = false;
            dbi::inspection::QueryResult query;
            query.cleanup_confirmed = true;
            query.outcome = "synthetic_timeout";
            require_inspection_cleanup(query, [&](const Json&) { event_sent = true; });
            check(!event_sent, "failed query with confirmed child exit does not invent cleanup debt");
        }
        {
            Manager manager(parent / dbi::wide(new_id()), owner.sid,
                [](const Json&, std::stop_token, const Events& events) {
                    events({{"phase", "created"}, {"container_id", new_id()}});
                    events({{"phase", "created"}, {"container_id", new_id()}});
                    return Json{{"cleaned_up", true}};
                });
            const auto id = manager.dispatch({{"method", "start"}}, owner.sid).at("id").get<std::string>();
            const auto failed = wait_for(manager, owner.sid, id, "NeedsReconcile");
            check(failed["result"]["error"]["code"] == "container_identity_changed", "backend identity change cannot reassign workspace");
        }
        {
            const auto pipe_root = parent / dbi::wide(new_id());
            std::exception_ptr server_error;
            std::jthread server([&](std::stop_token stop) {
                try { serve_broker(pipe_root, fake_runner(active), stop,
                    [](const Json&, const Json&, std::stop_token) { return Json{{"acknowledged", false}, {"error", "fixture failure"}}; }); }
                catch (...) { server_error = std::current_exception(); }
            });
            const auto ping = call_broker(pipe_root, {{"method", "ping"}}, 5000);
            const auto cleanup_plan = call_broker(pipe_root, {{"method", "image_cleanup_plan"}, {"image_key", std::string(64, 'a')}});
            check(cleanup_plan.at("ok").get<bool>() && cleanup_plan["result"]["can_execute"] == false && active == 0,
                  "pipe cleanup inspection grants no execution and invokes no VM backend");
            check(!call_broker(pipe_root, {{"method", "image_cleanup_plan"}, {"image_key", "../bad"}}).at("ok").get<bool>(),
                  "pipe cleanup inspection rejects traversal keys");
            check(!call_broker(pipe_root, {{"method", "image_cleanup_plan"}, {"image_key", std::string(64, 'a')}, {"execute", true}}).at("ok").get<bool>(),
                  "pipe cleanup inspection rejects execution and extra fields");
            // A client of another dbictl build is refused; one of this build passes (the field is stripped).
            const auto foreign = call_broker(pipe_root, {{"method", "image_cleanup_plan"}, {"image_key", std::string(64, 'a')},
                {"client_binary", std::string(64, '0')}});
            check(!foreign.at("ok").get<bool>() && foreign["error"]["code"] == "broker_version_mismatch",
                  "a broker served a client of another build");
            const auto same_build = call_broker(pipe_root, {{"method", "image_cleanup_plan"}, {"image_key", std::string(64, 'a')},
                {"client_binary", own_binary_sha256()}});
            check(same_build.at("ok").get<bool>() && !own_binary_sha256().empty(), "a broker refused a client of its own build");
            // Retirement takes the rebuilt-entry expectation as a field (it then fails later: no such image).
            const auto retire_fields = call_broker(pipe_root, {{"method", "image_retire"}, {"image_key", std::string(64, 'a')},
                {"expect_layer", new_id()}, {"expect_rebuilt", Json::array()}});
            check(!retire_fields.at("ok").get<bool>() &&
                  retire_fields["error"]["message"].get<std::string>().find("Unexpected request field") == std::string::npos,
                  "image retirement refuses expect_rebuilt as an unknown field");
            const auto retire_extra = call_broker(pipe_root, {{"method", "image_retire"}, {"image_key", std::string(64, 'a')}, {"expect_rebuilt_ids", Json::array()}});
            check(!retire_extra.at("ok").get<bool>() &&
                  retire_extra["error"]["message"].get<std::string>().find("Unexpected request field") != std::string::npos,
                  "image retirement accepts an unknown field");
            {
                Manager isolated(parent / dbi::wide(new_id()), owner.sid, fake_runner(active));
                rejects([&] { isolated.dispatch({{"method", "image_cleanup_plan"}, {"image_key", std::string(64, 'a')}}, "S-1-5-18"); },
                    "cleanup inspection cannot select another authenticated owner");
            }
            check(ping.at("ok") && ping["result"]["owner_sid"] == owner.sid, "real named pipe authenticates current user");
            const auto first = call_broker(pipe_root, {{"method", "start"}, {"label", "창 닫아도 유지 café 😀"}});
            const auto id = first.at("result").at("id").get<std::string>();
            for (int i = 0; i < 100 && active == 0; ++i) Sleep(10);
            // Each call opens and closes a NEW pipe. There is no viewer connection
            // kept alive between these calls.
            check(active == 1, "workspace survives creator client disconnect");
            for (unsigned i = 0; i < 8; ++i) {
                const auto name = pipe_name(pipe_root, owner);
                HANDLE raw = INVALID_HANDLE_VALUE;
                for (unsigned attempt = 0; attempt < 100; ++attempt) {
                    raw = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
                    if (raw != INVALID_HANDLE_VALUE) break;
                    Sleep(10);
                }
                check(raw != INVALID_HANDLE_VALUE, "abrupt client can connect");
                CloseHandle(raw); // disconnect before sending even the length
            }
            const auto connected_again = call_broker(pipe_root, {{"method", "status"}, {"id", id}});
            check(connected_again["result"]["label"] == "창 닫아도 유지 café 😀", "real pipe preserves UTF-8 across reconnect");
            check(connected_again["result"]["state"] == "Running", "reconnected client sees same live workspace");
            bool physically_locked = false;
            try { serve_broker(dbi::fs::path(pipe_root.native() + L"."), fake_runner(active)); }
            catch (const dbi::Error& e) { physically_locked = e.code() == "store_locked"; }
            check(physically_locked, "path alias is rejected by physical store lock");
            check(active == 1, "aborted connections and alias attempt do not stop the workspace");
            const auto failed_control = call_broker(pipe_root,
                {{"method", "control"}, {"id", id}, {"action", {{"cmd", "info"}}}});
            check(failed_control["ok"] == false, "guest failure propagates through broker envelope");
            const auto action_file = pipe_root / L"test-action.json";
            dbi::write_new_json(action_file, {{"cmd", "info"}});
            std::vector<std::wstring> words{L"workspace", L"control", L"--root", pipe_root.native(),
                L"--id", dbi::wide(id), L"--action", action_file.native()};
            std::vector<wchar_t*> pointers;
            for (auto& word : words) pointers.push_back(word.data());
            check(cli(static_cast<int>(pointers.size()), pointers.data()) == 3, "guest failure propagates to CLI exit code");
            const auto denied = call_broker(pipe_root, {{"method", "stop"}, {"id", new_id()}});
            check(!denied.at("ok").get<bool>() && active == 1, "foreign ID over real IPC cannot stop owned workspace");
            check(!call_broker(pipe_root, {{"method", "shutdown"}}).at("ok").get<bool>(), "real IPC idle-shutdown guard");
            check(!call_broker(pipe_root, {{"method", "start"}, {"label", std::string(600, 'x')}}).at("ok").get<bool>(),
                  "oversized label rejected through real pipe");
            call_broker(pipe_root, {{"method", "stop"}, {"id", id}});
            Json final;
            for (int i = 0; i < 100; ++i) {
                final = call_broker(pipe_root, {{"method", "status"}, {"id", id}});
                if (final["result"]["state"] == "Stopped") break;
                Sleep(10);
            }
            check(final["result"]["state"] == "Stopped" && active == 0, "real IPC scoped stop acknowledged after completion");
            check(call_broker(pipe_root, {{"method", "shutdown"}}).at("ok").get<bool>(), "explicit idle broker shutdown");
            server.join();
            if (server_error) std::rethrow_exception(server_error);
        }
        {
            // `workspace viewer`'s broker side, with a controller standing in for the guest:
            // status + viewer_credential envelopes are unwrapped, the credential is returned
            // to the caller only, and a guest refusal becomes viewer_credential_failed.
            const auto pipe_root = parent / dbi::wide(new_id());
            std::exception_ptr server_error;
            std::atomic<int> issued{0}, released{0}, pending{2}, credential_calls{0}, console_logoffs{0}, console_logons{0};
            // How the scripted guest answers console_logon: 0 in progress once then logged on, 1 a logon timeout
            // (not safe), 2 always in progress, 3 no answer, 4 a safe ending before arming, 5 logged on with an
            // incomplete cleanup, 6 a contradictory safe ending with an incomplete cleanup, 7 logged on with an
            // armed marker left, 8 logged on from an agent that does not report the marker, 9 in progress once
            // then the broker refuses (the workspace is stopping).
            std::atomic<int> console_logon_mode{0}, stopping_calls{0};
            std::atomic<bool> malformed_pending{false}, block_credential{false}, credential_entered{false}, transport_failure{false};
            std::atomic<bool> block_claim{false}, claim_dispatched{false}, refuse_cleanup{false};
            std::atomic<bool> block_info{false}, info_entered{false}, info_released{false}, console_seen{false};
            std::jthread server([&](std::stop_token stop) {
                try { serve_broker(pipe_root, fake_runner(active), stop,
                    [&](const Json&, const Json& action, std::stop_token) {
                        if (action.value("cmd", "") == "info" && block_info) {
                            info_entered = true;
                            Sleep(300);
                            info_released = true;
                            return Json{{"acknowledged", true}, {"reply", {{"ok", true}}}};
                        }
                        if (action.value("cmd", "") == "console_logoff") {
                            // A scripted guest: call 1 logoff requested (not gone yet), then gone.
                            const int n = ++console_logoffs;
                            if (n == 1) return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"gone", false}, {"logoff_requested", true},
                                        {"session", 2}, {"task_completed", false}}}};
                            return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"gone", true}, {"session", 0}, {"task_completed", false}}}};
                        }
                        if (action.value("cmd", "") == "viewer_logoff") {
                            // A scripted guest: call 1 still logging off, call 2 gone, call 3 nothing to
                            // do, call 4 refused by the broker side, call 5 a guest-side failure, then gone.
                            const int n = ++released;
                            if (n == 1) return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"in_progress", true}, {"gone", false},
                                        {"logged_off", 0}, {"sessions", Json::array()}, {"waited_ms", 0}, {"task_completed", false}}}};
                            if (n == 2) return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"in_progress", false}, {"gone", true}, {"logged_off", 1},
                                        {"sessions", Json::array({{{"id", 2}, {"state", 4}, {"viewer", true}, {"logoff_error", 0}}})},
                                        {"waited_ms", 1200}, {"task_completed", false}}}};
                            if (n == 4) return Json{{"acknowledged", false}, {"error", "fixture refusal"}};
                            if (n == 5) return Json{{"acknowledged", true}, {"reply", {{"ok", false}, {"error", "viewer_session_enumerate"}, {"win32", 5},
                                        {"task_completed", false}}}};
                            if (n == 8) return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"gone", "yes"}, {"error", {{"odd", 1}}},
                                        {"task_completed", false}}}};
                            return Json{{"acknowledged", true}, {"reply", {{"ok", true}, {"in_progress", false}, {"gone", true}, {"logged_off", 0},
                                        {"sessions", Json::array()}, {"waited_ms", 0}, {"task_completed", false}}}};
                        }
                        if (action.value("cmd", "") == "console_logon") {
                            // A scripted guest (D-20261105-03 (b)), answered the way the real controller does
                            // (workspace_control.cpp): acknowledged only for exit 0 without an error, the reply always.
                            const auto real = [](int code, Json reply) {
                                const bool ok = code == 0 && !reply.contains("error") && reply.value("ok", true);
                                return Json{{"acknowledged", ok}, {"helper_exit_code", code}, {"reply", std::move(reply)}};
                            };
                            const int n = ++console_logons;
                            const int mode = console_logon_mode.load();
                            if (mode == 1) return real(3, {{"ok", false}, {"in_progress", false}, {"logged_on", false}, {"issued", true},
                                        {"released_safe", false}, {"error", "console_logon_logon_timeout"}, {"win32", WAIT_TIMEOUT}, {"task_completed", false}});
                            if (mode == 2) return real(0, {{"ok", true}, {"in_progress", true}, {"logged_on", false}, {"task_completed", false}});
                            if (mode == 3) return Json{{"acknowledged", false}, {"helper_exit_code", 1}, {"reply", {{"error", "connect failed"}}}};
                            if (mode == 4) return real(3, {{"ok", false}, {"in_progress", false}, {"logged_on", false}, {"issued", false},
                                        {"released_safe", true}, {"armed_marker_present", false}, {"error", "console_logon_read_winlogon"},
                                        {"win32", ERROR_INVALID_DATA}, {"task_completed", false}});
                            if (mode == 5) return real(3, {{"ok", false}, {"in_progress", false}, {"logged_on", true}, {"issued", true},
                                        {"cleanup_incomplete", true}, {"error", "console_logon_cleanup_incomplete"}, {"win32", 5}, {"task_completed", false}});
                            if (mode == 6) return real(3, {{"ok", false}, {"in_progress", false}, {"logged_on", false}, {"issued", false},
                                        {"released_safe", true}, {"armed_marker_present", false}, {"cleanup_incomplete", true},
                                        {"error", "console_logon_read_winlogon"}, {"win32", ERROR_INVALID_DATA}, {"task_completed", false}});
                            if (mode == 7) return real(3, {{"ok", false}, {"in_progress", false}, {"logged_on", true}, {"issued", true},
                                        {"released_safe", false}, {"armed_marker_present", true}, {"task_completed", false}});
                            if (mode == 8) return real(0, {{"ok", true}, {"in_progress", false}, {"logged_on", true}, {"session", 1}, {"task_completed", false}});
                            if (mode == 9) {
                                // As the real agent answers mid-logon: the marker is there while the logon runs.
                                if (++stopping_calls == 1) return real(0, {{"ok", true}, {"in_progress", true}, {"logged_on", false},
                                                                          {"armed_marker_present", true}, {"task_completed", false}});
                                throw dbi::Error("workspace_stopping", "fixture: the workspace is stopping");
                            }
                            if (n == 1) return real(0, {{"ok", true}, {"in_progress", true}, {"logged_on", false}, {"task_completed", false}});
                            return real(0, {{"ok", true}, {"in_progress", false}, {"logged_on", true}, {"session", 1}, {"waited_ms", 900},
                                            {"released_safe", false}, {"armed_marker_present", false}, {"task_completed", false}});
                        }
                        if (action.value("cmd", "") != "viewer_credential")
                            return Json{{"acknowledged", false}, {"error", "fixture failure"}};
                        // A console request is answered apart from the counters below.
                        if (action.value("account", "") == "console") {
                            console_seen = true;
                            return Json{{"acknowledged", true}, {"helper_exit_code", 3}, {"reply", {{"ok", false}, {"error", "fixture_console"}, {"win32", 50}}}};
                        }
                        ++credential_calls;
                        if (block_credential) {
                            credential_entered = true;
                            Sleep(400);
                            return Json{{"acknowledged", false}, {"helper_exit_code", 3}, {"reply", {{"ok", false},
                                {"error", "viewer_initialization_pending"}, {"win32", ERROR_IO_PENDING}}}};
                        }
                        if (transport_failure) return Json{{"acknowledged", false}, {"helper_exit_code", 1}, {"reply", {{"ok", false},
                            {"error", "viewer_initialization_pending"}, {"win32", ERROR_IO_PENDING}}}};
                        if (malformed_pending) return Json{{"acknowledged", false}, {"helper_exit_code", 3}, {"reply", {{"ok", false},
                            {"error", "viewer_initialization_pending"}, {"win32", "997"}}}};
                        if (pending > 0 && pending.fetch_sub(1) > 0) return Json{{"acknowledged", false}, {"helper_exit_code", 3}, {"reply", {{"ok", false},
                            {"error", "viewer_initialization_pending"}, {"win32", ERROR_IO_PENDING}}}};
                        if (++issued > 1) return Json{{"acknowledged", false}, {"helper_exit_code", 3}, {"reply", {{"ok", false}, {"error", "viewer_not_enabled"}, {"win32", 50}}}};
                        return Json{{"acknowledged", true}, {"helper_exit_code", 0}, {"reply", {{"ok", true}, {"account", "DbiViewer"},
                                    {"password", "abcdefghijklmnopqrstuvwx!Aa1"}, {"created", true}, {"task_completed", false}}}};
                    }, [&](const Json& request, const Json&) {
                        if (request.value("method", "") != "viewer_session") return;
                        if (request["active"] == true && block_claim) { claim_dispatched = true; Sleep(400); }
                        if (request["active"] == false && refuse_cleanup)
                            throw dbi::Error("fixture_release_refusal", "The fixture refuses the release confirmation");
                    }); }
                catch (...) { server_error = std::current_exception(); }
            });
            const auto started = call_broker(pipe_root, {{"method", "start"}, {"viewer", true}});
            const auto id = started.at("result").at("id").get<std::string>();
            for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["state"] != "Running"; ++i) Sleep(10);
            check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer"] == true, "viewer flag reaches the record over IPC");
            {
                const auto request = viewer_request(pipe_root, id);
                check(valid_id(request.container_id) && request.account == "DbiViewer" && request.account_created &&
                      request.password == L"abcdefghijklmnopqrstuvwx!Aa1", "viewer_request unwraps status and the credential reply");
                check(credential_calls == 3 && issued == 1 && pending == 0,
                      "typed preparation pending is retried; the credential is issued only once");
                check(viewer_fragment(request.container_id, dbi::wide(request.account), request.password).find(L"<AccountPassword>abcdefghijklmnopqrstuvwx!Aa1</AccountPassword>") != std::wstring::npos,
                      "the credential builds a valid client fragment");
                release_viewer_session(pipe_root, id, request.claim_id);
            }
            bool refused = false;
            try { (void)viewer_request(pipe_root, id); }
            catch (const dbi::Error& e) { refused = e.code() == "viewer_credential_failed" && std::string(e.what()).find("viewer_not_enabled") != std::string::npos; }
            check(refused, "a guest refusal is reported with its error, not as a credential");
            check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                  "a failed credential step gives the viewer slot back");
            {
                // The viewer publishes its endpoint in before_credential: it runs with the
                // container after the claim, and a throw from it releases the claim before
                // any credential is requested.
                const auto calls_before_hook = credential_calls.load();
                std::string seen;
                bool hook_refused{}, hook_saw_claim{};
                try {
                    (void)viewer_request(pipe_root, id, 120000, [&](const std::string& container) {
                        seen = container;
                        hook_saw_claim = call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_object();
                        throw dbi::Error("fixture_endpoint_refusal", "The fixture refuses to publish");
                    });
                } catch (const dbi::Error& error) { hook_refused = error.code() == "fixture_endpoint_refusal"; }
                check(hook_refused && hook_saw_claim && valid_id(seen) && credential_calls == calls_before_hook &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                      "before_credential runs after the claim; its failure gives the slot back before any credential request");
            }
            {
                bool console_refused{};
                try { (void)viewer_request(pipe_root, id, 120000, {}, true); }
                catch (const dbi::Error& error) {
                    console_refused = error.code() == "viewer_credential_failed" && std::string(error.what()).find("fixture_console") != std::string::npos;
                }
                check(console_refused && console_seen &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                      "a console viewer request names the console account in the guest action; its refusal returns the slot");
            }
            pending = 100;
            const auto preparation_start = GetTickCount64();
            bool timed_out{};
            try { (void)viewer_request(pipe_root, id, 100); }
            catch (const dbi::Error& error) { timed_out = error.code() == "viewer_initialization_timeout"; }
            pending = 0;
            check(timed_out && issued == 2 && GetTickCount64() - preparation_start < 3000 &&
                  call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                  "pending preparation expires without credentials and returns the viewer slot");
            malformed_pending = true;
            const auto calls_before = credential_calls.load();
            refused = false;
            try { (void)viewer_request(pipe_root, id); }
            catch (const dbi::Error& error) { refused = error.code() == "viewer_credential_failed"; }
            malformed_pending = false;
            check(refused && credential_calls == calls_before + 1 && issued == 2,
                  "a string pending code is rejected immediately instead of retried");
            transport_failure = true;
            const auto before_transport = credential_calls.load();
            refused = false;
            try { (void)viewer_request(pipe_root, id); }
            catch (const dbi::Error& error) { refused = error.code() == "viewer_credential_failed"; }
            transport_failure = false;
            check(refused && credential_calls == before_transport + 1 && issued == 2,
                  "helper transport failure1 is not accepted as the guest's pending exit3");
            block_info = true;
            info_entered = false;
            std::exception_ptr blocker_error;
            std::jthread blocker([&] {
                try { (void)call_broker(pipe_root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", "info"}}}}); }
                catch (...) { blocker_error = std::current_exception(); }
            });
            const auto wait_until = GetTickCount64() + 2000;
            while (!info_entered && GetTickCount64() < wait_until) Sleep(1);
            const auto before_status = GetTickCount64();
            const auto calls_before_status = credential_calls.load();
            bool status_timed_out{};
            try { (void)viewer_request(pipe_root, id, 80); }
            catch (const dbi::Error& error) {
                status_timed_out = error.code() == "broker_busy" || error.code() == "ipc_timeout" ||
                                   error.code() == "viewer_initialization_timeout";
            }
            const auto status_elapsed = GetTickCount64() - before_status;
            const bool returned_before_release = !info_released;
            blocker.join();
            block_info = false;
            if (blocker_error) std::rethrow_exception(blocker_error);
            check(info_entered && returned_before_release && status_timed_out && status_elapsed >= 50 && status_elapsed < 300 &&
                  credential_calls == calls_before_status &&
                  call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                  "entry deadline covers blocked status lookup before claim or credential request");
            block_credential = true;
            bool credential_timed_out{};
            const auto before_credential = GetTickCount64();
            try { (void)viewer_request(pipe_root, id, 100); }
            catch (const dbi::Error& error) { credential_timed_out = error.code() == "ipc_timeout"; }
            block_credential = false;
            check(credential_timed_out && credential_entered && issued == 2 &&
                  GetTickCount64() - before_credential < 3000 &&
                  call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                  "credential timeout while broker is occupied does not strand the acquired claim");
            block_claim = true;
            bool claim_timed_out{};
            try { (void)viewer_request(pipe_root, id, 100); }
            catch (const dbi::Error& error) { claim_timed_out = error.code() == "ipc_timeout"; }
            block_claim = false;
            check(claim_timed_out && claim_dispatched && issued == 2 &&
                  call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                  "claim acquired before a delayed response is released after the real IPC deadline expires");
            malformed_pending = true;
            refuse_cleanup = true;
            bool cleanup_unknown{};
            try { (void)viewer_request(pipe_root, id); }
            catch (const dbi::Error& error) { cleanup_unknown = error.code() == "viewer_cleanup_unconfirmed"; }
            refuse_cleanup = false;
            malformed_pending = false;
            check(cleanup_unknown && issued == 2,
                  "an unconfirmed cleanup is reported instead of claiming the slot was released");
            check(!release_viewer_session(parent / dbi::wide(new_id()), id, new_id(), 50),
                  "an unavailable broker cannot confirm release");
            {
                const auto held = new_id(), other = new_id();
                claim_viewer_session(pipe_root, id, 10000, held);
                release_viewer_session(pipe_root, id, other);
                check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == held,
                      "compensation for another request cannot release the current claim");
                bool busy{}, hook_ran{};
                try { (void)viewer_request(pipe_root, id, 120000, [&](const std::string&) { hook_ran = true; }); }
                catch (const dbi::Error& error) { busy = error.code() == "viewer_busy"; }
                check(busy && !hook_ran && call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == held,
                      "a concurrent request for the same workspace preserves its existing claim and publishes nothing");
                const auto refused_token = call_broker(pipe_root, {{"method", "control"}, {"id", id}, {"claim_id", other},
                    {"action", {{"cmd", "viewer_credential"}}}});
                check(!refused_token.value("ok", true) && refused_token["error"]["code"] == "viewer_claim_lost" &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == held,
                      "credential request needs its own current claim and cannot revoke another token");
                const auto replay = call_without_receipt(pipe_root,
                    {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", held}}, true);
                check(replay.value("ok", false) &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == held,
                      "lost receipt on an existing token does not roll back its earlier committed claim");
                release_viewer_session(pipe_root, id, held);
                for (const bool receipt_timeout : {false, true}) {
                    const auto claim = new_id();
                    const auto acquired = call_without_receipt(pipe_root,
                        {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", claim}}, receipt_timeout);
                    check(acquired.value("ok", false) && acquired["result"]["viewer_session"]["claim_id"] == claim,
                          "the lost-receipt fixture first acquires a real broker claim");
                    check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == claim,
                          "an unknown receipt outcome cannot revoke a potentially consumed claim");
                    check(release_viewer_session(pipe_root, id, claim), "explicit scoped compensation releases the abandoned claim");
                }
                const auto late_claim = new_id();
                const auto late = call_without_receipt(pipe_root,
                    {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", late_claim}}, true, true);
                check(late.value("ok", false) &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == late_claim,
                      "a late ACK cannot cause the issued claim to be revoked");
                release_viewer_session(pipe_root, id, late_claim);
                claim_viewer_session(pipe_root, id, 10000, other);
                release_viewer_session(pipe_root, id, held);
                check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"]["claim_id"] == other,
                      "late compensation cannot clear a subsequent claim");
                release_viewer_session(pipe_root, id, other);
            }
            rejects([&] { (void)viewer_request(pipe_root, new_id()); }, "viewer_request needs a known workspace");
            {
                // The viewer's session release repeats the guest request until the session is gone.
                const auto release = viewer_release(pipe_root, id, false);
                const auto& logoff = release.at("session_logoff");
                check(release.value("session_released", false) && logoff.value("requested", false) && logoff.value("attempts", 0) == 2 &&
                      logoff.value("acknowledged", false) && logoff.value("gone", false) && logoff.value("logged_off", 0) == 1 &&
                      logoff.at("sessions").size() == 1 && logoff.at("sessions").at(0).at("id") == 2 && released == 2,
                      "viewer_release repeats viewer_logoff until the guest reports the session gone");
                const auto third = viewer_logoff(pipe_root, id);
                check(third.value("ok", false) && third.value("gone", false) && third.value("logged_off", 1) == 0 && released == 3,
                      "a release with no viewer session is reported as already gone");
                const auto denied = viewer_logoff(pipe_root, id);
                check(!denied.value("ok", true) && !denied.value("acknowledged", true) && denied.contains("error") &&
                      denied.dump().find("fixture refusal") != std::string::npos,
                      "a broker-side refusal becomes ok=false with its error");
                const auto failed = viewer_release(pipe_root, id, false);
                check(!failed.value("session_released", true) && failed.at("session_logoff").value("attempts", 0) == 1 &&
                      failed.at("session_logoff").value("error", "") == "viewer_session_enumerate" && failed.at("session_logoff").value("win32", 0) == 5 &&
                      released == 5, "a guest-side failure stops the release and keeps its error and win32 code");
                const auto kept = viewer_release(pipe_root, id, true);
                check(!kept.value("session_released", true) && kept.at("session_logoff").value("requested", true) == false && released == 5,
                      "--keep-session makes no guest request");
                check(viewer_exit_code({{"ok", true}, {"session_released", true}, {"session_logoff", {{"requested", true}}}}) == 0 &&
                      viewer_exit_code({{"ok", true}, {"session_released", false}, {"session_logoff", {{"requested", false}}}}) == 0 &&
                      viewer_exit_code({{"ok", true}, {"session_released", false}, {"session_logoff", {{"requested", true}, {"error", "x"}}}}) == 4 &&
                      viewer_exit_code({{"ok", false}, {"error", "credential_audit_risk"}}) == 3 &&
                      viewer_exit_code({{"ok", true}, {"session", "console"}, {"session_logoff", {{"requested", false}}},
                                        {"viewer_session_kept", true}}) == 0 &&
                      viewer_exit_code({{"ok", true}, {"session", "console"}, {"session_logoff", {{"requested", false}}},
                                        {"console_detach_incomplete", true}}) == 4,
                      "viewer exit code: 0 released or kept, 4 not released or console detach unconfirmed, 3 client failure");
                check(viewer_exit_code({{"ok", true}, {"session", "console"}, {"hidden", true}, {"viewer_session_kept", true},
                                        {"hidden_logon_incomplete", true}}) == 4,
                      "a hidden logon that did not complete is exit 4, not success");
                // Hidden logon readiness: the agent left its earlier session for one with a running shell.
                const Json ready_reply{{"ok", true}, {"session", 2}, {"input_desktop", true}, {"shell_running", true}};
                check(shell_ready(ready_reply, Json(1)), "shell running in a session the agent moved to is ready");
                check(!shell_ready(ready_reply, Json()), "without a known baseline session nothing is ready");
                check(shell_ready({{"ok", true}, {"session", 2}, {"input_desktop", false}, {"shell_running", true}}, Json(1)),
                      "an RDP-connected session whose input desktop is still Winlogon counts once its shell runs");
                check(!shell_ready(ready_reply, Json(2)), "the agent still in its baseline session is not this logon");
                // --resolution takeover readiness: same session, remote now, and new against the baseline.
                const Json console_base{{"session", 2}, {"remote", false}, {"epoch", 1048600}, {"pid", 4544}};
                const Json loose_base{{"session", 2}, {"remote", true}, {"epoch", 1048600}, {"pid", 4544}};
                const auto takeover_reply = [](Json remote, Json epoch, Json session, Json pid = 4544u) {
                    return Json{{"ok", true}, {"session", session}, {"current_display_epoch", epoch}, {"pid", pid},
                                {"session_observation", {{"remote_session_metric", remote}}}};
                };
                check(!takeover_ready(takeover_reply(true, 1048601u, 2, 6120u), loose_base) &&
                      !takeover_ready(takeover_reply(true, 1048601u, 2, Json()), loose_base),
                      "an epoch from a restarted (or unknown) agent is not a takeover of an already remote session");
                check(takeover_ready(takeover_reply(true, 1048600u, 2), console_base),
                      "a console session that turned remote is taken over");
                check(!takeover_ready(takeover_reply(false, 1048601u, 2), console_base),
                      "still on the console is not taken over");
                check(!takeover_ready(takeover_reply(true, 1048600u, 2), loose_base) &&
                      takeover_ready(takeover_reply(true, 1048601u, 2), loose_base),
                      "a session already remote counts only once its display epoch moves");
                check(!takeover_ready(takeover_reply(true, 1048601u, 3), console_base) &&
                      !takeover_ready(takeover_reply("true", 1048601u, 2), console_base) &&
                      !takeover_ready(takeover_reply(true, "1048601", 2), loose_base) &&
                      !takeover_ready(takeover_reply(true, 1048601u, "2"), console_base) &&
                      !takeover_ready(takeover_reply(true, 1048601u, 2), Json(2)) &&
                      !takeover_ready({{"ok", false}, {"session", 2}, {"session_observation", {{"remote_session_metric", true}}}}, console_base),
                      "another session, non-boolean remote, non-integer epoch or session, a bare baseline or ok=false are not ready");
                check(viewer_exit_code({{"ok", true}, {"session", "console"}, {"hidden", true},
                                        {"logon", {{"ready", true}, {"resolution_ended", "client_exited"}}}}) == 4 &&
                      viewer_exit_code({{"ok", true}, {"session", "console"}, {"hidden", true},
                                        {"client_end", "terminated_with_workspace"}, {"logon", {{"ready", true}}}}) == 0,
                      "a resolution session that ended while the VM runs is exit 4; one ended with the VM is 0");
                check(!shell_ready({{"ok", true}, {"session", 2}, {"input_desktop", true}, {"shell_running", "true"}}, Json(1)) &&
                      !shell_ready({{"ok", true}, {"session", 2}, {"input_desktop", true}, {"shell_running", false}}, Json(1)) &&
                      !shell_ready({{"ok", false}, {"session", 2}, {"input_desktop", true}, {"shell_running", true}}, Json(1)) &&
                      !shell_ready({{"ok", true}, {"session", "2"}, {"input_desktop", true}, {"shell_running", true}}, Json(1)),
                      "only boolean true flags, ok and a numeric session count as ready");
                // The close path answers exactly one new confirmation owned by the window it closed.
                check(pick_confirmation({{true, true, true, false, false}, {true, true, false, true, false}}) == 1,
                      "a new #32770 owned by the closed main window is the confirmation");
                check(pick_confirmation({{true, true, true, false, true}, {true, true, false, false, true}}) == 1,
                      "a new unowned #32770 titled like the closed window is the confirmation (WindowsSandboxClient)");
                check(pick_confirmation({{true, true, true, false, false}}) == -1, "the main window itself is never pressed");
                check(pick_confirmation({{true, true, true, true, true}}) == -1, "a prompt that was already there is never pressed");
                check(pick_confirmation({{true, true, false, false, false}}) == -1,
                      "a new dialog neither owned by nor titled like the closed window is left alone");
                check(pick_confirmation({{false, true, false, true, true}}) == -1 && pick_confirmation({{true, false, false, true, true}}) == -1,
                      "hidden or non-dialog windows are left alone");
                check(pick_confirmation({{true, true, false, true, false}, {true, true, false, false, true}}) == -1,
                      "two candidates: nothing is pressed");
                const auto unknown = viewer_logoff(pipe_root, new_id());
                check(!unknown.value("ok", true) && !unknown.value("acknowledged", true) && unknown.contains("error"),
                      "viewer_logoff on an unknown workspace is a refusal, not an exception");
            }
            // The CLI never issues the credential through `control`.
            const auto action_path = parent / (dbi::wide(new_id()) + L".json");
            dbi::write_new_json(action_path, {{"cmd", "viewer_credential"}});
            {
                std::vector<std::wstring> args{L"workspace", L"control", L"--root", pipe_root.native(), L"--id", dbi::wide(id), L"--action", action_path.native()};
                std::vector<wchar_t*> pointers;
                for (auto& a : args) pointers.push_back(a.data());
                bool cli_refused = false;
                try { (void)cli(static_cast<int>(pointers.size()), pointers.data()); }
                catch (const dbi::Error& e) { cli_refused = e.code() == "invalid_arguments" && std::string(e.what()).find("viewer_credential") != std::string::npos; }
                check(cli_refused && issued == 2, "control --action cannot issue the viewer credential (refused before the broker)");
            }
            {
                // One viewer session per host (I-55): a second viewer workspace cannot claim the
                // slot while the first holds it; a logoff reporting the session gone frees it.
                const auto second = call_broker(pipe_root, {{"method", "start"}, {"viewer", true}})["result"]["id"].get<std::string>();
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", second}})["result"]["state"] != "Running"; ++i) Sleep(10);
                const auto claimed = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}});
                check(claimed.value("ok", false) && claimed["result"]["viewer_session"].is_object(), "the first workspace claims the host viewer slot");
                const auto busy = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", true}});
                check(!busy.value("ok", true) && busy["error"]["code"] == "viewer_busy", "a second workspace is refused while the slot is held");
                {
                    // Lab experiment (D-20261105-03): an explicit second_desktop claim skips the one-per-host rule,
                    // is recorded on the claim and releases like any other; it is valid only on an active claim.
                    const auto shared = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", true},
                                                                {"second_desktop", true}});
                    check(shared.value("ok", false) && shared["result"]["viewer_session"].value("second_desktop", false) == true,
                          "an explicit second_desktop claim is accepted while another workspace holds the slot");
                    const auto& went_past = shared["result"]["viewer_session"]["bypassed"];
                    check(went_past.is_array() && went_past.size() == 1 && went_past[0] == id,
                          "the second_desktop claim records the workspace whose desktop it went past");
                    const auto refused_first = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true},
                                                                       {"claim_id", new_id()}});
                    check(!refused_first.value("ok", true) && refused_first["error"]["code"] == "viewer_busy",
                          "another claim of the first workspace is still refused for its own held claim");
                    check(call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", false}}).value("ok", false) &&
                          call_broker(pipe_root, {{"method", "status"}, {"id", second}})["result"]["viewer_session"].is_null(),
                          "the second_desktop claim releases like any other");
                    const auto inactive = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", false},
                                                                  {"second_desktop", true}});
                    const auto typed = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", true},
                                                               {"second_desktop", "yes"}});
                    check(!inactive.value("ok", true) && inactive["error"]["code"] == "invalid_request" &&
                          !typed.value("ok", true) && typed["error"]["code"] == "invalid_request",
                          "second_desktop is a boolean on an active claim only");
                    check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_object(),
                          "the first workspace keeps its claim throughout");
                }
                bool busy_thrown = false;
                const auto issued_before = issued.load();
                try { (void)viewer_request(pipe_root, second); }
                catch (const dbi::Error& e) { busy_thrown = e.code() == "viewer_busy"; }
                check(busy_thrown && issued == issued_before, "viewer_request refuses with viewer_busy before asking the guest for a credential");
                check(call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}}).value("ok", false),
                      "re-claiming the slot for the same workspace is allowed");
                const auto freed = viewer_logoff(pipe_root, id);
                check(freed.value("gone", false) &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                      "a logoff that reports the session gone releases the claim");
                check(call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", true}}).value("ok", false),
                      "the second workspace can claim once the first released");
                {
                    // The host-wide slot: a named mutex exists while a claim is held and is gone after the release.
                    HANDLE seen = OpenMutexW(SYNCHRONIZE, FALSE, dbi::workspace::kViewerSlotMutex);
                    check(seen != nullptr, "a claim publishes the host-wide viewer slot mutex");
                    if (seen) CloseHandle(seen);
                }
                check(!call_broker(pipe_root, {{"method", "viewer_session"}, {"id", second}, {"active", false}})["result"]["viewer_session"].is_object(),
                      "an explicit release clears the claim");
                {
                    HANDLE seen = OpenMutexW(SYNCHRONIZE, FALSE, dbi::workspace::kViewerSlotMutex);
                    check(seen == nullptr && GetLastError() == ERROR_FILE_NOT_FOUND, "the release closes the host-wide viewer slot mutex");
                    if (seen) CloseHandle(seen);
                }
                check(!call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}}).value("ok", true), "viewer_session needs active");
                check(!call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", "true"}, {"claim_id", new_id()}}).value("ok", true),
                      "a malformed claim gets the broker refusal without client-side JSON conversion failure");
                call_broker(pipe_root, {{"method", "stop"}, {"id", second}});
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", second}})["result"]["state"] != "Stopped"; ++i) Sleep(10);
            }
            {
                // viewer_logoff is an ordinary control action: the CLI may release a session explicitly.
                const auto logoff_path = parent / (dbi::wide(new_id()) + L".json");
                dbi::write_new_json(logoff_path, {{"cmd", "viewer_logoff"}});
                std::vector<std::wstring> args{L"workspace", L"control", L"--root", pipe_root.native(), L"--id", dbi::wide(id), L"--action", logoff_path.native()};
                std::vector<wchar_t*> pointers;
                for (auto& a : args) pointers.push_back(a.data());
                check(cli(static_cast<int>(pointers.size()), pointers.data()) == 0 && released == 7,
                      "control --action viewer_logoff reaches the guest");
            }
            {
                // Untrusted guest fields: a non-boolean gone and an object error neither free the
                // claim nor throw out of viewer_release.
                check(call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}}).value("ok", false), "claim again");
                const auto odd = viewer_release(pipe_root, id, false, 100);
                check(!odd.value("session_released", true) && released == 8 &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_object(),
                      "a non-boolean gone from the guest does not count as released");
                check(call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", false}}).value("ok", false), "release claim");
            }
            {
                // A workspace started without --viewer is refused before any guest round trip.
                const auto plain = call_broker(pipe_root, {{"method", "start"}})["result"]["id"].get<std::string>();
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", plain}})["result"]["state"] != "Running"; ++i) Sleep(10);
                bool not_requested = false;
                try { (void)viewer_request(pipe_root, plain); }
                catch (const dbi::Error& e) { not_requested = e.code() == "viewer_not_requested"; }
                check(not_requested && issued == 2, "viewer_request refuses a plain workspace without asking the guest");
                call_broker(pipe_root, {{"method", "stop"}, {"id", plain}});
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", plain}})["result"]["state"] != "Stopped"; ++i) Sleep(10);
            }
            {
                // Console viewer close (D-20261029-01): the claim is kept for the rest of the
                // workspace's life - taken over by its own next viewer, back to kept on any
                // release - and other workspaces stay refused (I-55).
                const auto consoled = call_broker(pipe_root, {{"method", "start"}, {"viewer", true}})["result"]["id"].get<std::string>();
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", consoled}})["result"]["state"] != "Running"; ++i) Sleep(10);
                const auto state = [&] { return call_broker(pipe_root, {{"method", "status"}, {"id", consoled}})["result"]["viewer_session"]; };
                const auto first = new_id(), next = new_id(), stray = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, first);
                check(!keep_viewer_session(pipe_root, consoled, stray), "only the holding request can mark its claim kept");
                check(keep_viewer_session(pipe_root, consoled, first), "a console viewer's claim is kept after its window closes");
                const auto kept_state = state();
                check(kept_state.is_object() && kept_state.value("kept", false) && kept_state.value("console", false) &&
                      kept_state.value("claim_id", "") == first, "a kept console claim stays on the workspace record");
                const auto bad_kept = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", consoled}, {"active", true},
                                                              {"claim_id", next}, {"kept", true}});
                check(!bad_kept.value("ok", true) && bad_kept["error"]["code"] == "invalid_request", "kept is refused on a claim request");
                const auto other_try = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", new_id()}});
                check(!other_try.value("ok", true) && other_try["error"]["code"] == "viewer_busy" &&
                      other_try["error"].value("message", "").find("console") != std::string::npos,
                      "another workspace is refused while a console session is kept");
                claim_viewer_session(pipe_root, consoled, 10000, next);
                const auto taken = state();
                check(taken.is_object() && taken.value("claim_id", "") == next && !taken.value("kept", false) && taken.value("console", false),
                      "the same workspace's next viewer takes a kept claim over");
                release_viewer_session(pipe_root, consoled, next);  // e.g. that viewer's credential failed
                const auto back = state();
                check(back.is_object() && back.value("kept", false) && back.value("console", false) && back.value("claim_id", "") == next,
                      "a release after a takeover returns the console claim to kept, not away");
                // A separate-session viewer after the console one: its logoff's "gone" says nothing
                // about the console session, so the claim stays with that request, which hands it
                // back to kept with its own release.
                const auto separate = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, separate);
                const auto gone = viewer_logoff(pipe_root, consoled);
                const auto after_gone = state();
                check(gone.value("gone", false) && after_gone.is_object() && !after_gone.value("kept", false) &&
                      after_gone.value("console", false) && after_gone.value("claim_id", "") == separate,
                      "a logoff 'gone' leaves a console claim with the request holding it");
                check(release_viewer_session(pipe_root, consoled, separate) && state().value("kept", false),
                      "that request's own release returns the console claim to kept");
                // The guest reports no console session left: the holding claim may release it.
                const auto last = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, last);
                const auto stray_gone = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", consoled}, {"active", false},
                                                                {"claim_id", new_id()}, {"console_gone", true}});
                check(stray_gone.value("ok", false) && state().is_object(), "console_gone from another request releases nothing");
                const auto gone_release = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", consoled}, {"active", false},
                                                                  {"claim_id", last}, {"console_gone", true}});
                check(gone_release.value("ok", false) && state().is_null(), "console_gone from the holding claim releases a console claim");
                // A kept session the guest put on its console terminal (D-20261029-03): recorded as
                // attached, and it still holds the host slot - another workspace's first logon stalled
                // with one attached (I-99).
                const auto attached_claim = new_id(), other_claim = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, attached_claim);
                const auto bad_attached = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", consoled}, {"active", false},
                                                                  {"claim_id", attached_claim}, {"attached", true}});
                check(!bad_attached.value("ok", true) && bad_attached["error"]["code"] == "invalid_request",
                      "attached is refused without kept");
                // The slot is a named mutex owned by the broker's thread (recursive there): probe it from
                // this thread to see whether the broker really holds it.
                const auto slot_free = [] {
                    HANDLE slot = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, kViewerSlotMutex);
                    if (!slot) return true;
                    const DWORD waited = WaitForSingleObject(slot, 0);
                    if (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED) ReleaseMutex(slot);
                    CloseHandle(slot);
                    return waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
                };
                check(!slot_free(), "a held console claim holds the host slot");
                check(keep_viewer_session(pipe_root, consoled, attached_claim, 10000, true), "an attached console claim is kept");
                const auto attached_state = state();
                check(attached_state.is_object() && attached_state.value("kept", false) && attached_state.value("attached", false),
                      "the kept claim records that its session is on the console terminal");
                check(!slot_free(), "a kept attached claim keeps the host slot (I-99)");
                const auto other_refused = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", other_claim}});
                check(!other_refused.value("ok", true) && other_refused["error"]["code"] == "viewer_busy",
                      "another workspace is refused while a console claim is kept, attached or not");
                const auto retaken = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, retaken);
                const auto retaken_state = state();
                check(retaken_state.is_object() && retaken_state.value("claim_id", "") == retaken && retaken_state.value("console", false) &&
                      !retaken_state.value("attached", false), "the workspace's next viewer takes the attached claim over");
                check(!slot_free(), "a takeover holds the host slot");
                release_viewer_session(pipe_root, consoled, retaken);  // that viewer never started a client
                const auto restored = state();
                check(restored.is_object() && restored.value("kept", false) && restored.value("attached", false),
                      "a takeover that ended before any client leaves the session recorded as attached");
                const auto retaken_again = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, retaken_again);
                check(keep_viewer_session(pipe_root, consoled, retaken_again) && !state().value("attached", true),
                      "kept again without attached, and recorded so");
                const auto blocked = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", true}, {"claim_id", new_id()}});
                check(!blocked.value("ok", true) && blocked["error"]["code"] == "viewer_busy",
                      "a kept console claim that is not attached still refuses other workspaces");
                // The desktop handed over (D-20261104-04): console_logoff while a viewer request holds the claim is
                // refused before the guest is asked; on a kept claim the guest's "gone" ends the claim and frees
                // the host slot, and a "not gone yet" answer leaves it.
                const auto logoff = [&] { return call_broker(pipe_root, {{"method", "control"}, {"id", consoled}, {"action", {{"cmd", "console_logoff"}}}}); };
                const auto viewing = new_id();
                claim_viewer_session(pipe_root, consoled, 10000, viewing);
                const auto busy_logoff = logoff();
                check(!busy_logoff.value("ok", true) && busy_logoff["error"]["code"] == "viewer_busy" && console_logoffs == 0,
                      "console_logoff is refused while a viewer window holds the desktop, without asking the guest");
                check(keep_viewer_session(pipe_root, consoled, viewing), "that viewer's claim is kept again");
                const auto requested = logoff();
                check(requested.value("ok", false) && console_logoffs == 1 && !requested["result"].contains("desktop_released") &&
                      state().is_object() && state().value("kept", false) && !slot_free(),
                      "a logoff not finished yet keeps the claim and the host slot");
                const auto ended = logoff();
                check(ended.value("ok", false) && ended["result"].value("desktop_released", false) && state().is_null() && slot_free(),
                      "the guest's gone ends the console claim and frees the host slot");
                const auto again = logoff();
                check(again.value("ok", false) && !again["result"].contains("desktop_released") && state().is_null(),
                      "gone again with nothing held releases nothing");
                const auto separate_claim = new_id();  // a separate-session viewer: not a console claim
                claim_viewer_session(pipe_root, consoled, 10000, separate_claim);
                const auto separate_refused = logoff();
                check(!separate_refused.value("ok", true) && separate_refused["error"]["code"] == "viewer_busy" && console_logoffs == 3,
                      "console_logoff is refused while any viewer request holds a claim, without asking the guest");
                release_viewer_session(pipe_root, consoled, separate_claim);
                const auto other_takes = new_id();
                claim_viewer_session(pipe_root, id, 10000, other_takes);
                check(call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_object(),
                      "another workspace can take the desktop after the hand-over");
                release_viewer_session(pipe_root, id, other_takes);
                call_broker(pipe_root, {{"method", "stop"}, {"id", consoled}});
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", consoled}})["result"]["state"] != "Stopped"; ++i) Sleep(10);
            }
            {
                // The desktop by the guest's own console logon (D-20261105-03 (b), I-156): a second logon on a host
                // is refused by Winlogon and costs that VM its agent, so console_logon runs only under the
                // workspace's claim - the broker refuses it without one, and the CLI's control never sends it.
                const auto unclaimed = call_broker(pipe_root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", "console_logon"}}}});
                check(!unclaimed.value("ok", true) && unclaimed["error"]["code"] == "viewer_claim_lost" && console_logons == 0,
                      "console_logon without the workspace's claim is refused before the guest is asked");
                const auto logon_action = parent / (dbi::wide(new_id()) + L".json");
                dbi::write_new_json(logon_action, {{"cmd", "console_logon"}});
                std::vector<std::wstring> args{L"workspace", L"control", L"--root", pipe_root.native(), L"--id", dbi::wide(id), L"--action", logon_action.native()};
                std::vector<wchar_t*> pointers;
                for (auto& a : args) pointers.push_back(a.data());
                bool cli_refused = false;
                try { (void)cli(static_cast<int>(pointers.size()), pointers.data()); }
                catch (const dbi::Error& e) { cli_refused = e.code() == "invalid_arguments" && std::string(e.what()).find("desktop-logon") != std::string::npos; }
                check(cli_refused && console_logons == 0, "control --action cannot run console_logon (refused before the broker)");
                // Another workspace holding the desktop: desktop-logon is refused before the guest is asked.
                const auto holder = new_id();
                const auto other = call_broker(pipe_root, {{"method", "start"}, {"viewer", true}})["result"]["id"].get<std::string>();
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["state"] != "Running"; ++i) Sleep(10);
                claim_viewer_session(pipe_root, other, 10000, holder);
                bool busy = false;
                try { (void)desktop_logon(pipe_root, id, 20000); }
                catch (const dbi::Error& e) { busy = e.code() == "viewer_busy"; }
                check(busy && console_logons == 0 &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                      "desktop-logon is refused while another workspace holds the desktop, without asking the guest");
                release_viewer_session(pipe_root, other, holder);
                const auto logged = desktop_logon(pipe_root, id, 20000);
                const auto held = call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"];
                check(logged.value("ok", false) && logged.value("console_attached", false) && !logged.value("hidden_logon_incomplete", true) &&
                      logged["logon"].value("attempts", 0) == 2 && console_logons == 2,
                      "desktop-logon asks again while the guest is in progress and reports the logon");
                check(held.is_object() && held.value("kept", false) && held.value("console", false) && held.value("attached", false),
                      "a console desktop made by the guest's logon keeps the claim as kept, console and attached");
                const auto again = desktop_logon(pipe_root, id, 20000);
                const auto held_again = call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"];
                check(again.value("ok", false) && again.value("console_attached", false) && console_logons == 3 &&
                      held_again.value("kept", false) && held_again.value("console", false) && held_again.value("attached", false),
                      "desktop-logon of the desktop takes its kept claim over, asks the guest again and keeps it");
                bool other_busy = false;
                try { (void)desktop_logon(pipe_root, other, 20000); }
                catch (const dbi::Error& e) { other_busy = e.code() == "viewer_busy"; }
                check(other_busy && console_logons == 3, "the desktop made this way still holds the host's one desktop");
                // Hand the desktop back (the scripted guest reports its session gone) for the failure cases below.
                const auto handed = call_broker(pipe_root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", "console_logoff"}}}});
                check(handed.value("ok", false) && handed["result"].value("desktop_released", false) &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["viewer_session"].is_null(),
                      "the console desktop is handed back through console_logoff");
                const auto logons_before = console_logons.load();
                console_logon_mode = 1;  // done without a logon, but not confirmed safe (a timeout): the claim stays
                const auto failed = desktop_logon(pipe_root, other, 20000);
                const auto failed_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!failed.value("ok", true) && failed.value("claim_kept", false) && !failed.value("claim_held_uncertain", true) &&
                      failed["logon"].value("error", "") == "console_logon_logon_timeout" && failed["logon"].value("transport_failures", 1) == 0 &&
                      console_logons == logons_before + 1 && failed_held.is_object() && failed_held.value("kept", false),
                      "a guest error answer is the guest's (not a transport failure), kept and not repeated; unconfirmed keeps the claim");
                console_logon_mode = 4;  // ended before arming and confirmed safe: the kept claim is taken over and released
                const auto confirmed = desktop_logon(pipe_root, other, 20000);
                check(!confirmed.value("ok", true) && confirmed.value("claim_released", false) && confirmed.value("hidden_logon_incomplete", false) &&
                      call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"].is_null(),
                      "only a confirmed safe ending (released_safe) gives the host slot back (console_gone)");
                console_logon_mode = 2;  // still in progress at the deadline: the claim stays (no other VM may try)
                const auto unfinished = desktop_logon(pipe_root, other, 2500);
                const auto pending_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!unfinished.value("ok", true) && unfinished.value("claim_held_uncertain", false) &&
                      pending_held.is_object() && pending_held.value("kept", false) && pending_held.value("console", false) &&
                      !pending_held.value("attached", true),
                      "a logon still in progress at the deadline keeps the claim as kept, not attached");
                bool refused_while_held = false;
                try { (void)desktop_logon(pipe_root, id, 2500); }
                catch (const dbi::Error& e) { refused_while_held = e.code() == "viewer_busy"; }
                check(refused_while_held, "another workspace is refused while that uncertain claim is held");
                console_logon_mode = 3;  // no guest answer at all: the claim is taken over and still not given up
                const auto silent = desktop_logon(pipe_root, other, 2500);
                const auto silent_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!silent.value("ok", true) && silent.value("claim_held_uncertain", false) && silent["logon"].value("transport_failures", 0) > 0 &&
                      silent_held.is_object() && silent_held.value("kept", false),
                      "no guest answer keeps the claim too");
                console_logon_mode = 5;  // logged on but the guest could not undo everything: not ok, the desktop kept
                const auto partial = desktop_logon(pipe_root, other, 20000);
                const auto partial_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!partial.value("ok", true) && partial.value("cleanup_incomplete", false) && partial.value("console_attached", false) &&
                      partial_held.is_object() && partial_held.value("kept", false) && partial_held.value("attached", false),
                      "a logon whose cleanup is incomplete keeps the desktop but is reported not ok");
                console_logon_mode = 6;  // "safe" and "cleanup incomplete" at once: the contradiction keeps the claim
                const auto contradictory = desktop_logon(pipe_root, other, 20000);
                const auto contradictory_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!contradictory.value("ok", true) && contradictory.value("claim_kept", false) && !contradictory.contains("claim_released") &&
                      contradictory.value("cleanup_incomplete", false) && contradictory_held.is_object() && contradictory_held.value("kept", false),
                      "released_safe with an incomplete cleanup does not give the slot back");
                console_logon_mode = 7;  // logged on, only the armed marker left: not ok
                const auto marked = desktop_logon(pipe_root, other, 20000);
                check(!marked.value("ok", true) && marked.value("cleanup_incomplete", false) && marked.value("console_attached", false),
                      "an armed marker left behind makes a logon not ok, the desktop still kept");
                console_logon_mode = 8;  // an agent that does not report the marker: the cleanup is unknown, not clean
                const auto unreported = desktop_logon(pipe_root, other, 20000);
                check(!unreported.value("ok", true) && unreported.contains("cleanup_incomplete") && unreported["cleanup_incomplete"].is_null() &&
                      unreported.value("console_attached", false),
                      "without armed_marker_present the cleanup is reported unknown (null) and the logon is not ok");
                console_logon_mode = 9;  // the broker refuses mid-way: asked no further, the claim not left active
                const auto stopping_before = console_logons.load();
                const auto refusal = desktop_logon(pipe_root, other, 20000);
                const auto refused_held = call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["viewer_session"];
                check(!refusal.value("ok", true) && refusal.value("broker_refusal", "") == "workspace_stopping" &&
                      console_logons == stopping_before + 2 && refused_held.is_object() && refused_held.value("kept", false) &&
                      refused_held.value("console", false) && refusal.contains("cleanup_incomplete") && refusal["cleanup_incomplete"].is_null(),
                      "a broker refusal ends the loop, turns the console claim kept (not active and ownerless), and the mid-logon marker is no cleanup verdict");
                console_logon_mode = 0;
                const auto after_refusal = desktop_logon(pipe_root, other, 20000);
                check(after_refusal.value("ok", false) && after_refusal.value("console_attached", false),
                      "after a broker refusal the same workspace's next desktop-logon is not viewer_busy");
                const auto bad_console = call_broker(pipe_root, {{"method", "viewer_session"}, {"id", id}, {"active", false}, {"console", true}});
                check(!bad_console.value("ok", true) && bad_console["error"]["code"] == "invalid_request", "console is only for an active claim");
                console_logon_mode = 0;
                call_broker(pipe_root, {{"method", "stop"}, {"id", other}});
                for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", other}})["result"]["state"] != "Stopped"; ++i) Sleep(10);
            }
            call_broker(pipe_root, {{"method", "stop"}, {"id", id}});
            for (int i = 0; i < 200 && call_broker(pipe_root, {{"method", "status"}, {"id", id}})["result"]["state"] != "Stopped"; ++i) Sleep(10);
            check(call_broker(pipe_root, {{"method", "shutdown"}}).at("ok").get<bool>(), "viewer fixture broker shuts down idle");
            server.join();
            if (server_error) std::rethrow_exception(server_error);
        }
        {
            const auto unsafe = parent / dbi::wide(new_id());
            dbi::fs::create_directories(unsafe);
            dbi::write_new_json(unsafe / L"owner.json",
                {{"kind", "dbi.workspace-owner"}, {"schema_version", 1}, {"sid", owner.sid}});
            bool refused = false;
            try { serve_broker(unsafe, fake_runner(active)); }
            catch (const dbi::Error& e) { refused = e.code() == "unsafe_root_acl"; }
            check(refused, "owner.json alone cannot authorize an inherited/unprotected store");
            check(active == 0, "unsafe store refusal starts no backend");
        }
        std::cout << passed << " workspace invariants passed; VM backend substituted, no HCS calls\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << "\n";
        return 1;
    }
}
