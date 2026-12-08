// Network mode "proxy" and share mounts in the broker (D-20261103-05): start validation and the stored record,
// the egress listener's lifetime, which guest actions the broker admits, and the GuestControl words they map to.
// The VM boundary is a fake runner (it reports a made-up container id). The listener is started through the test
// hook: it listens on loopback TCP (production binds AF_HYPERV for the VM id), or, for one workspace, reports the
// bind failure WSAEADDRINUSE, so both recorded outcomes are checked. No VM, no guest, no network.
#include "host/GuestControl/commands.hpp"
#include "runtime/egress_proxy.hpp"
#include "runtime/workspace.hpp"
#include "runtime/workspace_broker.hpp"  // current_identity
#include "runtime/workspace_share.hpp"
#include <atomic>
#include <iostream>

namespace {
using dbi::Json;
using namespace dbi::workspace;
int passed = 0;
void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
    ++passed;
}
template<class F> std::string refusal(F action) {
    try { action(); } catch (const dbi::Error& error) { return error.code(); }
    return {};
}
Json wait_for(Manager& manager, const std::string& owner, const std::string& id, const std::string& state) {
    for (int i = 0; i < 1000; ++i) {
        auto record = manager.dispatch({{"method", "status"}, {"id", id}}, owner);
        if (record.at("state") == state) return record;
        Sleep(10);
    }
    throw std::runtime_error("workspace did not reach " + state);
}
// A share that attaches and detaches at once (the VSMB side is the boundary these tests substitute).
class FakeShare final : public dbi::workspace::FolderShare {
public:
    explicit FakeShare(Json value) : d(std::move(value)) { d["host_identity"] = {{"fixture_path", d.at("host_path")}}; }
    Json description() const override { return d; }
    Json attach() override { return {{"succeeded", true}, {"hresult", "0x00000000"}}; }
    Json detach() override { return {{"succeeded", true}}; }
private:
    Json d;
};
Json share_state(Manager& manager, const std::string& owner, const std::string& id, const std::string& share_id, const std::string& want) {
    for (int i = 0; i < 1000; ++i) {
        auto shares = manager.dispatch({{"method", "shares"}, {"id", id}}, owner);
        for (const auto& row : shares.at("shares"))
            if (row.at("id") == share_id && row.at("state") == want && !shares.at("operation_pending").get<bool>()) return row;
        Sleep(5);
    }
    throw std::runtime_error("share did not reach " + want);
}
Runner fake_runner(std::atomic<int>& active, Json& last_request) {
    return [&active, &last_request](const Json& request, std::stop_token stop, const Events& events) {
        last_request = request;
        const auto container = new_id();
        events({{"phase", "created"}, {"container_id", container}});
        ++active;
        events({{"phase", "running"}, {"container_id", container}});
        while (!stop.stop_requested()) Sleep(5);
        --active;
        events({{"phase", "releasing"}, {"container_id", container}});
        return Json{{"container_created", true}, {"cleaned_up", true}};
    };
}
}

