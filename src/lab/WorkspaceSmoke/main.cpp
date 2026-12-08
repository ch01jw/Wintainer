// L1-only acceptance driver. It does not alter production execution contracts.
// It drives the real broker/IPC/controller and CMS lifetime against ONE explicitly
// supplied ready ImageRecord from this lab run, never a global/newest layer.
#include "runtime/workspace_broker.hpp"
#include "runtime/instance_storage.hpp"
#include <map>  // current_user_sid(): viewer workspaces admit this identity only
#include <set>
#include "runtime/cms_container.hpp"
#include "runtime/cms_lifetime.hpp"
#include "runtime/hcs_runtime.hpp"
#include "image/build_record.hpp"
#include "inspect/host_inspector.hpp"
#include <objbase.h>
#include <iostream>
#include <algorithm>
#include <cctype>

namespace {
using namespace dbi;
using namespace dbi::workspace;
// ASCII JSON preserves non-ASCII titles even when Windows PowerShell's native
// stdout decoder does not use UTF-8. The control protocol itself remains UTF-8.
void emit(const Json& value) { std::cout << value.dump(-1, ' ', true) << "\n" << std::flush; }
std::string canonical(std::string value) {
    if (value.size() == 38 && value.front() == '{' && value.back() == '}') value = value.substr(1, 36);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!valid_id(value)) throw Error("identity_invalid", "Backend returned invalid identity");
    return value;
}
Runner live_runner(const image::ImageRecord& image) {
    return [image](const Json& request, std::stop_token stop, const Events& events) {
        const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(initialized)) throw Error("com_failed", "COM initialization failed");
        struct Com { ~Com() { CoUninitialize(); } } com;
        events({{"phase", "prepared"}, {"image_id", image.image_id}, {"layer_id", image.layer_id}});
        if (stop.stop_requested()) return Json{{"cleaned_up", true}};
        runtime::CmsLifetime lifetime;
        lifetime.stop = stop;
        lifetime.startup_timeout_ms = request.at("startup_timeout_ms").get<unsigned>();
        lifetime.startup_deadline_tick = request.at("startup_deadline_tick").get<ULONGLONG>();
        events({{"phase", "creating"}});
        // As the product runner: a viewer workspace grants the enhanced-session pipe and
        // RDP HvSocket services to the broker's own identity (3-entry table, I-45).
        std::vector<std::wstring> viewer_access;
        if (request.value("viewer", false)) {
            const auto sid = runtime::current_user_sid();
            if (sid.empty()) throw Error("identity_failed", "Could not determine the broker identity for viewer access");
            viewer_access.push_back(wide(sid));
        }
        auto result = runtime::probe_cms_create_container(image.layer_id, 32,
            request.at("memory_mb").get<unsigned>(), L"dbi-workspace-smoke-" + wide(request.at("id").get<std::string>()),
            false, true, 0, viewer_access, false, {}, false, [&](const Json& update) {
                auto event = update;
                for (const auto* name : {"container_id", "storage_id"})
                    if (event.contains(name)) event[name] = canonical(event.at(name).get<std::string>());
                events(event);
            }, &lifetime);
        if (result.value("cleaned_up", false) &&
            (result.value("container_created", false) || result.value("container_maybe_created", false))) {
            runtime::Hcs hcs;
            runtime::confirm_cms_cleanup(result, [&](Json& systems) { return hcs.enumerate(systems); });
        }
        return result;
    };
}
Json request(const fs::path& root, const Json& value) {
    auto reply = call_broker(root, value);
    if (!reply.value("ok", false)) throw Error("broker_request_failed", reply.dump());
    return reply.at("result");
}
Json control(const fs::path& root, const std::string& id, const Json& action) {
    return request(root, {{"method", "control"}, {"id", id}, {"action", action}});
}
// A window-input acknowledgement means every message was posted, not that the
// application handled it; the effect is judged separately from the frames.
Json require_posted(Json reply, const char* step) {
    const auto guest = reply.value("reply", Json::object());
    if (!reply.value("acknowledged", false) || !guest.value("ok", false) ||
        guest.value("delivery", std::string()) != "posted" || !guest.contains("posted") ||
        guest.at("posted") != guest.value("requested", Json()))
        throw Error("window_input_not_posted", std::string(step) + ": " + reply.dump(-1, ' ', true));
    return reply;
}
Json require_frame(Json reply, const char* step) {
    if (!reply.value("acknowledged", false) || !reply.contains("frame") || !reply.at("frame").is_string())
        throw Error("window_capture_failed", std::string(step) + ": " + reply.dump(-1, ' ', true));
    return reply;
}
Json until_state(const fs::path& root, const std::string& id, const std::string& wanted, unsigned seconds) {
    const auto deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    for (;;) {
        const auto record = request(root, {{"method", "status"}, {"id", id}});
        if (record.at("state") == wanted) return record;
        if (terminal(record.at("state").get<std::string>()) || GetTickCount64() >= deadline)
            throw Error("state_not_reached", record.dump());
        Sleep(500);
    }
}
Json until_clean(const fs::path& root, const std::string& id, unsigned seconds) {
    const auto deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    for (;;) {
        const auto record = request(root, {{"method", "status"}, {"id", id}});
        if (terminal(record.at("state").get<std::string>()) && record.value("cleanup_confirmed", false))
            return record;
        if (GetTickCount64() >= deadline) throw Error("cleanup_unconfirmed", record.dump());
        Sleep(500);
    }
}
}
int wmain(int argc, wchar_t** argv) {
    // Intentionally no generic target or host override.
    wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
    // --viewer-hold: two viewer workspaces (labels V and W) instead of A+B; the broker
    // keeps serving for SECONDS so `dbictl workspace viewer --root NEW_ROOT --id <V|W>`
    // run as this same user can attach to each, close and reattach (P2-GUI-06 product
    // path; two concurrent viewers for P2-GUI-07). A/B's stop-A-keep-B ending is skipped.
    const bool viewer_hold = argc == 6 && std::wstring(argv[5]) == L"--viewer-hold";
    if ((argc != 5 && !viewer_hold) || std::wstring(argv[1]) != L"--confirm-dbi-lab" ||
        !GetComputerNameW(machine, &length) || _wcsicmp(machine, L"DBI-LAB") != 0) {
        std::cerr << "L1-only: WorkspaceSmoke --confirm-dbi-lab IMAGE_RECORD NEW_ROOT SECONDS [--viewer-hold]\n";
        return 2;
    }
    const fs::path record_path = argv[2], root = argv[3];
    unsigned seconds{};
    try {
        const auto input = std::wstring(argv[4]);
        size_t used{};
        seconds = static_cast<unsigned>(std::stoul(input, &used));
        if (used != input.size() || seconds < 10 || seconds > 1800) return 2;  // --viewer-hold runs need up to 30 min
    } catch (...) { return 2; }
    std::vector<std::string> ids;
    std::vector<Json> probes;  // per environment, parallel to ids once its probe is revalidated
    std::jthread broker;
    int result = 1;
    try {
        if (fs::exists(root)) throw Error("root_exists", "Smoke store must be new");
        const auto observed = read_json(record_path);
        auto image = image::from_json(observed);
        const auto current = inspect_host();
        const auto build = std::to_string(current.at("os").at("build").get<unsigned>()) + "." +
                           std::to_string(current.at("os").at("ubr").get<unsigned>());
        if (image.host_build != build || image.host_edition != current.at("os").at("edition").get<std::string>())
            throw Error("host_changed", "Lab build/edition does not match the image");
        if (image.outcome != "ready" || !valid_id(image.layer_id) || image.owns.empty() ||
            !image::fingerprint_differences(image.host_before, image.host_after).empty())
            throw Error("image_not_ready", "Only an unchanged, ready owned image can be used");
        bool owned = false, automation = false;
        for (const auto& resource : image.owns)
            if (resource.kind == image::ResourceKind::Layer && canonical(resource.id) == canonical(image.layer_id))
                owned = fs::is_directory(wide(resource.path));
        for (const auto& step : observed.at("log"))
            if (step.value("step", "") == "install_automation_assets" && step.value("result", "") == "0x00000000")
                automation = true;
        if (!owned || !automation) throw Error("image_not_owned", "Ready automation-image ownership is required");
        emit({{"phase", "begin"}, {"image", image.image_id}, {"layer", image.layer_id},
              {"image_record_identity", file_identity(record_path)}, {"seconds", seconds},
              {"scope", "explicit L1 acceptance driver, not production contract approval"}});
        broker = std::jthread([root, runner = live_runner(image)](std::stop_token stop) {
            try { serve_broker(root, runner, stop, native_controller(root)); }
            catch (const std::exception& error) { emit({{"phase", "broker_failed"}, {"error", error.what()}}); }
        });
        bool connected{};
        for (unsigned i = 0; i < 50; ++i) {
            try { request(root, {{"method", "list"}}); connected = true; break; }
            catch (...) { Sleep(100); }
        }
        if (!connected) throw Error("broker_not_ready", "Broker unavailable");
        const std::vector<std::string> labels = viewer_hold ? std::vector<std::string>{"V", "W"} : std::vector<std::string>{"A", "B"};
        for (const auto& label_text : labels) {
            const char* label = label_text.c_str();
            const auto started = request(root, {{"method", "start"}, {"memory_mb", 1024},
                                                {"startup_timeout_ms", 180000}, {"label", label}, {"viewer", viewer_hold}});
            const auto id = started.at("id").get<std::string>();
            ids.push_back(id);
            emit({{"phase", "accepted"}, {"label", label}, {"record", started}});
            const auto running = until_state(root, id, "Running", 190);
            emit({{"phase", "running"}, {"label", label}, {"record", running}});
            bool reached{};
            bool desktop_failed{};
            std::string last_failure;
            const auto deadline = GetTickCount64() + 120000;
            while (GetTickCount64() < deadline) {
                try {
                    auto info = control(root, id, {{"cmd", "info"}});
                    if (info.value("acknowledged", false) && info.at("reply").value("agent", "") == "WorkspaceAgent") {
                        emit({{"phase", "guest_connected"}, {"label", label}, {"info", info}});
                        if (!info.at("reply").value("desktop_initialized", false)) {
                            desktop_failed = true;
                            last_failure = info.at("reply").dump();
                            break;
                        }
                        reached = true;
                        break;
                    }
                } catch (const std::exception& error) {
                    const std::string message = error.what();
                    if (message != last_failure) {
                        emit({{"phase", "guest_wait"}, {"label", label}, {"error", message}});
                        last_failure = message;
                    }
                }
                Sleep(1000);
            }
            if (desktop_failed) throw Error("guest_desktop_unavailable", "Agent connected; desktop initialization failed: " + last_failure);
            if (!reached) throw Error("guest_unavailable", "No matching WorkspaceAgent acknowledgement; last failure: " + last_failure);
            const std::string command = "C:\\Windows\\System32\\cmd.exe /d /c \"mkdir C:\\DBI\\tmp\\probe-" +
                std::string(label) + " && C:\\Windows\\DBI\\bin\\GuiProbe.exe --instance " + label +
                " --dir C:\\DBI\\tmp\\probe-" + label + " --hz 10 --seconds " +
                // Outlive the whole run: the concurrent period plus the bounded
                // waits for the other environment's setup (about 600 s at most).
                std::to_string(seconds + 900) + " --size 600x400\"";
            emit({{"phase", "app_start_ack"}, {"label", label}, {"reply", control(root, id, {{"cmd", "run"}, {"exe", command}})}});
            Json windows;
            Json probe;
            const auto window_deadline = GetTickCount64() + 15000;
            do {
                windows = control(root, id, {{"cmd", "windows"}});
                if (GetTickCount64() >= window_deadline) break;
                for (const auto& window : windows.at("reply").at("windows"))
                    if (window.value("class", "") == "DbiGuiProbeWindow" &&
                        window.value("title", "") == "GuiProbe [" + std::string(label) + "]")
                        probe = window;
                if (!probe.is_null()) break;
                Sleep(500);
            } while (GetTickCount64() < window_deadline);
            emit({{"phase", "windows"}, {"label", label}, {"reply", windows}});
            if (probe.is_null()) throw Error("probe_window_missing", "Started process did not produce the expected GUI");
            // Without a logged-on user winlogon keeps the console input desktop
            // (I-34), so screen BitBlt/SendInput are refused. Drive the probe
            // through the window path instead, which needs only this agent on
            // WinSta0\Default. Observe without switching desktops; bounded wait.
            const auto desktop_deadline = GetTickCount64() + 120000;
            unsigned stable_samples{};
            do {
                auto info = control(root, id, {{"cmd", "info"}});
                if (GetTickCount64() >= desktop_deadline) break;
                const auto& guest = info.at("reply");
                const bool available = info.value("acknowledged", false) &&
                    guest.value("desktop_initialized", false) &&
                    guest.value("window_automation_available", false);
                stable_samples = available ? stable_samples + 1 : 0;
                emit({{"phase", "desktop_wait"}, {"label", label}, {"path", "window"},
                      {"stable_samples", stable_samples}, {"info", info}});
                if (stable_samples >= 3) break;
                Sleep(5000);
            } while (GetTickCount64() < desktop_deadline);
            if (stable_samples < 3)
                throw Error("desktop_not_stable", "Window automation path did not remain available across three bounded samples");
            const auto latest_windows = control(root, id, {{"cmd", "windows"}});
            Json current_probe;
            for (const auto& window : latest_windows.at("reply").at("windows"))
                if (window.value("hwnd", uint64_t{}) == probe.at("hwnd").get<uint64_t>() &&
                    window.value("pid", DWORD{}) == probe.at("pid").get<DWORD>() &&
                    window.value("class", "") == "DbiGuiProbeWindow" &&
                    window.value("title", "") == "GuiProbe [" + std::string(label) + "]")
                    current_probe = window;
            if (current_probe.is_null())
                throw Error("probe_window_changed", "Original probe window did not survive desktop readiness wait");
            probe = std::move(current_probe);
            emit({{"phase", "probe_revalidated"}, {"label", label}, {"window", probe}});
            probes.push_back(probe);
            const auto hwnd = probe.at("hwnd").get<uint64_t>();
            const auto pid = probe.at("pid").get<uint64_t>();
            const auto targeted = [&](Json action) {
                action["hwnd"] = hwnd;
                action["pid"] = pid;
                return control(root, id, action);
            };
            emit({{"phase", "capture_before"}, {"label", label},
                  {"reply", require_frame(targeted({{"cmd", "capture"}}), "capture_before")}});
            // Window coordinates (the window_capture image space): centre of the probe.
            const auto x = (probe.at("right").get<int>() - probe.at("left").get<int>()) / 2;
            const auto y = (probe.at("bottom").get<int>() - probe.at("top").get<int>()) / 2;
            emit({{"phase", "click_ack"}, {"label", label},
                  {"reply", require_posted(targeted({{"cmd", "click"}, {"x", x}, {"y", y}}), "click")}});
            const std::string text = "DBI " + std::string(label) + " 한글 20261022";
            emit({{"phase", "type_ack"}, {"label", label},
                  {"reply", require_posted(targeted({{"cmd", "type"}, {"text", text}}), "type")}});
            Sleep(500);
            emit({{"phase", "capture_typed"}, {"label", label},
                  {"reply", require_frame(targeted({{"cmd", "capture"}}), "capture_typed")}});
            emit({{"phase", "enter_ack"}, {"label", label},
                  {"down", require_posted(targeted({{"cmd", "key"}, {"vk", 13}, {"down", true}}), "enter_down")},
                  {"up", require_posted(targeted({{"cmd", "key"}, {"vk", 13}, {"down", false}}), "enter_up")}});
            Sleep(500);
            emit({{"phase", "capture_after_enter"}, {"label", label},
                  {"reply", require_frame(targeted({{"cmd", "capture"}}), "capture_after_enter")}});
        }
        if (viewer_hold) emit({{"phase", "viewer_hold"}, {"id", ids.at(0)}, {"ids", ids}, {"labels", labels},
                              {"root", path_utf8(root)}, {"seconds", seconds}});
        // No client pipe connection remains open while the real environments run.
        // Reconnect periodically through fresh authenticated pipe handles.
        // A guest info round trip can miss once (the agent reconnects per request); only
        // three consecutive misses on one environment end the run. The product broker
        // itself never stops a VM for a missed control call.
        // In --viewer-hold a workspace the operator stops (dbictl workspace stop) leaves the
        // run: it is reported once and skipped, so slot experiments can stop one VM.
        std::map<std::string, unsigned> misses;
        std::set<std::string> stopped;
        for (unsigned elapsed = 0; elapsed < seconds; elapsed += 10) {
            Sleep(10000);
            for (const auto& id : ids) {
                if (stopped.contains(id)) continue;
                if (viewer_hold) {
                    const auto latest = request(root, {{"method", "status"}, {"id", id}});
                    if (terminal(latest.at("state").get<std::string>())) {
                        stopped.insert(id);
                        emit({{"phase", "heartbeat_stopped"}, {"elapsed_seconds", elapsed + 10}, {"id", id}, {"record", latest}});
                        continue;
                    }
                }
                const auto record = until_state(root, id, "Running", 1);
                try {
                    emit({{"phase", "heartbeat"}, {"elapsed_seconds", elapsed + 10}, {"record", record},
                          {"guest", control(root, id, {{"cmd", "info"}})}});
                    misses[id] = 0;
                } catch (const std::exception& error) {
                    emit({{"phase", "heartbeat_miss"}, {"elapsed_seconds", elapsed + 10}, {"id", id},
                          {"consecutive", ++misses[id]}, {"error", error.what()}});
                    // In --viewer-hold the VM is kept through a guest reset (I-58 probes read
                    // the rebooted guest's System log); the misses are only reported.
                    if (misses[id] >= 3 && !viewer_hold) throw;
                }
            }
        }
        // New frames from every environment at the end of the concurrent period,
        // before A is stopped (the counter shows each one kept running).
        for (size_t i = 0; i < ids.size(); ++i)
            if (!stopped.contains(ids.at(i)))
            emit({{"phase", "final_frame"}, {"id", ids.at(i)}, {"elapsed_seconds", seconds},
                  {"reply", require_frame(control(root, ids.at(i), {{"cmd", "capture"},
                      {"hwnd", probes.at(i).at("hwnd")}, {"pid", probes.at(i).at("pid")}}), "final_frame")}});
        if (!viewer_hold) {
            request(root, {{"method", "stop"}, {"id", ids.at(0)}});
            emit({{"phase", "A_stopped"}, {"record", until_state(root, ids.at(0), "Stopped", 45)}});
            emit({{"phase", "B_survived_A_stop"}, {"record", until_state(root, ids.at(1), "Running", 1)},
                  {"capture", require_frame(control(root, ids.at(1), {{"cmd", "capture"},
                      {"hwnd", probes.at(1).at("hwnd")}, {"pid", probes.at(1).at("pid")}}), "B_after_A_stop")}});
        }
        result = 0;
    } catch (const std::exception& error) {
        emit({{"phase", "failed"}, {"error", error.what()}});
        for (const auto& id : ids) {
            try { emit({{"phase", "failure_diagnostics"}, {"id", id},
                        {"info", control(root, id, {{"cmd", "info"}})}}); }
            catch (const std::exception& diagnostic) {
                emit({{"phase", "failure_diagnostics_unavailable"}, {"id", id}, {"error", diagnostic.what()}});
            }
        }
    }
    for (const auto& id : ids) {
        try {
            request(root, {{"method", "stop"}, {"id", id}});
            emit({{"phase", "cleanup"}, {"record", until_clean(root, id, 45)}});
        } catch (const std::exception& error) {
            result = 1;
            emit({{"phase", "cleanup_unknown"}, {"id", id}, {"error", error.what()}});
        }
    }
    if (broker.joinable()) {
        broker.request_stop();
        broker.join();
    }
    emit({{"phase", "done"}, {"exit_code", result}, {"automation_acceptance", false},
          {"note", "PNG content changes and actual input/file-save still require independent inspection"}});
    return result;
}
