// Real file handles and asynchronous Manager workers; only the platform share
// call and VM creation are substituted. No host HCS mutations occur here.
#include "runtime/workspace_broker.hpp"
#include "runtime/workspace_share.hpp"
#include <atomic>
#include <iostream>
#include <winioctl.h>
#include <cstring>

namespace {
using namespace dbi;
using namespace dbi::workspace;
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
    std::cout << "ok " << message << '\n';
}
template<class F> void rejects(F action, const char* message) {
    bool caught = false;
    try { action(); } catch (const Error&) { caught = true; }
    check(caught, message);
}
template<class F> auto until(F read, const char* message) {
    for (int i = 0; i < 500; ++i) {
        auto value = read();
        if (value) return value;
        Sleep(5);
    }
    throw std::runtime_error(message);
}
struct Fixture {
    std::atomic<bool> block{false}, entered{false}, fail{false}, stopped{false};
    std::atomic<unsigned> adds{0}, removes{0}, destroyed{0};
};
class FakeShare final : public FolderShare {
public:
    FakeShare(Fixture& fixture, Json value) : f(fixture), d(std::move(value)) {
        d["host_identity"] = {{"fixture_path", d.at("host_path")}};
    }
    ~FakeShare() override { ++f.destroyed; }
    Json description() const override { return d; }
    Json attach() override {
        ++f.adds; f.entered = true;
        while (f.block) Sleep(2);
        return {{"succeeded", !f.fail.load()}, {"hresult", f.fail ? "0x80004005" : "0x00000000"}};
    }
    Json detach() override { ++f.removes; return {{"succeeded", !f.fail.load()}}; }
private:
    Fixture& f;
    Json d;
};
Runner runner(Fixture& f, bool clean = true) {
    return [&f, clean](const Json&, std::stop_token stop, const Events& events) {
        const auto container = new_id();
        events({{"phase", "created"}, {"container_id", container}});
        events({{"phase", "running"}});
        while (!stop.stop_requested()) Sleep(2);
        f.stopped = true;
        events({{"phase", "releasing"}});
        return Json{{"container_created", true}, {"cleaned_up", clean}};
    };
}
std::string start(Manager& manager, const std::string& owner) {
    const auto id = manager.dispatch({{"method", "start"}}, owner).at("id").get<std::string>();
    until([&] { return manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state") == "Running"; }, "runtime start timeout");
    return id;
}
Json share_done(Manager& manager, const std::string& owner, const std::string& id, const std::string& share_id) {
    until([&] { return !manager.dispatch({{"method", "shares"}, {"id", id}}, owner).at("operation_pending").get<bool>(); }, "share timeout");
    const auto rows = manager.dispatch({{"method", "shares"}, {"id", id}}, owner).at("shares");
    for (const auto& row : rows) if (row.at("id") == share_id) return row;
    throw std::runtime_error("share disappeared");
}
void stop(Manager& manager, const std::string& owner, const std::string& id) {
    manager.dispatch({{"method", "stop"}, {"id", id}}, owner);
    until([&] { return terminal(manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state").get<std::string>()); }, "runtime stop timeout");
}
void junction(const fs::path& link, const fs::path& target) {
    fs::create_directory(link);
    const auto substitute = L"\\??\\" + target.native();
    const auto print = target.native();
    struct Header { DWORD tag; WORD length, reserved, sub_offset, sub_length, print_offset, print_length; };
    static_assert(sizeof(Header) == 16);
    std::vector<unsigned char> bytes(sizeof(Header) + (substitute.size() + print.size() + 2) * sizeof(wchar_t));
    auto* header = reinterpret_cast<Header*>(bytes.data());
    *header = {IO_REPARSE_TAG_MOUNT_POINT, static_cast<WORD>(bytes.size() - 8), 0, 0,
               static_cast<WORD>(substitute.size() * 2), static_cast<WORD>((substitute.size() + 1) * 2),
               static_cast<WORD>(print.size() * 2)};
    auto* text = bytes.data() + sizeof(Header);
    std::memcpy(text, substitute.c_str(), (substitute.size() + 1) * 2);
    std::memcpy(text + header->print_offset, print.c_str(), (print.size() + 1) * 2);
    Handle handle(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD written{};
    if (!handle || !DeviceIoControl(handle.get(), FSCTL_SET_REPARSE_POINT, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, 0, &written, nullptr))
        throw std::runtime_error("junction fixture could not be created");
}
}
int main() {
    try {
        dbi::workspace::set_host_memory_mb_for_tests(1024ull * 1024ull);  // the starts here do not depend on this PC's memory
        // Build tree is tmp/build/<configuration>; test files stay under product tmp.
        const auto area = executable_directory().parent_path().parent_path() / L"share-tests" / wide(new_id());
        const auto folder = area / L"input", state = area / L"state";
        fs::create_directories(folder / L"nested");
        fs::create_directories(state);
        {
            ShareDirectory pin(folder, state);
            check(pin.identity().contains("file_index_low"), "real directory identity recorded");
            check(!MoveFileExW(folder.c_str(), (area / L"renamed").c_str(), 0), "root rename blocked while shared");
            check(!MoveFileExW(area.c_str(), (area.parent_path() / wide(new_id())).c_str(), 0), "ancestor rename blocked while shared");
            rejects([&] { ShareDirectory other(state, state); }, "broker state cannot be shared");
            rejects([&] { ShareDirectory other(area, state); }, "ancestor of broker state cannot be shared");
            rejects([&] { ShareDirectory other(folder / L".." / L"input", state); }, "dot traversal refused");
            rejects([&] { ShareDirectory other(folder.root_path(), state); }, "drive root refused");
            rejects([&] { ShareDirectory other(L"\\\\localhost\\c$\\lab", state); }, "UNC refused");
            rejects([&] { ShareDirectory other(L"C:relative", state); }, "drive-relative path refused");
            rejects([&] { ShareDirectory other(folder.native() + L":stream", state); }, "alternate stream path refused");
            rejects([&] { ShareDirectory other(folder / L"missing", state); }, "missing directory refused");
        }
        check(MoveFileExW(folder.c_str(), (area / L"renamed").c_str(), 0) != FALSE, "pin released after lifetime");
        check(MoveFileExW((area / L"renamed").c_str(), folder.c_str(), 0) != FALSE, "fixture directory restored");
        junction(area / L"junction", folder);
        rejects([&] { ShareDirectory other(area / L"junction", state); }, "real junction root refused");
        rejects([&] { ShareDirectory other(area / L"junction" / L"nested", state); }, "real junction ancestor refused");
        junction(area / L"state-alias", state);
        rejects([&] { ShareDirectory other(state, area / L"state-alias"); }, "protected root resolved through its actual directory identity");
        std::vector<wchar_t> short_path(32768);
        const auto short_size = GetShortPathNameW(state.c_str(), short_path.data(), static_cast<DWORD>(short_path.size()));
        check(short_size > 0 && short_size < short_path.size(), "protected directory short path queried");
        rejects([&] { ShareDirectory other(state, fs::path(short_path.data())); }, "protected root short or same path cannot bypass overlap");
        const auto owner = current_identity().sid;
        Fixture f;
        ShareFactory factory = [&](const Json&, const Json& share) { return std::make_shared<FakeShare>(f, share); };
        {
            Manager manager(state / L"normal", owner, runner(f), {}, factory);
            const auto id = start(manager, owner);
            const auto request = Json{{"method", "share"}, {"id", id}, {"path", path_utf8(folder)}};
            rejects([&] { manager.dispatch(request, "S-1-0-0"); }, "foreign caller refused");
            auto bad = request; bad["container_id"] = new_id();
            rejects([&] { manager.dispatch(bad, owner); }, "caller cannot select a foreign runtime");
            bad = request; bad["writable"] = "false";
            rejects([&] { manager.dispatch(bad, owner); }, "string writable policy refused");
            f.block = true;
            const auto accepted = manager.dispatch(request, owner);
            const auto share_id = accepted.at("share_id").get<std::string>();
            check(accepted.at("pending") == true, "acceptance is pending, not attachment success");
            until([&] { return f.entered.load(); }, "fake attach did not begin");
            check(manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state") == "Running", "status stays responsive during attach");
            rejects([&] { manager.dispatch(request, owner); }, "concurrent attachment refused");
            const auto durable = read_json(state / L"normal" / L"workspaces" / (wide(id) + L".json"));
            check(durable.at("host_shares")[0].at("platform_call_pending") == true, "intent persisted before blocked platform call");
            f.block = false;
            auto row = share_done(manager, owner, id, share_id);
            check(row.at("state") == "Attached" && row.at("read_only") == true, "default RO attachment completes");
            const auto add = share_modification(row, true), remove = share_modification(row, false);
            check(add["Settings"]["Options"] == Json{{"ReadOnly", true}, {"NoDirectmap", true}}, "no privileged OS-share flags");
            check(remove["Settings"].size() == 1 && remove["Settings"]["Name"] == "dbi-" + share_id, "remove targets only generated owned name");
            const auto duplicate = manager.dispatch(request, owner).at("share_id").get<std::string>();
            check(share_done(manager, owner, id, duplicate).at("state") == "Rejected" && f.adds == 1, "duplicate identity refused before second Add");
            rejects([&] { manager.dispatch({{"method", "unshare"}, {"id", id}, {"share_id", new_id()}}, owner); }, "foreign share cannot be removed");
            manager.dispatch({{"method", "unshare"}, {"id", id}, {"share_id", share_id}}, owner);
            check(share_done(manager, owner, id, share_id).at("state") == "Detached" && f.removes == 1, "detach completes once");
            manager.dispatch({{"method", "unshare"}, {"id", id}, {"share_id", share_id}}, owner);
            check(f.removes == 1 && !f.stopped, "repeat detach is idempotent and VM remains alive");
            auto rw = request; rw["writable"] = true;
            const auto rwid = manager.dispatch(rw, owner).at("share_id").get<std::string>();
            check(share_done(manager, owner, id, rwid).at("read_only") == false, "write access is explicit");
            stop(manager, owner, id);
            check(share_done(manager, owner, id, rwid).at("state") == "ReleasedByVmStop", "confirmed VM cleanup releases attachment");
        }
        {
            Fixture pending;
            pending.block = true;
            Manager manager(state / L"pending", owner, runner(pending), {}, [&](const Json&, const Json& d) { return std::make_shared<FakeShare>(pending, d); });
            const auto id = start(manager, owner);
            const auto share_id = manager.dispatch({{"method", "share"}, {"id", id}, {"path", path_utf8(folder)}}, owner).at("share_id").get<std::string>();
            until([&] { return pending.entered.load(); }, "pending attach did not start");
            manager.dispatch({{"method", "stop"}, {"id", id}}, owner);
            check(!pending.stopped && manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state") == "Stopping", "stop waits for owned pending share call");
            pending.block = false;
            until([&] { return manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state") == "Stopped"; }, "deferred stop failed");
            check(share_done(manager, owner, id, share_id).at("state") == "ReleasedByVmStop", "pending attach cannot outlive stop");
        }
        {
            Fixture failed;
            failed.fail = true;
            Manager manager(state / L"failed", owner, runner(failed, false), {}, [&](const Json&, const Json& d) { return std::make_shared<FakeShare>(failed, d); });
            const auto id = start(manager, owner);
            const auto request = Json{{"method", "share"}, {"id", id}, {"path", path_utf8(folder)}};
            const auto share_id = manager.dispatch(request, owner).at("share_id").get<std::string>();
            check(share_done(manager, owner, id, share_id).at("state") == "NeedsReconcile", "failed Add keeps uncertainty");
            rejects([&] { manager.dispatch(request, owner); }, "failed Add is never silently retried");
            rejects([&] { manager.dispatch({{"method", "unshare"}, {"id", id}, {"share_id", share_id}}, owner); }, "uncertain pending Add cannot race a Remove");
            stop(manager, owner, id);
            check(share_done(manager, owner, id, share_id).at("state") == "NeedsReconcile", "unconfirmed VM cleanup preserves uncertainty");
            check(failed.destroyed == 0, "uncertain lifetime retains local pins until broker ends");
            check(!manager.idle(), "uncertain retained attachment is not an idle broker");
            rejects([&] { manager.dispatch({{"method", "shutdown"}}, owner); }, "normal shutdown cannot discard unresolved share pins");
        }
        {
            Fixture commit;
            commit.block = true;
            const auto root = state / L"commit";
            Manager manager(root, owner, runner(commit), {}, [&](const Json&, const Json& d) { return std::make_shared<FakeShare>(commit, d); });
            const auto id = start(manager, owner);
            const auto sid = manager.dispatch({{"method", "share"}, {"id", id}, {"path", path_utf8(folder)}}, owner).at("share_id").get<std::string>();
            until([&] { return commit.entered.load(); }, "commit fixture did not enter Add");
            const auto record = root / L"workspaces" / (wide(id) + L".json");
            Handle lock(CreateFileW(record.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
            check(static_cast<bool>(lock), "record locked before Add completion");
            commit.block = false;
            check(share_done(manager, owner, id, sid).at("state") == "NeedsReconcile" && commit.adds == 1,
                  "successful Add with failed state commit is uncertain");
            check(read_json(record).at("host_shares")[0].at("state") == "Attaching", "durable pre-call intent survives commit failure");
            check(commit.destroyed == 0, "successful but uncommitted attachment retains its handle");
            lock = Handle();
            stop(manager, owner, id);
            check(share_done(manager, owner, id, sid).at("state") == "ReleasedByVmStop", "stop resolves an uncommitted attachment");
        }
        {
            const auto id = new_id(), sid = new_id();
            const auto root = state / L"restart";
            fs::create_directories(root / L"workspaces");
            write_new_json(root / L"workspaces" / (wide(id) + L".json"),
                {{"kind", "dbi.workspace"}, {"schema_version", 1}, {"id", id}, {"owner_sid", owner}, {"state", "Running"},
                 {"container_id", new_id()}, {"host_shares", Json::array({{{"id", sid}, {"state", "Attached"}}})}});
            Manager manager(root, owner, runner(f), {}, factory);
            check(manager.dispatch({{"method", "status"}, {"id", id}}, owner).at("state") == "NeedsReconcile", "restart does not adopt runtime");
            check(share_done(manager, owner, id, sid).at("state") == "NeedsReconcile", "restart does not infer attachment or removal");
            rejects([&] { manager.dispatch({{"method", "unshare"}, {"id", id}, {"share_id", sid}}, owner); }, "record alone does not authorize platform mutation");
        }
        std::cout << "All folder policy/lifetime checks passed.\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