int main() {
    dbi::workspace::set_host_memory_mb_for_tests(1024ull * 1024ull);  // the starts here do not depend on this PC's memory
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    // The listener the broker starts for a proxy workspace listens on loopback TCP here (production binds AF_HYPERV
    // for the VM id, which a made-up container id cannot have), so the running branch is always the one tested.
    std::atomic<int> starts{0};
    std::atomic<bool> fail_bind{false};
    set_egress_starter_for_tests([&starts, &fail_bind](dbi::runtime::egress::Listener& listener, const GUID&, const std::wstring& audit,
                                                       const std::vector<dbi::egress::Rule>& rules) {
        ++starts;
        if (fail_bind) return static_cast<int>(WSAEADDRINUSE);
        SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR || listen(socket, 4) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            closesocket(socket);
            return error;
        }
        dbi::runtime::egress::Listener::Options options;
        options.rules = rules;
        options.audit_path = audit;
        return listener.adopt(socket, std::move(options));
    });
    try {
        const auto parent = dbi::executable_directory() / L"workspace-network-tests";
        dbi::fs::create_directories(parent);
        const auto owner = current_identity();
        std::atomic<int> active{0};
        Json last_request;
        std::atomic<int> controlled{0};
        Json last_action;
        Controller controller = [&](const Json&, const Json& action, std::stop_token) {
            ++controlled;
            last_action = action;
            return Json{{"acknowledged", true}, {"helper_exit_code", 0}, {"reply", {{"ok", true}}}};
        };
        Manager manager(parent / dbi::wide(new_id()), owner.sid, fake_runner(active, last_request), controller);
        const Json proxy_start{{"method", "start"}, {"viewer", true}, {"network", "proxy"}, {"allow", {"Example.org", "*.example.com:443"}},
                               {"network_consent", true}};

        // ---- start validation ----
        auto without = [&](const char* field) { Json r = proxy_start; r.erase(field); return r; };
        check(refusal([&] { manager.dispatch(without("network_consent"), owner.sid); }) == "network_needs_consent", "proxy needs the explicit consent");
        check(refusal([&] { manager.dispatch(without("allow"), owner.sid); }) == "invalid_request", "proxy needs an allow list");
        check(refusal([&] { manager.dispatch(without("viewer"), owner.sid); }) == "invalid_request", "proxy needs the viewer image");
        {
            Json r = proxy_start;
            r["allow"] = {"10.0.0.1"};
            check(refusal([&] { manager.dispatch(r, owner.sid); }) == "invalid_request", "an IP in the allow list is refused");
            r["allow"] = Json::array();
            check(refusal([&] { manager.dispatch(r, owner.sid); }) == "invalid_request", "an empty allow list is refused for proxy");
            r = {{"method", "start"}, {"allow", {"example.org"}}};
            check(refusal([&] { manager.dispatch(r, owner.sid); }) == "invalid_request", "allow without network proxy is refused");
            r = {{"method", "start"}, {"network", "mirror"}};
            check(refusal([&] { manager.dispatch(r, owner.sid); }) == "invalid_request", "no other network mode exists");
            r = {{"method", "start"}, {"network_consent", "yes"}};
            check(refusal([&] { manager.dispatch(r, owner.sid); }) == "invalid_request", "consent must be boolean");
        }

        // ---- a proxy workspace: the record, the work request, the listener ----
        const auto id = manager.dispatch(proxy_start, owner.sid).at("id").get<std::string>();
        auto running = wait_for(manager, owner.sid, id, "Running");
        check(running.at("network") == "proxy" && running.at("network_consent") == true, "the record names the mode and the consent");
        check(running.at("network_allow") == Json::array({"example.org:443", "*.example.com:443"}), "the allow list is stored normalized: " +
              running.at("network_allow").dump());
        check(last_request.value("network", "") == "proxy", "the runner is told the mode");
        check(running.contains("egress") && running.at("egress").contains("bind_error"), "the listener outcome is recorded: " + running.at("egress").dump());
        const bool listening = running.at("egress").value("listening", false);
        check(listening && starts == 1, "the proxy workspace's listener runs (started once)");
        check(listening == (running.at("egress").at("bind_error") == 0), "listening exactly when the bind succeeded");
        check(running.at("egress").contains("counters") && running.at("egress").at("counters").at("accepted") == 0, "a listening workspace shows live counters");

        // ---- which actions the broker admits ----
        const std::string network_answer = refusal([&] { manager.dispatch({{"method", "control"}, {"id", id}, {"action", {{"cmd", "network"}}}}, owner.sid); });
        check(network_answer.empty() && last_action.value("cmd", "") == "network" && controlled == 1, "network goes to a proxy workspace with a listener");
        const std::string mount_answer = refusal([&] {
            manager.dispatch({{"method", "control"}, {"id", id}, {"action", {{"cmd", "mount"}, {"share", new_id()}, {"name", "data"}}}}, owner.sid);
        });
        check(mount_answer == "share_not_attached", "mount names only an attached share of this workspace");
        // The job family: a copy goes only through an attached share of this workspace (either way); a program
        // start and a job's state go to the guest as they are.
        for (const char* direction : {"to_vm", "from_vm"}) {
            const std::string copy_answer = refusal([&] {
                manager.dispatch({{"method", "control"}, {"id", id}, {"action", {{"cmd", "copy_start"}, {"share", new_id()}, {"direction", direction},
                                                                                {"name", "item"}, {"path", "C:\\Users\\Public\\item"}}}}, owner.sid);
            });
            check(copy_answer == "share_not_attached", std::string("a copy names only an attached share of this workspace: ") + direction);
        }
        const int controlled_before = controlled;
        const std::string exec_answer = refusal([&] {
            manager.dispatch({{"method", "control"}, {"id", id}, {"action", {{"cmd", "exec_start"}, {"line", "cmd.exe /c dir"}, {"token", "a-1"}}}}, owner.sid);
        });
        check(exec_answer.empty() && last_action.value("cmd", "") == "exec_start" && controlled == controlled_before + 1, "a program start goes to the guest");

        // a "none" workspace never gets network
        const auto plain = manager.dispatch({{"method", "start"}, {"viewer", true}}, owner.sid).at("id").get<std::string>();
        auto plain_running = wait_for(manager, owner.sid, plain, "Running");
        check(plain_running.at("network") == "none" && !plain_running.contains("egress") && !plain_running.contains("network_allow"),
              "a none workspace has no listener and no allow list");
        check(last_request.value("network", "") == "none", "the runner is told none");
        check(!plain_running.contains("kernel_debug") && last_request.value("kernel_debug_pipe", std::string("x")).empty(),
              "a workspace without kernel_debug names no debug pipe");
        // ---- kernel debug (D-20261104-05): a boolean; the pipe is named after the new workspace id ----
        {
            check(refusal([&] { manager.dispatch({{"method", "start"}, {"kernel_debug", "yes"}, {"kernel_debug_consent", true}}, owner.sid); }) == "invalid_request",
                  "kernel_debug must be boolean");
            check(refusal([&] { manager.dispatch({{"method", "start"}, {"kernel_debug", true}}, owner.sid); }) == "kernel_debug_needs_consent",
                  "kernel debug needs the explicit consent");
            check(refusal([&] { manager.dispatch({{"method", "start"}, {"kernel_debug_consent", true}}, owner.sid); }) == "invalid_request",
                  "the consent alone is refused");
            const Json kd_start{{"method", "start"}, {"kernel_debug", true}, {"kernel_debug_consent", true}};
            const auto kd = manager.dispatch(kd_start, owner.sid).at("id").get<std::string>();
            const auto kd_running = wait_for(manager, owner.sid, kd, "Running");
            const std::string kd_pipe = "\\\\.\\pipe\\dbi-kd-" + kd;
            check(kd_running.contains("kernel_debug") && kd_running["kernel_debug"].value("pipe", "") == kd_pipe &&
                  kd_running["kernel_debug"].value("kd", "") == "kd -k com:pipe,port=" + kd_pipe + ",resets=0,reconnect" &&
                  last_request.value("kernel_debug_pipe", "") == "dbi-kd-" + kd, "the debug pipe is the workspace's own, recorded and passed on");
            check(refusal([&] { manager.dispatch(kd_start, owner.sid); }) == "kernel_debug_busy",
                  "one kernel debug workspace at a time (the host-wide timeouts are shared)");
            manager.dispatch({{"method", "stop"}, {"id", kd}}, owner.sid);
            (void)wait_for(manager, owner.sid, kd, "Stopped");
        }
        check(refusal([&] { manager.dispatch({{"method", "control"}, {"id", plain}, {"action", {{"cmd", "network"}}}}, owner.sid); }) == "network_not_enabled",
              "network is refused for a none workspace");

        // ---- a proxy workspace whose listener could not bind: recorded, the VM stays up without network ----
        {
            fail_bind = true;
            const auto unbound = manager.dispatch(proxy_start, owner.sid).at("id").get<std::string>();
            auto record = wait_for(manager, owner.sid, unbound, "Running");
            fail_bind = false;
            check(record.at("egress").value("listening", true) == false && record.at("egress").value("bind_error", 0) == WSAEADDRINUSE,
                  "a listener that could not bind is recorded with its error: " + record.at("egress").dump());
            check(refusal([&] { manager.dispatch({{"method", "control"}, {"id", unbound}, {"action", {{"cmd", "network"}}}}, owner.sid); }) ==
                      "network_not_enabled", "network is refused while the proxy workspace has no listener");
            manager.dispatch({{"method", "stop"}, {"id", unbound}}, owner.sid);
            (void)wait_for(manager, owner.sid, unbound, "Stopped");
        }

        // ---- stop: the listener ends with the stop request; its counters stay ----
        manager.dispatch({{"method", "stop"}, {"id", id}}, owner.sid);
        auto stopped = wait_for(manager, owner.sid, id, "Stopped");
        check(stopped.at("egress").value("listening", true) == false, "the listener is off after stop");
        check(stopped.at("egress").contains("counters") && stopped.at("egress").value("counters_final", false), "final counters are kept");
        check(refusal([&] { manager.dispatch({{"method", "control"}, {"id", id}, {"action", {{"cmd", "network"}}}}, owner.sid); }) != "",
              "network is refused once the workspace stopped");
        manager.dispatch({{"method", "stop"}, {"id", plain}}, owner.sid);
        (void)wait_for(manager, owner.sid, plain, "Stopped");

        // ---- mount: only a share of this workspace that is attached ----
        {
            std::atomic<int> mounts{0};
            Json mounted;
            Controller mount_controller = [&](const Json&, const Json& action, std::stop_token) {
                if (action.value("cmd", "") == "mount") { ++mounts; mounted = action; }
                return Json{{"acknowledged", true}, {"helper_exit_code", 0}, {"reply", {{"ok", true}, {"reachable", true}}}};
            };
            Manager shared(parent / dbi::wide(new_id()), owner.sid, fake_runner(active, last_request), mount_controller,
                           [](const Json&, const Json& d) { return std::make_shared<FakeShare>(d); });
            const auto a = shared.dispatch({{"method", "start"}, {"viewer", true}}, owner.sid).at("id").get<std::string>();
            const auto b = shared.dispatch({{"method", "start"}, {"viewer", true}}, owner.sid).at("id").get<std::string>();
            (void)wait_for(shared, owner.sid, a, "Running");
            (void)wait_for(shared, owner.sid, b, "Running");
            const auto folder = parent / L"shared-folder";
            dbi::fs::create_directories(folder);
            const auto share_a = shared.dispatch({{"method", "share"}, {"id", a}, {"path", dbi::path_utf8(folder)}}, owner.sid)
                                     .at("share_id").get<std::string>();
            (void)share_state(shared, owner.sid, a, share_a, "Attached");
            const auto folder_b = parent / L"shared-folder-b";
            dbi::fs::create_directories(folder_b);
            const auto share_b = shared.dispatch({{"method", "share"}, {"id", b}, {"path", dbi::path_utf8(folder_b)}}, owner.sid)
                                     .at("share_id").get<std::string>();
            (void)share_state(shared, owner.sid, b, share_b, "Attached");
            const Json mount_a{{"cmd", "mount"}, {"share", share_a}, {"name", "data"}};
            check(refusal([&] { shared.dispatch({{"method", "control"}, {"id", a}, {"action", mount_a}}, owner.sid); }).empty() && mounts == 1 &&
                      mounted.value("share", "") == share_a, "mount of an attached share of this workspace goes to the guest");
            check(refusal([&] { shared.dispatch({{"method", "control"}, {"id", b}, {"action", mount_a}}, owner.sid); }) == "share_not_attached",
                  "mount of another workspace's share is refused (b has an attached share of its own)");
            const Json mount_b_on_a{{"cmd", "mount"}, {"share", share_b}, {"name", "data"}};
            check(refusal([&] { shared.dispatch({{"method", "control"}, {"id", a}, {"action", mount_b_on_a}}, owner.sid); }) == "share_not_attached" &&
                      mounts == 1, "a has an attached share, but not that one: refused");
            // A copy: into the VM through any attached share of this workspace; out of the VM only through a
            // writable one (share_a is read-only, as a share is unless asked otherwise).
            const auto copy_through = [&](const std::string& workspace, const std::string& share, const char* direction) {
                return refusal([&] {
                    shared.dispatch({{"method", "control"}, {"id", workspace}, {"action", {{"cmd", "copy_start"}, {"share", share}, {"direction", direction},
                                                                                           {"name", "item"}, {"path", "C:\\Users\\Public\\item"}}}}, owner.sid);
                });
            };
            check(copy_through(a, share_a, "to_vm").empty(), "a copy into the VM goes through an attached read-only share");
            check(copy_through(a, share_a, "from_vm") == "share_not_attached", "a copy out of the VM is refused through a read-only share");
            check(copy_through(b, share_a, "to_vm") == "share_not_attached", "a copy through another workspace's share is refused");
            const auto folder_w = parent / L"shared-folder-w";
            dbi::fs::create_directories(folder_w);
            const auto share_w = shared.dispatch({{"method", "share"}, {"id", a}, {"path", dbi::path_utf8(folder_w)}, {"writable", true}}, owner.sid)
                                     .at("share_id").get<std::string>();
            (void)share_state(shared, owner.sid, a, share_w, "Attached");
            check(copy_through(a, share_w, "from_vm").empty() && copy_through(a, share_w, "to_vm").empty(), "a copy out of the VM goes through an attached writable share");
            shared.dispatch({{"method", "unshare"}, {"id", a}, {"share_id", share_a}}, owner.sid);
            (void)share_state(shared, owner.sid, a, share_a, "Detached");
            check(refusal([&] { shared.dispatch({{"method", "control"}, {"id", a}, {"action", mount_a}}, owner.sid); }) == "share_not_attached" &&
                      mounts == 1, "mount of a detached share is refused");
            shared.dispatch({{"method", "stop"}, {"id", a}}, owner.sid);
            shared.dispatch({{"method", "stop"}, {"id", b}}, owner.sid);
            (void)wait_for(shared, owner.sid, a, "Stopped");
            (void)wait_for(shared, owner.sid, b, "Stopped");
        }

        // ---- validate_action and the GuestControl words ----
        validate_action({{"cmd", "network"}});
        validate_action({{"cmd", "mount"}, {"share", new_id()}, {"name", "data"}});
        validate_action({{"cmd", "mount"}, {"share", new_id()}, {"name", "note.txt"}, {"file", "note.txt"}});
        check(!refusal([&] { validate_action({{"cmd", "network"}, {"mode", "proxy"}}); }).empty(), "network takes no fields");
        check(!refusal([&] { validate_action({{"cmd", "mount"}, {"share", "x"}, {"name", "data"}}); }).empty(), "mount needs a canonical share id");
        check(!refusal([&] { validate_action({{"cmd", "mount"}, {"share", new_id()}, {"name", "..\\up"}}); }).empty(), "mount name is one component");
        check(!refusal([&] { validate_action({{"cmd", "mount"}, {"share", new_id()}, {"name", "a"}, {"file", "b/c"}}); }).empty(), "mount file is one component");
        check(!refusal([&] { validate_action({{"cmd", "mount"}, {"share", new_id()}}); }).empty(), "mount needs a name");
        const auto share = new_id();
        check(guest_control_arguments({{"cmd", "network"}}, L"x.png") == std::vector<std::wstring>{L"--network"}, "network maps to --network");
        check(guest_control_arguments({{"cmd", "mount"}, {"share", share}, {"name", "data"}}, L"x.png") ==
                  std::vector<std::wstring>{L"--mount", dbi::wide(share), L"data"}, "mount maps to --mount SHARE NAME");
        check(guest_control_arguments({{"cmd", "mount"}, {"share", share}, {"name", "n.txt"}, {"file", "n.txt"}}, L"x.png") ==
                  std::vector<std::wstring>{L"--mount-file", dbi::wide(share), L"n.txt", L"n.txt"}, "mount with a file maps to --mount-file");
        const auto& arity = dbi::guest_control::command_arity();
        check(arity.at(L"--network") == 0 && arity.at(L"--mount") == 2 && arity.at(L"--mount-file") == 3, "GuestControl operand counts");
        check(dbi::guest_control::needs_protocol3(L"--network") && dbi::guest_control::needs_protocol3(L"--mount") &&
                  dbi::guest_control::needs_protocol3(L"--mount-file"), "the new words need agent protocol 3");
        for (const auto& action : {Json{{"cmd", "network"}}, Json{{"cmd", "mount"}, {"share", share}, {"name", "data"}},
                                   Json{{"cmd", "mount"}, {"share", share}, {"name", "n.txt"}, {"file", "n.txt"}}}) {
            auto words = guest_control_arguments(action, L"x.png");
            std::vector<std::wstring> argv{L"--vmid", dbi::wide(new_id()), L"--accept-timeout-ms", L"3000"};
            argv.insert(argv.end(), words.begin(), words.end());
            check(dbi::guest_control::valid_commands(std::vector<std::wstring>(argv.begin() + 4, argv.end())), "GuestControl accepts " + action.dump());
        }
        check(!dbi::guest_control::valid_commands({L"--target", L"1", L"2", L"--network"}), "network is not a window-targeted word");

        set_egress_starter_for_tests({});
        dbi::fs::remove_all(parent);
        std::cout << "workspace network checks passed: " << passed << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED after " << passed << " checks: " << error.what() << "\n";
        return 1;
    }
}
