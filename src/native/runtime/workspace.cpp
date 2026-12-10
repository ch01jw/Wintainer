#include "runtime/workspace.hpp"
#include "runtime/layer_census.hpp"
#include "runtime/egress_proxy.hpp"
#include "runtime/workspace_image.hpp"
#include "runtime/image_retire.hpp"
#include "runtime/workspace_reconcile.hpp"
#include <objbase.h>
#include <algorithm>
#include <set>
#include <cctype>

namespace dbi::workspace {
bool valid_id(std::string_view id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) return false;
    }
    return true;
}
std::string new_id() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) throw Error("id_failed", "Could not allocate a workspace ID");
    wchar_t text[40]{};
    if (StringFromGUID2(id, text, 40) != 39) throw Error("id_failed", "Could not format a workspace ID");
    auto result = utf8(std::wstring_view(text + 1, 36));
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}
bool terminal(std::string_view state) {
    return state == "Stopped" || state == "Failed" || state == "NeedsReconcile";
}
bool valid_kept_name(std::string_view name) {
    if (name.empty() || name.size() > 32 || name.front() == '-' || name.front() == '_') return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}
namespace {
constexpr size_t kKeptLimit = 64;
constexpr std::wstring_view kKeptPrefix = L"vm-";
// Whether root\kept is there. It must be an ordinary directory: through a link, records would be read, written
// and deleted somewhere else. Throws otherwise, and when it cannot be looked at.
bool kept_folder_there(const fs::path& root) {
    const auto attributes = GetFileAttributesW((root / L"kept").c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
        throw Error("kept_records_unreadable", "Cannot inspect the kept VM records: " + hex_code(error));
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_record", "The kept VM folder must be an ordinary directory");
    return true;
}
// The names of the kept VM records in root\kept, sorted; throws when the folder cannot be listed.
std::vector<std::string> kept_names(const fs::path& root) {
    std::vector<std::string> names;
    const auto directory = root / L"kept";
    if (!kept_folder_there(root)) return names;
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto file = item.path().filename().native();
        if (item.path().extension() != L".json" || !file.starts_with(kKeptPrefix)) continue;
        const auto name = utf8(file.substr(kKeptPrefix.size(), file.size() - kKeptPrefix.size() - 5));
        if (!valid_kept_name(name)) continue;
        if (names.size() >= 4 * kKeptLimit) throw Error("record_limit", "Too many kept VM records");
        names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    return names;
}
Json read_kept_file(const fs::path& root, const std::string& name) {
    if (!kept_folder_there(root)) return nullptr;
    const auto path = root / L"kept" / (std::wstring(kKeptPrefix) + wide(name) + L".json");
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return nullptr;
        throw Error("kept_records_unreadable", "Cannot read the kept VM record: " + hex_code(error));
    }
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("unsafe_record", "Kept VM records must be ordinary files");
    Json kept;
    bool matches = false;
    try {
        kept = read_json(path);
        matches = kept.is_object() && kept.value("kind", "") == "dbi.kept-vm" && kept.value("schema_version", 0) == 1 &&
                  kept.value("name", "") == name && kept.contains("state") && kept["state"].is_string();
    } catch (const Error&) {
        throw;
    } catch (const std::exception&) {
        // Not JSON, or a field of another type.
        throw Error("invalid_record", "The kept VM record cannot be read");
    }
    if (!matches) throw Error("invalid_record", "The kept VM record does not match its name");
    return kept;
}
std::string kept_text(const Json& value, const char* key) {
    return value.is_object() && value.contains(key) && value[key].is_string() ? value[key].get<std::string>() : std::string();
}
}  // namespace
// What the kept VM of an ended workspace becomes (settle_kept's `to`), from that workspace's record alone.
//   settled by a reconcile: what the reconcile found (record.kept.settled_as).
//   Stopped or Failed: the lifetime said whether it held a storage back (storage_kept); otherwise the workspace
//     left nothing of its own (drop: a new kept VM never came to be, a resumed one is as it was).
//   NeedsReconcile: unknown until the reconcile, unless the workspace never asked for a VM. The container's id is
//     on record before CmsCreateContainer (cms_lifetime.cpp), so a record without one has no VM: a resumed kept
//     VM's disk is as it was, and a new kept VM without a storage has nothing to keep.
std::string kept_target(const Json& record) {
    const auto kept = record.contains("kept") && record["kept"].is_object() ? record["kept"] : Json::object();
    if (record.value("state", std::string()) != "NeedsReconcile") {
        if (const auto settled = kept_text(kept, "settled_as"); !settled.empty()) return settled;
        return record.value("storage_kept", false) ? "stopped" : "drop";
    }
    if (!kept_text(record, "container_id").empty()) return "needs_reconcile";
    // No VM id: no VM was asked for. A storage id without one is not what this build writes (both come with one
    // event). Such a record is not read as "nothing was made": its kept VM waits. The reconcile does not close
    // it either (it asks for both ids: record_identity_incomplete): a known gap, not a path of this build.
    return kept_text(record, "storage_id").empty() ? "drop" : "needs_reconcile";
}
std::string kept_after_reconcile(const std::string& settled_state, const std::string& storage_outcome, bool resumed, bool ever_ran) {
    // The disk was left as it is.
    if (storage_outcome == "kept") return "stopped";
    // No VM was ever asked for, or Windows no longer has the disk of a new kept VM that never ran: nothing of
    // this workspace's own is lost (a resumed kept VM whose disk is gone is lost, whatever this start did).
    if (settled_state == "Failed" || (!resumed && !ever_ran)) return "drop";
    return "lost";
}
Json read_kept_records(const fs::path& root) {
    Json rows = Json::array();
    for (const auto& name : kept_names(root)) {
        try {
            auto kept = read_kept_file(root, name);
            if (!kept.is_null()) rows.push_back(std::move(kept));
        } catch (const Error& error) {
            rows.push_back({{"name", name}, {"error", error.code()}});
        } catch (const std::exception&) {
            rows.push_back({{"name", name}, {"error", "kept_record_unreadable"}});
        }
    }
    return rows;
}

namespace {
EgressStarter& egress_starter() {
    static EgressStarter starter;
    return starter;
}
Json egress_counters(const runtime::egress::Counters& c) {
    return {{"accepted", c.accepted}, {"allowed", c.allowed}, {"refused", c.refused}, {"failed", c.failed},
            {"over_limit", c.over_limit}, {"rate_limited", c.rate_limited}, {"audit_dropped", c.audit_dropped},
            {"audit_dropped_refused", c.audit_dropped_refused}, {"active", c.active}};
}
}  // namespace

void set_egress_starter_for_tests(EgressStarter starter) { egress_starter() = std::move(starter); }

namespace {
constexpr uint64_t kNoHostMemoryOverride = UINT64_MAX;
std::atomic<uint64_t>& host_memory_override() {
    static std::atomic<uint64_t> mb{kNoHostMemoryOverride};
    return mb;
}
}  // namespace

uint64_t host_memory_mb() {
    if (const auto fixed = host_memory_override().load(); fixed != kNoHostMemoryOverride) return fixed;
    uint64_t visible = 0;
    uint64_t installed = 0;
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) visible = status.ullTotalPhys / (1024ull * 1024ull);
    ULONGLONG kilobytes = 0;
    if (GetPhysicallyInstalledSystemMemory(&kilobytes)) installed = kilobytes / 1024ull;
    return std::max(visible, installed);
}
void require_memory_fits_host(int64_t memory_mb) {
    const auto host = host_memory_mb();
    if (host != 0 && memory_mb > 0 && static_cast<uint64_t>(memory_mb) > host)
        throw Error("memory_exceeds_host", "memory_mb " + std::to_string(memory_mb) + " is more than this PC's memory (" +
                                               std::to_string(host) + " MB)");
}
void set_host_memory_mb_for_tests(std::optional<uint64_t> mb) { host_memory_override() = mb.value_or(kNoHostMemoryOverride); }

void validate_action(const Json& action) {
    if (!action.is_object() || !action.contains("cmd") || !action["cmd"].is_string())
        throw Error("invalid_action", "Guest action needs a cmd");
    const auto cmd = action["cmd"].get<std::string>();
    const std::map<std::string, std::vector<std::string>> fields{
        {"info", {"cmd"}}, {"display", {"cmd"}}, {"windows", {"cmd"}}, {"capture", {"cmd"}},
        {"click", {"cmd", "x", "y"}}, {"move", {"cmd", "x", "y"}},
        {"type", {"cmd", "text"}}, {"key", {"cmd", "vk", "down"}}, {"run", {"cmd", "exe"}},
        {"viewer_credential", {"cmd"}}, {"viewer_logoff", {"cmd"}}, {"viewer_detach", {"cmd"}},
        // The logged-on desktop handed to another VM (D-20261104-04): the console account's session is
        // logged off; once the guest reports it gone, the broker frees this workspace's desktop slot.
        {"console_logoff", {"cmd"}},
        // The logged-on desktop by the guest's own console logon (D-20261105-03 (b)): like a viewer
        // credential, only under this workspace's current viewer claim (control checks claim_id).
        {"console_logon", {"cmd"}},
        // Agent protocol 3 (GuestControl refuses them for an older agent): screen-only input and the
        // VM's clipboard. click may also carry count 2 (a double click).
        {"scroll", {"cmd", "x", "y", "delta"}}, {"drag", {"cmd", "x", "y", "x2", "y2"}},
        {"keys", {"cmd", "vks"}}, {"clipboard_set", {"cmd", "text"}}, {"clipboard_get", {"cmd"}},
        // Network mode "proxy" (D-20261103-05): the guest starts its 127.0.0.1 relay and points the machine's
        // proxy settings at it. The broker accepts it only for a proxy workspace whose listener runs.
        {"network", {"cmd"}},
        // A folder shared with this workspace (workspace share) as C:\Users\Public\Desktop\<name> in the guest.
        // The broker accepts only a share of this workspace that is attached.
        {"mount", {"cmd", "share", "name"}},
        // Work the guest starts and the host reads back later (guest/WorkspaceAgent/guest_jobs.hpp): a program
        // whose output and exit code are wanted, a copy through a share of this workspace, and their state.
        {"exec_start", {"cmd", "line"}}, {"copy_start", {"cmd", "share", "direction", "name", "path"}},
        {"job_status", {"cmd", "job_id"}}, {"job_kill", {"cmd", "job_id"}}, {"job_release", {"cmd", "job_id"}}};
    if (!fields.contains(cmd)) throw Error("invalid_action", "Unsupported guest action");
    // The job family's optional fields, with the same limits the guest applies.
    const auto optional_text = [&](const char* key, size_t limit) {
        if (!action.contains(key)) return;
        if (!action[key].is_string() || action[key].get_ref<const std::string&>().size() > limit ||
            action[key].get_ref<const std::string&>().find('\0') != std::string::npos)
            throw Error("invalid_action", std::string(key) + " must be text within its limit");
        (void)wide(action[key].get<std::string>());
    };
    const auto bounded_number = [&](const char* key, uint64_t maximum, bool required) {
        if (!action.contains(key)) {
            if (required) throw Error("invalid_action", std::string("Missing guest action field: ") + key);
            return;
        }
        const auto& value = action[key];
        if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<int64_t>() < 0) || value.get<uint64_t>() > maximum)
            throw Error("invalid_action", std::string(key) + " must be a whole number within its limit");
    };
    // A start may carry the caller's own token (a repeated start with it names the same job): letters, digits, '-'.
    if ((cmd == "exec_start" || cmd == "copy_start") && action.contains("token")) {
        if (!action["token"].is_string()) throw Error("invalid_action", "token must be text");
        const auto& token = action["token"].get_ref<const std::string&>();
        if (token.empty() || token.size() > 64 ||
            token.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos)
            throw Error("invalid_action", "token must be 1 to 64 letters, digits or '-'");
    }
    if (cmd == "exec_start") {
        if (!action.contains("line") || !action["line"].is_string() || action["line"].get_ref<const std::string&>().empty())
            throw Error("invalid_action", "exec_start needs a command line");
        optional_text("line", 8192);
        optional_text("cwd", 1024);
        bounded_number("wait_ms", 1500, false);
    } else if (cmd == "copy_start") {
        if (!action.contains("share") || !action["share"].is_string() || !valid_id(action["share"].get<std::string>()))
            throw Error("invalid_action", "copy_start needs the canonical id of a share of this workspace");
        if (!action.contains("direction") || !action["direction"].is_string() ||
            (action["direction"].get<std::string>() != "to_vm" && action["direction"].get<std::string>() != "from_vm"))
            throw Error("invalid_action", "copy_start direction is to_vm or from_vm");
        for (const auto* key : {"name", "path"}) {
            if (!action.contains(key) || !action[key].is_string() || action[key].get_ref<const std::string&>().empty())
                throw Error("invalid_action", "copy_start needs a name in the share and a path in the VM");
            optional_text(key, 1024);
        }
        const auto& leaf = action["name"].get_ref<const std::string&>();
        if (leaf.find_first_of(std::string("\\/:*?\"<>|\0", 10)) != std::string::npos || leaf == "." || leaf == "..")
            throw Error("invalid_action", "copy_start name must be one file name in the share");
    } else if (cmd == "job_status" || cmd == "job_kill" || cmd == "job_release") {
        bounded_number("job_id", (uint64_t{1} << 53) - 1, true);
        if (cmd == "job_status") {
            bounded_number("stdout_offset", (uint64_t{1} << 53) - 1, false);
            bounded_number("stderr_offset", (uint64_t{1} << 53) - 1, false);
            bounded_number("max_bytes", 192 * 1024, false);
            bounded_number("wait_ms", 1500, false);
        }
    }
    // hwnd+pid name one guest window (from "windows"). Only commands with a
    // window form accept them; the guest then refuses rather than falls back.
    const bool windowed = cmd == "capture" || cmd == "click" || cmd == "type" || cmd == "key";
    const bool targeted = action.contains("hwnd") || action.contains("pid");
    // Freshness of coordinates (P2-GUI-05). epoch: the display_epoch of the screen capture a screen
    // click/move's coordinates come from. frame_width/frame_height: the size of the window capture a
    // window click's coordinates come from. The guest refuses the input once the screen or the window
    // has changed; the caller captures again. Positive integers, signed or unsigned like hwnd/pid.
    const auto positive = [&](const char* key, uint64_t maximum, const char* message) {
        const auto& value = action[key];
        if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<int64_t>() <= 0) ||
            value.get<uint64_t>() == 0 || value.get<uint64_t>() > maximum)
            throw Error("invalid_action", message);
    };
    const bool epoched = (cmd == "click" || cmd == "move" || cmd == "scroll" || cmd == "drag") && action.contains("epoch");
    if (epoched) {
        if (targeted) throw Error("invalid_action", "A window-targeted action takes no display epoch");
        positive("epoch", (uint64_t{1} << 53) - 1, "Display epoch must be a positive integer below 2^53");
    }
    const bool framed = cmd == "click" && (action.contains("frame_width") || action.contains("frame_height"));
    if (framed) {
        if (!targeted) throw Error("invalid_action", "Only a window-targeted click names a frame size");
        if (!action.contains("frame_width") || !action.contains("frame_height"))
            throw Error("invalid_action", "A frame size needs both frame_width and frame_height");
        positive("frame_width", 16384, "Frame size must be a positive integer up to 16384");
        positive("frame_height", 16384, "Frame size must be a positive integer up to 16384");
    }
    // Protocol 3 options: a double click (screen only) and a horizontal wheel.
    const bool counted = cmd == "click" && action.contains("count");
    if (counted) {
        if (targeted) throw Error("invalid_action", "A window-targeted click takes no count");
        const auto& value = action["count"];
        if (!value.is_number_integer() || value.get<int64_t>() < 1 || value.get<int64_t>() > 2)
            throw Error("invalid_action", "Click count must be 1 or 2");
    }
    // The right button (2026-12-03): a single screen click only (a context menu). GuestControl's --click X Y right.
    const bool buttoned = cmd == "click" && action.contains("button");
    if (buttoned) {
        if (targeted) throw Error("invalid_action", "A window-targeted click takes no button");
        if (!action["button"].is_string() || (action["button"].get<std::string>() != "left" && action["button"].get<std::string>() != "right"))
            throw Error("invalid_action", "Click button must be left or right");
        if (counted && action["button"].get<std::string>() == "right" && action["count"].get<int64_t>() == 2)
            throw Error("invalid_action", "A right click is a single click");
    }
    const bool sideways = cmd == "scroll" && action.contains("horizontal");
    if (sideways && !action["horizontal"].is_boolean()) throw Error("invalid_action", "horizontal must be boolean");
    for (const auto& [key, value] : action.items()) {
        if (epoched && key == "epoch") continue;
        if (framed && (key == "frame_width" || key == "frame_height")) continue;
        if ((counted && key == "count") || (sideways && key == "horizontal") || (buttoned && key == "button")) continue;
        if (cmd == "mount" && key == "file") continue;  // optional: one file in the share (checked below)
        // The job family's optional fields (checked above).
        if (cmd == "exec_start" && (key == "cwd" || key == "wait_ms" || key == "token")) continue;
        if (cmd == "copy_start" && key == "token") continue;
        if (cmd == "job_status" && (key == "stdout_offset" || key == "stderr_offset" || key == "max_bytes" || key == "wait_ms")) continue;
        // viewer_credential may name the console account (D-20261029-01); nothing else.
        if (cmd == "viewer_credential" && key == "account") {
            if (!value.is_string() || value.get<std::string>() != "console")
                throw Error("invalid_action", "viewer_credential account must be \"console\"");
            continue;
        }
        // console_logon may say that the caller takes a Windows part the guest has no analyzed row for
        // (D-20261129-01): a boolean, and the guest refuses such a part without it. A viewer credential never may.
        if (cmd == "console_logon" && key == "accept_unverified_part") {
            if (!value.is_boolean()) throw Error("invalid_action", "accept_unverified_part must be boolean");
            continue;
        }
        if (windowed && (key == "hwnd" || key == "pid")) continue;
        if (std::find(fields.at(cmd).begin(), fields.at(cmd).end(), key) == fields.at(cmd).end())
            throw Error("invalid_action", "Unexpected guest action field");
    }
    for (const auto& key : fields.at(cmd))
        if (!action.contains(key)) throw Error("invalid_action", "Missing guest action field: " + key);
    if (targeted) {
        if (!action.contains("hwnd") || !action.contains("pid"))
            throw Error("invalid_action", "Guest window target needs both hwnd and pid");
        for (const auto* key : {"hwnd", "pid"}) {
            const auto& value = action[key];
            if (!value.is_number_unsigned() && !(value.is_number_integer() && value.get<int64_t>() > 0))
                throw Error("invalid_action", "Guest window target must be a positive integer");
            const auto number = value.get<uint64_t>();
            if (!number || (std::string_view(key) == "pid" && number > 0xFFFFFFFFull))
                throw Error("invalid_action", "Guest window target out of range");
        }
    }
    if (cmd == "click" || cmd == "move" || cmd == "key" || cmd == "scroll" || cmd == "drag") {
        const auto keys = cmd == "key" ? std::vector<std::string>{"vk"}
                        : cmd == "drag" ? std::vector<std::string>{"x", "y", "x2", "y2"} : std::vector<std::string>{"x", "y"};
        for (const auto& key : keys) {
            if (!action[key].is_number_integer()) throw Error("invalid_action", "Guest input coordinate/key must be an integer");
            const auto value = action[key].get<int64_t>();
            if (value < 0 || value > (cmd == "key" ? 255 : 32767))
                throw Error("invalid_action", "Guest input value out of range");
        }
    }
    if (cmd == "scroll") {
        // Wheel detents: nonzero, at most 30 either way (positive away from the user, or right).
        const auto& delta = action["delta"];
        if (!delta.is_number_integer() || delta.get<int64_t>() == 0 || delta.get<int64_t>() < -30 || delta.get<int64_t>() > 30)
            throw Error("invalid_action", "Scroll delta must be a nonzero integer from -30 to 30");
    }
    if (cmd == "mount") {
        if (!action["share"].is_string() || !valid_id(action["share"].get<std::string>()))
            throw Error("invalid_action", "mount needs the canonical id of a share of this workspace");
        if (!action["name"].is_string()) throw Error("invalid_action", "mount needs a name");
        const auto& name = action["name"].get_ref<const std::string&>();
        // The guest checks the full rule (one readable path component); here only what never can be one.
        if (name.empty() || name.size() > 256 || name.find_first_of(std::string("\\/:*?\"<>|\0", 10)) != std::string::npos ||
            name == "." || name == "..")
            throw Error("invalid_action", "mount name must be one file name (no \\ / : * ? \" < > |)");
        (void)wide(name);
        if (action.contains("file")) {
            if (!action["file"].is_string()) throw Error("invalid_action", "mount file must be a file name");
            const auto& file = action["file"].get_ref<const std::string&>();
            if (file.empty() || file.size() > 256 || file.find_first_of(std::string("\\/:*?\"<>|\0", 10)) != std::string::npos ||
                file == "." || file == "..")
                throw Error("invalid_action", "mount file must be one file name in the share");
            (void)wide(file);
        }
    }
    if (cmd == "keys") {
        // A chord: 1-6 distinct virtual-key codes, pressed in order and released in reverse.
        const auto& vks = action["vks"];
        if (!vks.is_array() || vks.empty() || vks.size() > 6) throw Error("invalid_action", "vks must list 1 to 6 keys");
        std::vector<int64_t> seen;
        for (const auto& vk : vks) {
            if (!vk.is_number_integer() || vk.get<int64_t>() < 1 || vk.get<int64_t>() > 254)
                throw Error("invalid_action", "vks entries must be virtual-key codes 1 to 254");
            if (std::find(seen.begin(), seen.end(), vk.get<int64_t>()) != seen.end())
                throw Error("invalid_action", "vks must not repeat a key");
            seen.push_back(vk.get<int64_t>());
        }
        // Win+L locks the session the automation works in (the agent refuses it too).
        const auto has = [&](int64_t key) { return std::find(seen.begin(), seen.end(), key) != seen.end(); };
        if ((has(0x5B) || has(0x5C)) && has('L'))
            throw Error("invalid_action", "Win+L would lock the session the automation works in");
    }
    if (cmd == "key" && !action["down"].is_boolean()) throw Error("invalid_action", "down must be boolean");
    if (cmd == "type" || cmd == "run" || cmd == "clipboard_set") {
        const auto& value = action[cmd == "run" ? "exe" : "text"];
        if (!value.is_string()) throw Error("invalid_action", "Guest text must be a string");
        const auto& text = value.get_ref<const std::string&>();
        if (text.empty() || text.size() > 16384 || text.find('\0') != std::string::npos)
            throw Error("invalid_action", "Guest text is empty or too large");
        // A targeted type is posted one WM_CHAR per UTF-16 unit; the guest caps
        // that at 4096 to stay under the window's posted-message quota. Refuse
        // here, before a guest command is started.
        if (wide(text).size() > (targeted && cmd == "type" ? 4096u : 16384u))
            throw Error("invalid_action", "Guest text exceeds the window input limit");
    }
}
Manager::Manager(fs::path root, std::string owner_sid, Runner runner, Controller controller, ShareFactory shares,
                 Reconciler reconciler)
    : root_(std::move(root)), owner_(std::move(owner_sid)), runner_(std::move(runner)), controller_(std::move(controller)),
      shares_(std::move(shares)), reconciler_(std::move(reconciler)) {
    if (!root_.is_absolute() || owner_.empty() || !runner_)
        throw Error("invalid_arguments", "Workspace root, owner and runner are required");
    fs::create_directories(root_ / L"workspaces");
    // An old record is evidence, not permission to adopt or kill a VM. We never
    // recover a live activity reference by matching a process name or HCS Owner.
    for (const auto& item : fs::directory_iterator(root_ / L"workspaces")) {
        if (item.path().extension() != L".json") continue;
        if (entries_.size() >= 4096) throw Error("record_limit", "Too many workspace records");
        if (!item.is_regular_file() || (GetFileAttributesW(item.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error("unsafe_record", "Workspace records must be ordinary files");
        auto record = read_json(item.path());
        const auto id = record.value("id", std::string());
        if (!valid_id(id) || item.path().stem() != wide(id) ||
            record.value("kind", "") != "dbi.workspace" || record.value("schema_version", 0) != 1 ||
            record.value("owner_sid", "") != owner_ || !record.contains("state") || !record["state"].is_string())
            throw Error("invalid_record", "Workspace record identity or owner does not match");
        bool changed = false;
        if (!terminal(record["state"].get<std::string>())) {
            record["state"] = "NeedsReconcile";
            record["automation_ready"] = false;
            record["cleanup_confirmed"] = false;
            record["error"] = {{"code", "broker_restarted"}, {"message", "Previous holder ended; resources have not been adopted or deleted"}};
            if (record.contains("host_shares") && record["host_shares"].is_array())
                for (auto& share : record["host_shares"])
                    if (share.is_object() && share.value("state", "") != "Detached" && share.value("state", "") != "Rejected")
                        share["state"] = "NeedsReconcile";
            changed = true;
            // Its kept VM, if it has one, waits for the same reconcile (which keeps the disk), unless the record
            // shows that no VM was ever asked for (kept_target).
            adopt_kept_identity(record);
            settle_kept(record, kept_target(record), "broker_restarted");
        }
        // The "creating" event is persisted before any runtime resource is requested (native_runner),
        // so a record without it and without a container or storage never reached creation. Also
        // filled in for records an earlier broker version marked without it.
        if (record["state"] == "NeedsReconcile" && !record.contains("runtime_creation")) {
            record["runtime_creation"] = record.value("creation_attempted", false) ||
                (record.contains("container_id") && !record["container_id"].is_null()) ||
                record.contains("storage_id") ? "attempted" : "not_attempted";
            changed = true;
        }
        // A listener lived only in the broker that wrote this record.
        if (record.contains("egress") && record["egress"].is_object() && record["egress"].value("listening", false)) {
            record["egress"]["listening"] = false;
            record["egress"]["ended_by"] = "broker_restarted";
            changed = true;
        }
        if (changed) persist(record);
        auto entry = std::make_unique<Entry>();
        entry->record = std::move(record);
        entries_.emplace(id, std::move(entry));
    }
}
Json Manager::reconcile(const Json& request) {
    // The VM of a record a previous broker left ended with that broker or the PC (lab 2026-11-01: gone
    // from HCS within 30 s of a broker kill), but its storage stays registered and keeps the image
    // layer from being retired. Settling is the stop that broker could not finish.
    const bool dry_run = request.value("dry_run", false);
    std::set<std::string> expected;
    if (!dry_run) {
        if (!request.contains("expect_storages") || !request["expect_storages"].is_array())
            throw Error("invalid_request", "Settling deletes storages; expect_storages must list the dry run's storages");
        for (const auto& id : request["expect_storages"]) {
            if (!id.is_string() || !valid_id(id.get<std::string>())) throw Error("invalid_request", "expect_storages must hold canonical GUIDs");
            expected.insert(id.get<std::string>());
        }
    }
    const Json options{{"dry_run", dry_run}, {"trial_unverified_build", request.value("trial_unverified_build", false)}};
    std::lock_guard serial(reconcile_mutex_);
    const auto started = GetTickCount64();
    const auto attempted = [](const Json& record) {
        return record.value("runtime_creation", "") == "attempted" || record.value("creation_attempted", false) ||
               (record.contains("container_id") && record["container_id"].is_string());
    };
    std::vector<std::pair<std::string, Json>> candidates;
    std::set<std::string> live_ids;  // container and storage ids of this broker's own records still in use
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, entry] : entries_) {
            auto& record = entry->record;
            if (record.value("state", "") == "NeedsReconcile") {
                // A new kept VM's record that still lacks the ids its kept record has takes them over first (in
                // a dry run too: it copies between the product's own two records and touches nothing else).
                if (adopt_kept_identity(record)) {
                    try { persist(record); } catch (const std::exception&) {}
                }
                candidates.emplace_back(id, record);
            } else if (!terminal(record.value("state", ""))) {
                for (const char* field : {"container_id", "storage_id"})
                    if (record.contains(field) && record[field].is_string()) live_ids.insert(record[field].get<std::string>());
                // A kept VM that is being started again: its disk is in use before the record's own storage_id says so.
                if (record.contains("kept"))
                    if (const auto disk = kept_text(record["kept"], "storage_id"); !disk.empty()) live_ids.insert(disk);
            }
        }
    }
    Json rows = Json::array();
    // Whether the kept VM a record names ever ran (it counts its starts; unknown counts as "ran"), and what to
    // say when that kept VM is not there for this record: the disk is left as it is either way, but no kept VM
    // names it then. Called with mutex_ held.
    const auto kept_side = [&](const Json& record, const std::string& id) {
        std::pair<bool, std::string> side{true, std::string()};
        try {
            const auto kept = read_kept(kept_text(record["kept"], "name"));
            const bool its_own = kept.is_object() && kept.value("workspace_id", "") == id;
            side.first = !its_own || kept.value("starts", 0) > 0;
            if (!its_own) side.second = kept.is_object() ? "names_another_workspace" : "missing";
        } catch (const std::exception&) { side.second = "unreadable"; }
        return side;
    };
    for (const auto& [id, snapshot] : candidates) {
        Json outcome;
        std::string settled_state;
        const auto storage = snapshot.contains("storage_id") && snapshot["storage_id"].is_string() ? snapshot["storage_id"].get<std::string>() : std::string();
        const auto container = snapshot.contains("container_id") && snapshot["container_id"].is_string() ? snapshot["container_id"].get<std::string>() : std::string();
        // 190 s: a record can take about 42 s (VM checks, a kernel debug disable of up to 10 s, the delete
        // confirmation of 30 s), and the client waits 240 s for the whole answer.
        const bool kept_snapshot = snapshot.contains("kept") && snapshot["kept"].is_object();
        if (GetTickCount64() - started > 190000) {
            outcome = {{"settled", false}, {"reason", "not_attempted_budget"}};
        } else if (kept_snapshot && kept_text(snapshot["kept"], "mode") == "resume" && container.empty() && storage.empty() &&
                   !snapshot.value("inspection_cleanup_unconfirmed", false)) {
            // A workspace that opened a kept VM again and never published a container id asked for no VM (the id
            // is on record before CmsCreateContainer, cms_lifetime.cpp). Nothing of its own exists, and the kept
            // VM's disk is as it was: the record only needs closing.
            outcome = Json{{dry_run ? "would_settle" : "settled", true}, {"reason", "kept_resume_created_nothing"}, {"storage", "kept"}};
            if (!dry_run) settled_state = "Failed";
        } else if (attempted(snapshot)) {
            if (live_ids.contains(storage) || live_ids.contains(container)) outcome = {{"settled", false}, {"reason", "identity_in_use"}};
            else {
                // The dry run's list pins which storages may be deleted. A storage the platform already removed
                // needs no deletion, so the reconciler settles that record without it (lab 2026-11-02: the
                // restart that applied a cumulative update removed the dead workspaces' disks itself).
                auto record_options = options;
                record_options["storage_expected"] = !storage.empty() && expected.contains(storage);
                // A kept VM's storage is its disk: the reconciler confirms the VM is gone and leaves it.
                record_options["keep_storage"] = snapshot.contains("kept") && snapshot["kept"].is_object();
                try { outcome = reconciler_ ? reconciler_(snapshot, record_options) : Json{{"settled", false}, {"reason", "no_reconciler"}}; }
                catch (const Error& error) { outcome = {{"settled", false}, {"error", {{"code", error.code()}, {"message", error.what()}}}}; }
                catch (const std::exception& error) { outcome = {{"settled", false}, {"error", {{"code", "reconcile_failed"}, {"message", error.what()}}}}; }
            }
            if (!dry_run && outcome.value("settled", false)) settled_state = "Stopped";
        } else if (snapshot.value("runtime_creation", "") == "not_attempted" && !snapshot.value("image_preparation_pending", false) &&
                   !snapshot.value("inspection_cleanup_unconfirmed", false)) {
            // Nothing was created and no image preparation is open: the record only needs closing.
            outcome = dry_run ? Json{{"would_settle", true}, {"reason", "nothing_created"}}
                              : Json{{"settled", true}, {"reason", "nothing_created"}};
            if (!dry_run) settled_state = "Failed";
        } else continue;  // an open image preparation is settled by its retirement, set-aside or a later prepare
        Json row{{"id", id}, {"created_at", snapshot.value("created_at", "")}, {"updated_at", snapshot.value("updated_at", "")},
                 {"storage_id", storage.empty() ? Json() : Json(storage)}, {"outcome", outcome}};
        if (dry_run) {
            if (kept_snapshot) {
                std::lock_guard lock(mutex_);
                if (const auto side = kept_side(snapshot, id); !side.second.empty()) row["kept_record"] = side.second;
            }
            rows.push_back(std::move(row));
            continue;
        }
        std::lock_guard lock(mutex_);
        auto& live = entries_.at(id)->record;
        if (live.value("state", "") != "NeedsReconcile") continue;
        // The record learned its ids while this ran without the lock (heal_kept took them over from the kept
        // record: a listing, an image retire, or a start that names that kept VM): what was decided for the earlier
        // picture is not applied; the next reconcile sees it as it is.
        if (kept_text(live, "storage_id") != storage || kept_text(live, "container_id") != container) {
            row["outcome"] = {{"settled", false}, {"reason", "record_changed"}};
            row["settled"] = false;
            rows.push_back(std::move(row));
            continue;
        }
        auto updated = live;
        // What the kept VM becomes: its disk was left as it is (stopped), Windows no longer has it (lost), or the
        // record never made anything (drop). Written into the record too, so that a kept record this could not
        // update is brought in line later (heal_kept).
        std::string kept_to, kept_note;
        if (!settled_state.empty() && live.contains("kept") && live["kept"].is_object()) {
            const auto side = kept_side(live, id);
            kept_note = side.second;
            kept_to = kept_after_reconcile(settled_state, outcome.value("storage", std::string()),
                                           kept_text(live["kept"], "mode") == "resume", side.first);
            updated["kept"]["settled_as"] = kept_to;
        }
        if (!settled_state.empty()) {
            updated["state"] = settled_state;
            updated["cleanup_confirmed"] = true;
            updated["automation_ready"] = false;
            if (updated.contains("host_shares") && updated["host_shares"].is_array())
                for (auto& share : updated["host_shares"])
                    if (share.is_object() && share.value("state", "") == "NeedsReconcile") share["state"] = "ReleasedByVmStop";
            updated["reconciled_by"] = {{"previous_broker_ended", outcome}, {"at", utc_now()}};
        } else updated["reconcile_attempt"] = outcome;
        updated["updated_at"] = utc_now();
        try { persist(updated); live = std::move(updated); }
        catch (const std::exception& error) {
            // The storage may already be gone; the next reconcile finds it absent and settles then.
            row["outcome"]["persist_error"] = error.what();
            settled_state.clear();
        }
        // (Unlike the dry run, only a row that is settled says how its kept record stood: the others say why they
        // were not settled, a record that could not be written included.)
        if (!settled_state.empty() && !kept_note.empty()) row["kept_record"] = kept_note;
        // The kept VM follows its record.
        if (!settled_state.empty() && !kept_to.empty()) {
            settle_kept(live, kept_to, "previous_broker_ended");
            row["kept"] = kept_text(live["kept"], "name");
        }
        row["settled"] = !settled_state.empty();
        rows.push_back(std::move(row));
    }
    return {{"dry_run", dry_run}, {"records", rows}};
}
// Records a previous broker left for a preparation of image_key that has since been resolved (its
// cut-off directory set aside, or the image prepared): their only open question is answered.
void Manager::settle_stale_preparations(const std::string& image_key, const std::string& by_id, const Json& reason) {
    for (auto& [other_id, other] : entries_) {
        auto& stale = other->record;
        if (other_id == by_id || image_key.empty() || stale.value("state", "") != "NeedsReconcile" ||
            stale.value("runtime_creation", "") != "not_attempted" ||
            (stale.contains("container_id") && !stale["container_id"].is_null()) ||
            stale.value("image_key", "") != image_key || !stale.value("image_preparation_pending", false) ||
            stale.value("inspection_cleanup_unconfirmed", false)) continue;
        auto settled = stale;
        settled["state"] = "Failed";
        settled["cleanup_confirmed"] = true;
        settled["image_preparation_pending"] = false;
        settled["reconciled_by"] = reason;
        settled["reconciled_by"]["by_workspace"] = by_id;
        settled["reconciled_by"]["at"] = utc_now();
        settled["updated_at"] = utc_now();
        try {
            persist(settled);
            stale = std::move(settled);
            // A new kept VM whose image preparation was all this record ever did never came to be.
            settle_kept(stale, "drop", "preparation_settled");
        }
        catch (const std::exception&) {}  // stays NeedsReconcile; a later retirement or prepare settles it
    }
}
Manager::~Manager() {
    // Normally reached only after an explicit idle shutdown. The defensive
    // destructor still joins every worker; no detached thread refers to us.
    { std::lock_guard lock(mutex_);
      for (auto& [id, entry] : entries_) { (void)id; entry->cancel.request_stop(); } }
    for (auto& [id, entry] : entries_) { (void)id; if (entry->share_worker.joinable()) entry->share_worker.join(); }
    for (auto& [id, entry] : entries_) { (void)id; entry->runtime_cancel.request_stop(); }
    for (auto& [id, entry] : entries_) { (void)id; if (entry->worker.joinable()) entry->worker.join(); }
    for (auto& [id, entry] : entries_) { (void)id; release_viewer_slot(entry->viewer_slot); }
}

HANDLE acquire_viewer_slot() {
    // A DACL that lets every local user synchronize on the mutex: the second
    // broker must be able to open it to learn that it is busy. Everyone gets
    // SYNCHRONIZE|MUTEX_MODIFY_STATE (ReleaseMutex only works for the owner anyway).
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, nullptr, FALSE))  // NULL DACL: unrestricted, see note below
        throw Error("viewer_slot_failed", "Could not build the viewer slot security descriptor: " + hex_code(GetLastError()));
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    // A NULL DACL on a mutex only lets others wait on it or (uselessly) try to
    // release a mutex they do not own; nothing confidential is reachable through it.
    HANDLE slot = CreateMutexW(&attributes, TRUE, kViewerSlotMutex);
    if (!slot) {
        const auto error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) throw Error("viewer_busy", "Another broker on this host holds the viewer session slot");
        throw Error("viewer_slot_failed", "Could not create the viewer slot mutex: " + hex_code(error));
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Not owned by us yet: take it only if nobody else holds it (an abandoned one counts as free).
        const auto waited = WaitForSingleObject(slot, 0);
        if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
            CloseHandle(slot);
            throw Error("viewer_busy", "Another broker on this host holds the viewer session slot");
        }
    }
    return slot;
}

void release_viewer_slot(HANDLE& slot) noexcept {
    if (!slot) return;
    ReleaseMutex(slot);  // fails harmlessly when a different thread acquired it; CloseHandle then abandons it with the thread
    CloseHandle(slot);
    slot = nullptr;
}
void Manager::persist(const Json& record) {
    const auto id = record.at("id").get<std::string>();
    if (!valid_id(id)) throw Error("invalid_record", "Invalid workspace ID");
    const auto destination = root_ / L"workspaces" / (wide(id) + L".json");
    if (fs::exists(destination)) {
        const auto old = read_json(destination);
        if (old.value("id", "") != id || old.value("owner_sid", "") != owner_)
            throw Error("record_owner_changed", "Refusing to replace a foreign workspace record");
    }
    const auto pending = root_ / L"workspaces" / (wide(id + "." + new_id()) + L".pending");
    write_new_json(pending, record);
    if (!MoveFileExW(pending.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw Error("record_commit_failed", "Could not atomically commit workspace state; pending record retained");
}
fs::path Manager::kept_file(const std::string& name) const {
    return root_ / L"kept" / (std::wstring(kKeptPrefix) + wide(name) + L".json");
}
Json Manager::read_kept(const std::string& name) const {
    if (!valid_kept_name(name)) throw Error("invalid_record", "Invalid kept VM name");
    auto kept = read_kept_file(root_, name);
    if (!kept.is_null() && kept.value("owner_sid", "") != owner_)
        throw Error("invalid_record", "The kept VM record belongs to another user");
    return kept;
}
void Manager::write_kept(Json kept) {
    const auto name = kept.at("name").get<std::string>();
    if (!valid_kept_name(name)) throw Error("invalid_record", "Invalid kept VM name");
    kept["updated_at"] = utc_now();
    fs::create_directories(root_ / L"kept");
    if (!kept_folder_there(root_)) throw Error("unsafe_record", "The kept VM folder could not be made");
    const auto pending = root_ / L"kept" / (std::wstring(kKeptPrefix) + wide(name + "." + new_id()) + L".pending");
    write_new_json(pending, kept);
    if (!MoveFileExW(pending.c_str(), kept_file(name).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw Error("record_commit_failed", "Could not atomically commit the kept VM record; pending record retained");
}
void Manager::erase_kept(const std::string& name) {
    if (!valid_kept_name(name)) throw Error("invalid_record", "Invalid kept VM name");
    if (!kept_folder_there(root_)) return;
    if (!DeleteFileW(kept_file(name).c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
        throw Error("record_commit_failed", "Could not remove the kept VM record: " + hex_code(GetLastError()));
}
void Manager::follow_kept(const Json& record, const std::string& phase) {
    const auto name = kept_text(record["kept"], "name");
    auto kept = read_kept(name);
    // Without its record a kept disk would be nobody's: the event fails, and the lifetime ends this VM (a storage
    // it created that never ran is deleted, one it opened is left as it was).
    if (kept.is_null() || kept.value("workspace_id", "") != record.value("id", ""))
        throw Error("kept_record_missing", "The kept VM's record no longer names this workspace");
    bool changed = false;
    const auto take = [&](const char* to, const char* from) {
        const auto value = kept_text(record, from);
        if (value.empty() || kept_text(kept, to) == value) return;
        kept[to] = value;
        changed = true;
    };
    // A resumed kept VM runs on its own disk and nothing else: the lifetime then ends this VM (it never deletes
    // a storage it opened).
    const auto own = kept_text(kept, "storage_id"), now = kept_text(record, "storage_id");
    if (kept_text(record["kept"], "mode") == "resume" && !own.empty() && !now.empty() && own != now)
        throw Error("kept_identity_changed", "The kept VM came up on another storage than its own");
    take("storage_id", "storage_id");
    take("layer_id", "layer_id");
    take("image_key", "image_key");
    take("image_id", "image_id");
    take("last_container_id", "container_id");
    if (phase == "running" && kept.value("state", "") != "running") {
        kept["state"] = "running";
        kept["last_started_at"] = utc_now();
        kept["starts"] = kept.value("starts", 0) + 1;
        changed = true;
    }
    if (changed) write_kept(std::move(kept));
}
void Manager::settle_kept(const Json& record, const std::string& to, const std::string& ended_by) noexcept {
    try {
        if (!record.contains("kept") || !record["kept"].is_object()) return;
        const auto name = kept_text(record["kept"], "name");
        if (!valid_kept_name(name)) return;
        auto kept = read_kept(name);
        if (kept.is_null() || kept.value("workspace_id", "") != record.value("id", "")) return;
        const bool resumed = kept_text(record["kept"], "mode") == "resume";
        // "drop": this workspace left no disk of its own. A new kept VM then never came to be; a resumed one's
        // disk was not touched.
        if (to == "drop" && !resumed) {
            // Not when the kept record names a disk that a cut-off workspace's record does not: the broker ended
            // between the two writes of one event and the ids could not be taken over (adopt_kept_identity).
            // The one record of that disk is not thrown away. While the workspace waits for its reconcile the
            // kept VM waits with it (the ids are asked for again then); once the workspace was closed without
            // them the kept VM is "stopped", and a start or a removal makes its own checks of the disk. A
            // workspace that ended in this broker's hands is believed: its lifetime released what it made.
            const auto disk = kept_text(kept, "storage_id");
            const auto state = record.value("state", std::string());
            const bool cut_off = state == "NeedsReconcile" || record.contains("reconciled_by");
            if (disk.empty() || disk == kept_text(record, "storage_id") || !cut_off) { erase_kept(name); return; }
            const std::string next = state == "NeedsReconcile" ? "needs_reconcile" : "stopped";
            if (kept.value("state", std::string()) == next) return;
            kept["state"] = next;
            if (next == "stopped") kept["last_stopped_at"] = utc_now();
            kept["ended_by"] = "workspace_record_without_the_disk";
            write_kept(std::move(kept));
            return;
        }
        kept["state"] = to == "drop" ? "stopped" : to;
        if (to != "needs_reconcile") kept["last_stopped_at"] = utc_now();
        kept["ended_by"] = ended_by;
        write_kept(std::move(kept));
    } catch (...) {}
}
Json Manager::heal_kept(Json kept) {
    if (!kept.is_object()) return kept;
    const auto state = kept_text(kept, "state");
    if (state != "creating" && state != "running" && state != "needs_reconcile") return kept;
    const auto found = entries_.find(kept_text(kept, "workspace_id"));
    if (found == entries_.end()) return kept;
    auto& record = found->second->record;
    if (!terminal(record.value("state", std::string()))) return kept;  // taken: its workspace has not ended
    // A cut-off workspace that still lacks the ids its kept record has takes them over now.
    if (record.value("state", std::string()) == "NeedsReconcile" && adopt_kept_identity(record)) {
        try { persist(record); } catch (const std::exception&) {}
    }
    const auto target = kept_target(record);
    if (target == state) return kept;
    settle_kept(record, target, "settled_late");
    return read_kept(kept_text(kept, "name"));
}
Json Manager::healed_kept_records() {
    Json rows = Json::array();
    for (const auto& name : kept_names(root_)) {
        Json row;
        try { row = heal_kept(read_kept(name)); }
        catch (const Error& error) { row = {{"name", name}, {"error", error.code()}}; }
        catch (const std::exception&) { row = {{"name", name}, {"error", "kept_record_unreadable"}}; }
        if (!row.is_null()) rows.push_back(std::move(row));
    }
    return rows;
}
bool Manager::adopt_kept_identity(Json& record) noexcept {
    try {
        if (!record.contains("kept") || !record["kept"].is_object() || kept_text(record["kept"], "mode") == "resume") return false;
        // event() writes the kept record first. Only a new kept VM: a resumed one's kept record names the VM of
        // an earlier run, and its disk is on record whatever this workspace wrote.
        const auto kept = read_kept(kept_text(record["kept"], "name"));
        if (!kept.is_object() || kept.value("workspace_id", "") != record.value("id", "")) return false;
        const auto take = [&](const char* to, const char* from) {
            const auto value = kept_text(kept, from);
            if (!kept_text(record, to).empty() || !valid_id(value)) return false;
            record[to] = value;
            return true;
        };
        const bool disk = take("storage_id", "storage_id");
        const bool vm = take("container_id", "last_container_id");
        const bool layer = take("layer_id", "layer_id");
        // A record with a storage or a VM asked the platform for something, whatever it noted before. A layer
        // alone says only that the image was prepared: such a record is still closed by the next preparation.
        if (disk || vm) record["runtime_creation"] = "attempted";
        return disk || vm || layer;
    } catch (...) { return false; }
}
Json Manager::kept_remove(const Json& request) {
    // Deletes a kept VM's disk and its record. The disk goes through the reconciler: the same checks as for a
    // storage a dead broker left (this root's image, its layer, the product's client, nothing built on it, its
    // last VM unknown to the platform, an observed build or the trial consent, no Windows Sandbox running),
    // then open by id, delete, and two lookups that agree it is gone. A disk Windows no longer has needs no
    // delete: the record goes whatever its image (absent_settles_unbound).
    if (!request.contains("name") || !request["name"].is_string() || !valid_kept_name(request["name"].get_ref<const std::string&>()))
        throw Error("invalid_request", "kept_remove needs the kept VM's name");
    for (const char* flag : {"dry_run", "trial_unverified_build"})
        if (request.contains(flag) && !request[flag].is_boolean())
            throw Error("invalid_request", std::string(flag) + " must be a boolean");
    const auto name = request["name"].get<std::string>();
    const bool dry_run = request.value("dry_run", false);
    // Never beside a reconcile or another removal: both ask the service about storages and may delete one.
    std::lock_guard serial(reconcile_mutex_);
    Json record;
    std::string storage;
    {
        std::lock_guard lock(mutex_);
        const auto kept = heal_kept(read_kept(name));
        if (kept.is_null()) throw Error("kept_not_found", "No kept VM named " + name);
        storage = kept_text(kept, "storage_id");
        for (const auto& [id, entry] : entries_) {
            (void)id;
            const auto& live = entry->record;
            if (terminal(live.at("state").get<std::string>())) continue;
            // By its name, or by the disk itself (a record copied under another name).
            const bool same_disk = !storage.empty() && (kept_text(live, "storage_id") == storage ||
                                                        (live.contains("kept") && kept_text(live["kept"], "storage_id") == storage));
            if ((live.contains("kept") && kept_text(live["kept"], "name") == name) || same_disk)
                throw Error("kept_in_use", "The kept VM " + name + " is running; stop it first");
        }
        if (!valid_id(storage)) {
            // Its first VM never got a disk: only the record exists.
            if (!dry_run) erase_kept(name);
            return {{"name", name}, {"dry_run", dry_run}, {"removed", !dry_run}, {"storage", "never_created"}};
        }
        if (!reconciler_) throw Error("no_reconciler", "This broker cannot delete a kept VM's disk");
        // The VM that last used the disk must be gone: its id came with the disk's own (the same event), so the
        // reconciler asks the platform about that very VM. A record without it settles only when the disk is
        // not registered at all.
        record = {{"container_id", kept_text(kept, "last_container_id")}, {"storage_id", storage},
                  {"layer_id", kept_text(kept, "layer_id")}, {"image_key", kept_text(kept, "image_key")}};
        if (!dry_run) kept_removing_.insert(name);  // no start takes it while its disk is being deleted
    }
    const Json options{{"dry_run", dry_run}, {"trial_unverified_build", request.value("trial_unverified_build", false)},
                       {"storage_expected", true}, {"absent_settles_unbound", true}};
    Json outcome;
    try { outcome = reconciler_(record, options); }
    catch (...) {
        std::lock_guard lock(mutex_);
        kept_removing_.erase(name);
        throw;
    }
    std::lock_guard lock(mutex_);
    kept_removing_.erase(name);
    const bool gone = !dry_run && outcome.value("settled", false);
    Json result{{"name", name}, {"dry_run", dry_run}, {"removed", gone}, {"storage_id", storage}, {"outcome", outcome}};
    if (dry_run) result["would_remove"] = outcome.value("would_settle", false);
    if (gone) {
        try { erase_kept(name); }
        catch (const Error& error) { result["record_error"] = {{"code", error.code()}, {"message", error.what()}}; result["removed"] = false; }
    }
    return result;
}
bool Manager::idle() const {
    std::lock_guard lock(mutex_);
    return kept_removing_.empty() && std::all_of(entries_.begin(), entries_.end(), [](const auto& pair) {
        return !pair.second->share_busy && pair.second->shares.empty() && terminal(pair.second->record.at("state").template get<std::string>());
    });
}
Json Manager::dispatch(const Json& request, std::string_view authenticated_sid) {
    if (authenticated_sid != owner_) throw Error("owner_mismatch", "The authenticated pipe user does not own this broker");
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string())
        throw Error("invalid_request", "Expected an object with a method");
    const auto method = request["method"].get<std::string>();
    const std::map<std::string, std::vector<std::string>> allowed{
        {"start", {"method", "memory_mb", "startup_timeout_ms", "preparation_timeout_ms", "label", "viewer", "trial_unverified_build", "network", "allow", "network_consent", "kernel_debug", "kernel_debug_consent", "allow_extra_image", "keep_as", "resume"}},
        {"kept_list", {"method"}}, {"kept_remove", {"method", "name", "dry_run", "trial_unverified_build"}},
        {"list", {"method"}}, {"status", {"method", "id"}}, {"stop", {"method", "id"}},
        {"ping", {"method"}}, {"shutdown", {"method"}}, {"control", {"method", "id", "action", "claim_id"}},
        {"shares", {"method", "id"}}, {"share", {"method", "id", "path", "writable"}},
        {"unshare", {"method", "id", "share_id"}},
        {"image_cleanup_plan", {"method", "image_key"}}, {"image_retire", {"method", "image_key", "dry_run", "expect_layer", "expect_rebuilt", "trial_unverified_build", "reconcile"}},
        {"viewer_session", {"method", "id", "active", "claim_id", "kept", "console_gone", "attached", "second_desktop", "console"}},
        {"reconcile", {"method", "dry_run", "trial_unverified_build", "expect_storages"}}};
    if (!allowed.contains(method)) throw Error("invalid_request", "Unknown workspace method");
    for (const auto& [key, value] : request.items()) {
        (void)value;
        const auto& fields = allowed.at(method);
        if (std::find(fields.begin(), fields.end(), key) == fields.end())
            throw Error("invalid_request", "Unexpected request field: " + key);
    }
    if (method == "reconcile") {
        // Takes the lock per record; the reconciler's HCS/CmService calls run without it.
        for (const char* flag : {"dry_run", "trial_unverified_build"})
            if (request.contains(flag) && !request[flag].is_boolean())
                throw Error("invalid_request", std::string(flag) + " must be a boolean");
        return reconcile(request);
    }
    // Takes the lock itself; the reconciler's HCS/CmService calls run without it.
    if (method == "kept_remove") return kept_remove(request);
    std::unique_lock lock(mutex_);
    if (method == "ping") return {{"kind", "dbi.broker"}, {"protocol", 1}, {"owner_sid", owner_}, {"pid", GetCurrentProcessId()}};
    if (method == "list") {
        Json rows = Json::array();
        for (const auto& [id, entry] : entries_) { (void)id; rows.push_back(entry->record); }
        return {{"workspaces", rows}};
    }
    if (method == "kept_list") {
        // The records as they are, plus whether a workspace of this broker runs the kept VM right now.
        auto rows = healed_kept_records();
        for (auto& row : rows) {
            const auto workspace = entries_.find(kept_text(row, "workspace_id"));
            row["workspace_state"] = workspace == entries_.end() ? Json(nullptr) : workspace->second->record.at("state");
            if (kept_removing_.contains(kept_text(row, "name"))) row["removing"] = true;
        }
        return {{"kept", rows}};
    }
    if (method == "image_cleanup_plan" || method == "image_retire") {
        if (!request.contains("image_key") || !request["image_key"].is_string() ||
            !valid_image_key(request["image_key"].get_ref<const std::string&>()))
            throw Error("invalid_image_key", "Use a lowercase 64-digit image key");
        const auto key = request["image_key"].get<std::string>();
        const auto started = GetTickCount64();
        if (method == "image_retire") {
            // Retirement deletes a service layer, so nothing of this root may be live while it runs:
            // the broker holds the root and this lock for the whole call.
            for (const auto& [id, entry] : entries_) {
                (void)id;
                if (entry->share_busy || !entry->shares.empty() || !terminal(entry->record.at("state").get<std::string>()))
                    throw Error("workspaces_active", "Stop each owned workspace before retiring an image");
            }
        }
        // A NeedsReconcile record whose runtime was never attempted has no resource but its image
        // preparation (I-84: the preparation timed out and the service removed its VM). Records
        // are loaded from disk and never resume, and this broker holds the root, so none of their
        // preparations is running: retirement plans as if they were settled. Only the records of
        // THIS image are settled for real, and only when its delete is confirmed - retirement is
        // their reconciliation.
        std::set<std::string> stale, settle;
        if (method == "image_retire")
            for (const auto& [id, entry] : entries_) {
                const auto& record = entry->record;
                if (record.value("state", "") == "NeedsReconcile" && record.value("runtime_creation", "") == "not_attempted" &&
                    (!record.contains("container_id") || record["container_id"].is_null())) {
                    stale.insert(id);
                    // Settled only when the image preparation is its sole open question.
                    if (record.value("image_key", "") == key && record.value("image_preparation_pending", false) &&
                        !record.value("inspection_cleanup_unconfirmed", false))
                        settle.insert(id);
                }
            }
        const auto flag = [&](const char* name) {
            if (!request.contains(name)) return false;
            if (!request[name].is_boolean()) throw Error("invalid_request", std::string(name) + " must be a boolean");
            return request[name].get<bool>();
        };
        // Settles this image's stale records after its layer is confirmed gone: a copy is
        // persisted first and only then becomes the live record.
        const auto settle_records = [&](Json& outcome, const std::string& layer_id) {
            Json settled = Json::array();
            for (const auto& id : settle) {
                auto record = entries_.at(id)->record;
                record["state"] = "Failed";
                record["cleanup_confirmed"] = true;
                record["image_preparation_pending"] = false;
                record["reconciled_by"] = {{"image_retirement", outcome.value("outcome", "")}, {"layer_id", layer_id}, {"at", utc_now()}};
                record["updated_at"] = utc_now();
                try {
                    persist(record);
                    entries_.at(id)->record = std::move(record);
                    settled.push_back(id);
                    settle_kept(entries_.at(id)->record, "drop", "image_retired");
                }
                catch (const Error& error) { outcome["settle_error"] = {{"id", id}, {"code", error.code()}}; }
            }
            outcome["settled_records"] = settled;
        };
        if (method == "image_retire" && flag("reconcile")) {
            auto marker = reconcile_retirement(root_ / L"images" / wide(key));
            if (marker.value("outcome", "") == "deleted") settle_records(marker, marker.value("layer_id", ""));
            return marker;
        }
        const auto snapshot = [&] {
            Json rows = Json::array();
            for (const auto& [id, entry] : entries_) {
                const bool settled = stale.contains(id);
                Json row{{"id", id}, {"state", settled ? Json("Failed") : entry->record.at("state")},
                    {"cleanup_confirmed", settled || entry->record.value("cleanup_confirmed", false)},
                    {"image_preparation_pending", !settled && entry->record.value("image_preparation_pending", false)}};
                row["runtime_creation"] = entry->record.value("runtime_creation", "unknown");
                for (const char* field : {"image_key", "layer_id"})
                    row[field] = entry->record.contains(field) && entry->record[field].is_string()
                        ? entry->record[field] : Json("");
                rows.push_back(std::move(row));
            }
            return rows;
        };
        const auto before = snapshot();
        // Keep start and preparation events excluded until all metadata handles
        // close. The planner refuses existing preparation BEFORE opening files.
        // Its bounded local reads cannot overlap this broker's cache writers.
        auto report = plan_image_cleanup(root_, key, before);
        const auto after = snapshot();
        report["workspace_references_after"] = cleanup_workspace_references(key, report["records"], after);
        report["references_changed"] = report["workspace_references"] != report["workspace_references_after"];
        if (report["references_changed"].get<bool>()) report["blockers"].push_back("references_changed");
        report["reference_scope"] = "This broker only; no lifetime reservation or system-wide reference proof";
        if (method == "image_cleanup_plan") return report;
        const auto refusals = retire_refusals(report);
        if (!refusals.empty()) {
            std::string joined;
            for (const auto& item : refusals) joined += (joined.empty() ? "" : ", ") + item;
            throw Error("image_retire_refused", "The cleanup plan has blockers retirement does not accept: " + joined);
        }
        const bool dry_run = flag("dry_run"), trial = flag("trial_unverified_build");
        // Kept VMs made on this image: their disks hang on its layer, so the image stays until they are removed.
        // A record that cannot be read counts (it may name this image). One its ended workspace left behind is
        // brought in line first, so that a new kept VM that never came to be does not hold the image.
        Json kept_here = Json::array();
        for (const auto& row : healed_kept_records())
            if (row.contains("error") || kept_text(row, "image_key") == key || kept_text(row, "image_key").empty())
                kept_here.push_back(row.value("name", std::string()));
        auto target = retire_target(report);
        // A build that failed ended its own call, but the worker of the step that failed may not have (a timeout
        // only stops the waiting): the dry run refuses too, so the launcher shows it before anyone confirms.
        if (report["records"][0].value("journal_failed_pair", false) && image_worker_running())
            throw Error("image_worker_running", "A servicing worker (cmimageworker or containerworker) is still running, so the "
                        "failed build may not have let go of its layer; try again when it has ended, or restart the PC");
        // The Windows Sandbox base is made with the build client's id too (user PC 2026-11-15), so the client check
        // does not tell it apart: what does is that its LayerMetadata.LayerId is the host recipe's own, which only
        // a record named after that descriptor could match. Such a record is refused outright.
        const auto platform_base = host_base_descriptor();
        if (!platform_base.empty() && target.at("record_id").get<std::string>() == platform_base)
            throw Error("retire_layer_is_platform_base", "The record names the Windows Sandbox base image; it is never retired");
        const auto layer_id = target.at("layer_id").get<std::string>();
        // The host identity the delete runs on: build, and the client/service binaries that
        // decide what the service deletes with the layer.
        // base_descriptor: what the platform-base refusal above compared with; null says it could not be read and
        // that refusal did not apply (the record's claims and the layer's own LayerId still decide).
        Json host{{"build_ubr", host_build_ubr()}, {"base_descriptor", platform_base.empty() ? Json(nullptr) : Json(platform_base)}};
        for (const auto* file : {L"cmclient.dll", L"CmService.dll"})
            host[utf8(file)] = file_identity(system_directory() / file);
        const bool observed = delete_observed_on(host["build_ubr"].get<std::string>());
        // A restart since the last claim was noted may have rebuilt part of the layer's chain (I-109);
        // an unreadable time counts as no restart, which keeps every unclaimed entry refused. The boot
        // time is wall clock minus ticks, so this is a supporting signal; the per-kind count of claimed
        // entries that are gone is what bounds what assess_retire_layer accepts.
        const auto boot = host_boot_filetime();
        target["host_restarted_since_build"] = booted_after(boot, target.value("claims_noted_last", std::string()));
        host["boot_filetime"] = boot;
        const auto assessment = assess_retire_layer(read_service_state(), layer_id, target.at("record_id").get<std::string>(),
                                                    target.at("claims"), layer_directory(layer_id),
                                                    target["host_restarted_since_build"].get<bool>());
        Json stale_ids = Json::array(), settle_ids = Json::array();
        for (const auto& id : stale) stale_ids.push_back(id);
        for (const auto& id : settle) settle_ids.push_back(id);
        if (dry_run)
            return {{"dry_run", true}, {"target", target}, {"assessment", assessment}, {"host", host},
                    {"delete_observed_on_this_build", observed}, {"plan_blockers", report["blockers"]},
                    {"planned_as_settled", stale_ids}, {"records_to_settle", settle_ids}, {"kept_vms", kept_here}};
        if (!kept_here.empty()) {
            std::string names;
            for (const auto& item : kept_here) names += (names.empty() ? "" : ", ") + item.get<std::string>();
            throw Error("kept_vms_on_image", "Kept VMs were made on this image and their disks hang on its layer: " + names +
                        ". Remove them first");
        }
        if (!observed && !trial)
            throw Error("delete_contract_unverified", "Layer deletion was not observed on this build; add --trial-unverified-build to accept that");
        if (!assessment["refusals"].empty())
            throw Error("image_retire_refused", "The service state refuses retirement: " + assessment["refusals"].dump());
        if (!request.contains("expect_layer") || !request["expect_layer"].is_string() ||
            request["expect_layer"].get<std::string>() != layer_id)
            throw Error("retire_expectation_mismatch", "--expect-layer must name the layer the dry run reported");
        // Entries accepted as rebuilt by the service go with the layer; the request names exactly the ones
        // the dry run reported (none when there were none) - shown to the person by the launcher before
        // they confirm - so a later restart or a deleted disk cannot widen what goes.
        std::set<std::string> rebuilt_now, rebuilt_expected;
        for (const auto& entry : assessment.value("rebuilt_by_service", Json::array())) rebuilt_now.insert(entry.value("id", std::string()));
        if (request.contains("expect_rebuilt")) {
            if (!request["expect_rebuilt"].is_array()) throw Error("invalid_request", "expect_rebuilt must be an array");
            for (const auto& id : request["expect_rebuilt"]) {
                if (!id.is_string() || !valid_id(id.get<std::string>())) throw Error("invalid_request", "expect_rebuilt holds an invalid id");
                rebuilt_expected.insert(id.get<std::string>());
            }
        } else if (!rebuilt_now.empty()) {
            throw Error("retire_expectation_mismatch", "The layer has entries the service rebuilt after a restart; --expect-rebuilt must list them");
        }
        if (request.contains("expect_rebuilt") && rebuilt_expected != rebuilt_now)
            throw Error("retire_expectation_mismatch", "--expect-rebuilt differs from the entries the service rebuilt");
        // One budget for the whole call; the client waits 240 s. Open/delete/close are RPCs
        // without their own limit, so a hung service shows up as the client's timeout.
        const auto spent = static_cast<DWORD>(std::min<ULONGLONG>(GetTickCount64() - started, 200000));
        auto outcome = retire_image(root_ / L"images" / wide(key), target, assessment, host, 200000 - spent);
        outcome["trial_unverified_build"] = !observed;
        outcome["plan_blockers"] = report["blockers"];
        outcome["planned_as_settled"] = stale_ids;
        const auto result = outcome.value("outcome", "");
        if (result == "deleted" || result == "already_absent") settle_records(outcome, layer_id);
        return outcome;
    }
    if (method == "shutdown") {
        for (const auto& [id, entry] : entries_) {
            (void)id;
            if (entry->share_busy || !entry->shares.empty() || !terminal(entry->record.at("state").get<std::string>()))
                throw Error("workspaces_active", "Stop each owned workspace before shutting down the broker");
        }
        return {{"shutdown", true}};
    }
    if (method == "start") {
        const auto number = [&](const char* key, int fallback, int lo, int hi) {
            if (!request.contains(key)) return fallback;
            if (!request[key].is_number_integer()) throw Error("invalid_request", std::string(key) + " must be an integer");
            const auto value = request[key].get<int64_t>();
            if (value < lo || value > hi)
                throw Error("invalid_request", std::string(key) + " is out of range (" + std::to_string(lo) + " to " + std::to_string(hi) + ")");
            return static_cast<int>(value);
        };
        const int memory = number("memory_mb", 2048, kWorkspaceMemoryMinMb, kWorkspaceMemoryMaxMb);
        // More than this PC has is refused here for every client, before a record, an image or a VM is made.
        require_memory_fits_host(memory);
        // Two budgets. Preparation (waiting for another start's preparation, inspection and a
        // first-time image build) has its own: a cold build took 403-604 s in the lab and once
        // ran out of a single 600 s budget shared with the VM start (I-103). The start budget
        // then begins when the image is ready, so a slow first preparation cannot consume it.
        const int timeout = number("startup_timeout_ms", 600000, 1000, 600000);
        const int preparation = number("preparation_timeout_ms", 3600000, 60000, 7200000);
        // viewer: prepare/boot the opt-in viewer image (listener + one-time account,
        // image contract 3) so `dbictl workspace viewer` can attach. Separate image key.
        if (request.contains("viewer") && !request["viewer"].is_boolean())
            throw Error("invalid_request", "viewer must be a boolean");
        const bool viewer = request.value("viewer", false);
        // Trial execution on a build without a verified contract (D-20261028-01): an explicit
        // per-request consent; the planner still decides whether the build is trial-eligible.
        if (request.contains("trial_unverified_build") && !request["trial_unverified_build"].is_boolean())
            throw Error("invalid_request", "trial_unverified_build must be a boolean");
        const bool trial = request.value("trial_unverified_build", false);
        // One more image beside other work folders' layers of this build (layer_census.hpp): an explicit
        // per-request choice, never a default.
        if (request.contains("allow_extra_image") && !request["allow_extra_image"].is_boolean())
            throw Error("invalid_request", "allow_extra_image must be a boolean");
        const bool allow_extra_image = request.value("allow_extra_image", false);
        // Kernel debugging (D-20261104-05): this VM alone boots with the kernel debugger on COM1, a named pipe
        // the platform creates for it. Off by default.
        if (request.contains("kernel_debug") && !request["kernel_debug"].is_boolean())
            throw Error("invalid_request", "kernel_debug must be a boolean");
        const bool kernel_debug = request.value("kernel_debug", false);
        // CmService turns two host-wide timeouts to infinite while a debug VM exists (code, I-148): an explicit
        // consent, as for network proxy.
        if (request.contains("kernel_debug_consent") && !request["kernel_debug_consent"].is_boolean())
            throw Error("invalid_request", "kernel_debug_consent must be a boolean");
        if (request.contains("kernel_debug_consent") && !kernel_debug)
            throw Error("invalid_request", "kernel_debug_consent belongs to kernel_debug");
        if (kernel_debug && !request.value("kernel_debug_consent", false))
            throw Error("kernel_debug_needs_consent", "kernel debug changes host-wide timeouts while its VM exists; it needs the explicit consent (--confirm-kernel-debug)");
        // A kept VM (workspace.hpp). keep_as: this start makes a new kept VM of that name. resume: this start
        // opens the kept VM of that name again; it must be stopped, and it runs on the image it was made on.
        std::string keep_as, resume;
        for (const char* field : {"keep_as", "resume"}) {
            if (!request.contains(field)) continue;
            if (!request[field].is_string() || !valid_kept_name(request[field].get_ref<const std::string&>()))
                throw Error("invalid_request", std::string(field) + " takes a kept VM name: 1 to 32 of a-z, 0-9, '-' and '_', starting with a letter or a digit");
            (std::string_view(field) == "keep_as" ? keep_as : resume) = request[field].get<std::string>();
        }
        if (!keep_as.empty() && !resume.empty()) throw Error("invalid_request", "keep_as and resume exclude each other");
        if ((!keep_as.empty() || !resume.empty()) && kernel_debug)
            throw Error("invalid_request", "A kept VM cannot be started with kernel debugging");
        std::string label;
        if (request.contains("label")) {
            if (!request["label"].is_string()) throw Error("invalid_request", "label must be a string");
            label = request["label"].get<std::string>();
            if (label.size() > 512 || label.find('\0') != std::string::npos)
                throw Error("invalid_request", "label exceeds its limit");
            (void)wide(label);
        }
        // Network (D-20261103-05): "none" (no NIC, as before) or "proxy" (no NIC; HTTPS CONNECT to the allow
        // list only, through this broker's egress listener for the VM). The list is stored normalized.
        std::string network = "none";
        Json allow = Json::array();
        if (request.contains("network")) {
            if (!request["network"].is_string()) throw Error("invalid_request", "network must be a string");
            network = request["network"].get<std::string>();
            if (network != "none" && network != "proxy") throw Error("invalid_request", "network must be none or proxy");
        }
        if (request.contains("allow")) {
            if (network != "proxy") throw Error("invalid_request", "allow belongs to network proxy");
            if (!request["allow"].is_array()) throw Error("invalid_request", "allow must be an array of strings");
            std::vector<std::string> entries;
            for (const auto& item : request["allow"]) {
                if (!item.is_string()) throw Error("invalid_request", "allow must be an array of strings");
                entries.push_back(item.get<std::string>());
            }
            std::string why;
            const auto rules = egress::parse_rules(entries, &why);
            if (!rules) throw Error("invalid_request", "allow: " + why);
            for (const auto& rule : *rules)
                allow.push_back((rule.subdomains ? "*." : "") + rule.host + ":" + std::to_string(rule.port));
        }
        if (network == "proxy" && allow.empty()) throw Error("invalid_request", "network proxy needs at least one allow entry");
        // The five-service HvSocket table of proxy mode was observed on L1 26300.9711 only (I-131): an explicit
        // consent, like a trial build's, until a build's qualification covers it.
        if (request.contains("network_consent") && !request["network_consent"].is_boolean())
            throw Error("invalid_request", "network_consent must be a boolean");
        if (network == "proxy" && !request.value("network_consent", false))
            throw Error("network_needs_consent", "network proxy needs the explicit consent (--confirm-network)");
        if (network == "proxy" && !viewer) throw Error("invalid_request", "network proxy needs the viewer image (viewer true)");
        const auto active = std::count_if(entries_.begin(), entries_.end(), [](const auto& p) {
            return !terminal(p.second->record.at("state").template get<std::string>());
        });
        if (active >= 16 || entries_.size() >= 4096) throw Error("workspace_limit", "Workspace capacity reached");
        // The host-wide timeouts are shared: stopping one debug VM removes them, so one at a time.
        // A kernel debug record left in NeedsReconcile without confirmed cleanup may still hold them too.
        // (Another root's broker is not visible here; host_effect says so.)
        if (kernel_debug && std::any_of(entries_.begin(), entries_.end(), [](const auto& p) {
                const auto& r = p.second->record;
                const auto state = r.at("state").template get<std::string>();
                return r.contains("kernel_debug") && (!terminal(state) || (state == "NeedsReconcile" && !r.value("cleanup_confirmed", false)));
            }))
            throw Error("kernel_debug_busy", "Another kernel debug workspace of this broker is active; stop it first");
        // The kept VM this start makes or opens. Checked before a record exists, so a refusal leaves nothing.
        Json kept_record, kept_work;
        if (!keep_as.empty()) {
            if (!heal_kept(read_kept(keep_as)).is_null())
                throw Error("kept_exists", "A kept VM named " + keep_as + " already exists; start that one, or remove it first");
            if (kept_names(root_).size() >= kKeptLimit) throw Error("kept_limit", "Too many kept VMs; remove one first");
        } else if (!resume.empty()) {
            kept_record = heal_kept(read_kept(resume));
            if (kept_record.is_null()) throw Error("kept_not_found", "No kept VM named " + resume);
            if (kept_removing_.contains(resume)) throw Error("kept_in_use", "The kept VM " + resume + " is being removed");
            const auto kept_state = kept_record.at("state").get<std::string>();
            if (kept_state == "needs_reconcile")
                throw Error("kept_needs_reconcile", "The kept VM " + resume + " was cut off while it ran; run the cleanup (reconcile) first, it keeps the disk");
            if (kept_state == "lost") throw Error("kept_lost", "Windows no longer has the disk of the kept VM " + resume + "; remove it");
            if (kept_state != "stopped") throw Error("kept_in_use", "The kept VM " + resume + " is already running");
            if (!valid_id(kept_text(kept_record, "storage_id")) || !valid_id(kept_text(kept_record, "layer_id")) ||
                !valid_image_key(kept_text(kept_record, "image_key")))
                throw Error("kept_record_incomplete", "The record of the kept VM " + resume + " does not name its disk and image; remove it");
            // Its image is the viewer image or the plain one: the start must ask for the same.
            if (kept_record.value("viewer", false) != viewer)
                throw Error("kept_viewer_mismatch", std::string("The kept VM ") + resume + " was made " +
                            (viewer ? "without" : "with") + " the viewer image; start it the same way");
            kept_work = {{"storage_id", kept_text(kept_record, "storage_id")}, {"layer_id", kept_text(kept_record, "layer_id")},
                         {"image_key", kept_text(kept_record, "image_key")}};
            // One VM per disk: not while a workspace that has not ended uses it under any name (a copied record).
            const auto disk = kept_work.at("storage_id").get<std::string>();
            for (const auto& [other_id, other] : entries_) {
                (void)other_id;
                const auto& live = other->record;
                if (terminal(live.at("state").get<std::string>())) continue;
                if (kept_text(live, "storage_id") == disk || (live.contains("kept") && kept_text(live["kept"], "storage_id") == disk))
                    throw Error("kept_in_use", "The disk of the kept VM " + resume + " is in use by a running workspace");
            }
        }
        const auto id = new_id();
        auto entry = std::make_unique<Entry>();
        // Until the image is ready the start is bounded by the preparation deadline; the
        // "prepared" event replaces startup_deadline_tick with the start deadline.
        const auto preparation_deadline = GetTickCount64() + static_cast<ULONGLONG>(preparation);
        entry->record = {{"kind", "dbi.workspace"}, {"schema_version", 1}, {"id", id},
                         {"owner_sid", owner_}, {"state", "Preparing"}, {"created_at", utc_now()},
                         {"updated_at", utc_now()}, {"memory_mb", memory}, {"startup_timeout_ms", timeout},
                         {"preparation_timeout_ms", preparation}, {"preparation_deadline_tick", preparation_deadline},
                         {"startup_deadline_tick", preparation_deadline}, {"deadline_phase", "preparation"},
                         {"deadline_mode", "cooperative; synchronous servicing/RPC cannot be forcibly interrupted"},
                         {"container_id", nullptr}, {"automation_ready", false}, {"cleanup_confirmed", false},
                         {"label", label}, {"network", network}, {"host_shares", Json::array()}, {"viewer", viewer},
                         {"trial_requested", trial}, {"trial_accepted", nullptr}};
        if (network == "proxy") {
            entry->record["network_allow"] = allow;
            entry->record["network_consent"] = true;
        }
        if (allow_extra_image) entry->record["allow_extra_image"] = true;
        if (!keep_as.empty()) entry->record["kept"] = {{"name", keep_as}, {"mode", "create"}};
        if (!resume.empty())
            entry->record["kept"] = {{"name", resume}, {"mode", "resume"}, {"storage_id", kept_work.at("storage_id")}};
        // The pipe name comes from the new workspace id, so it cannot collide with another VM's.
        const std::string kernel_debug_pipe = kernel_debug ? "dbi-kd-" + id : std::string();
        if (kernel_debug) {
            const std::string path = "\\\\.\\pipe\\" + kernel_debug_pipe;
            entry->record["kernel_debug"] = {{"transport", "serial COM1 named pipe"}, {"pipe", path},
                                             {"kd", "kd -k com:pipe,port=" + path + ",resets=0,reconnect"},
                                             {"consent", true},
                                             {"host_effect", "While this VM exists CmService sets BridgeServerConnectTimeout "
                                                             "(Containers/UtilityVm) and hns GnsRpcCallTimeout to infinite; "
                                                             "turning its debug configuration off at stop removes them (also for any other debug VM, "
                                                             "including one of another root)"}};
        }
        persist(entry->record); // durable intent BEFORE any resource creation
        auto* ptr = entry.get();
        entries_.emplace(id, std::move(entry));
        try {
            Json work{{"id", id}, {"memory_mb", memory}, {"startup_timeout_ms", timeout}, {"viewer", viewer},
                      {"trial_unverified_build", trial}, {"allow_extra_image", allow_extra_image}, {"network", network},
                      {"kernel_debug_pipe", kernel_debug_pipe},
                      {"preparation_deadline_tick", preparation_deadline},
                      // Its original meaning for runners with a single deadline (lab WorkspaceSmoke);
                      // native_runner sets its own start deadline when the image is ready.
                      {"startup_deadline_tick", GetTickCount64() + static_cast<ULONGLONG>(timeout)}};
            // The kept VM's record names this workspace before its worker exists: from here the kept VM is taken.
            if (!keep_as.empty()) {
                work["keep"] = true;
                write_kept({{"kind", "dbi.kept-vm"}, {"schema_version", 1}, {"name", keep_as}, {"owner_sid", owner_},
                            {"state", "creating"}, {"workspace_id", id}, {"created_at", utc_now()}, {"viewer", viewer},
                            {"starts", 0}});
            } else if (!resume.empty()) {
                work["keep"] = true;
                work["kept"] = kept_work;
                kept_record["state"] = "running";
                kept_record["workspace_id"] = id;
                kept_record["last_started_at"] = utc_now();
                kept_record["starts"] = kept_record.value("starts", 0) + 1;
                write_kept(kept_record);
            }
            ptr->worker = std::thread([this, id, work] { run(id, work); });
        } catch (...) {
            ptr->record["state"] = "Failed";
            ptr->record["error"] = {{"code", "worker_start_failed"}};
            // No worker exists: the kept VM this start took is given back (a new one never came to be).
            settle_kept(ptr->record, "drop", "failed");
            persist(ptr->record);
            throw;
        }
        return ptr->record;
    }
    if (!request.contains("id") || !request["id"].is_string() || !valid_id(request["id"].get<std::string>()))
        throw Error("invalid_request", "Expected a canonical workspace GUID");
    const auto id = request["id"].get<std::string>();
    const auto found = entries_.find(id);
    if (found == entries_.end()) throw Error("workspace_not_owned", "No workspace with that ID belongs to this broker");
    auto& entry = *found->second;
    if (method == "shares")
        return {{"workspace_id", id}, {"state", entry.record.at("state")}, {"operation_pending", entry.share_busy},
                {"shares", entry.record.at("host_shares")}};
    if (method == "share" || method == "unshare") {
        if (!shares_) throw Error("share_unavailable", "No folder sharing backend is configured");
        if (entry.record["state"] != "Running" || entry.cancel.stop_requested() || entry.record["container_id"].is_null())
            throw Error("workspace_not_running", "Sharing requires this broker's live owned workspace");
        if (entry.share_busy) throw Error("share_busy", "A folder operation is pending; inspect workspace shares");
        auto& rows = entry.record.at("host_shares");
        for (const auto& share : rows)
            if (share.value("state", "") == "NeedsReconcile" || share.value("state", "") == "Attaching" || share.value("state", "") == "Detaching")
                throw Error("share_needs_reconcile", "An uncertain folder operation requires stopping this workspace");
        if (entry.share_worker.joinable()) entry.share_worker.join(); // worker does not touch Manager after clearing share_busy
        std::string share_id;
        if (method == "share") {
            if (!request.contains("path") || !request["path"].is_string() ||
                request["path"].get_ref<const std::string&>().empty() || request["path"].get_ref<const std::string&>().size() > 32768 ||
                request["path"].get_ref<const std::string&>().find('\0') != std::string::npos ||
                (request.contains("writable") && !request["writable"].is_boolean()))
                throw Error("invalid_share", "Provide a directory path and an optional boolean writable policy");
            if (rows.size() >= 256) throw Error("share_limit", "Workspace share history limit reached");
            size_t live = 0;
            for (const auto& row : rows) if (row.value("state", "") == "Attached") ++live;
            if (live >= 32) throw Error("share_limit", "Workspace attachment limit reached");
            share_id = new_id();
            rows.push_back({{"id", share_id}, {"host_path", request["path"]}, {"read_only", !request.value("writable", false)},
                            {"guest_path", share_guest_path(share_id)}, {"share_name", "dbi-" + share_id},
                            {"revokes_existing_handles", false},
                            {"detach_effect", "Removes the shared path; existing handles may retain access until closed or the workspace stops"},
                            {"state", "Attaching"}, {"created_at", utc_now()}, {"updated_at", utc_now()}});
        } else {
            if (!request.contains("share_id") || !request["share_id"].is_string() || !valid_id(request["share_id"].get<std::string>()))
                throw Error("invalid_share", "Provide the canonical ID of an owned share");
            share_id = request["share_id"].get<std::string>();
            auto share = std::find_if(rows.begin(), rows.end(), [&](const Json& row) { return row.at("id") == share_id; });
            if (share == rows.end()) throw Error("share_not_owned", "This workspace does not own that share");
            if (share->at("state") == "Detached") return {{"pending", false}, {"share", *share}};
            if (share->at("state") != "Attached" || !entry.shares.contains(share_id))
                throw Error("share_not_attached", "Only a live owned attachment can be removed");
            (*share)["state"] = "Detaching";
            (*share)["updated_at"] = utc_now();
        }
        entry.record["updated_at"] = utc_now();
        // Durable intent is required before the new worker can call any HCS mutation.
        try { persist(entry.record); }
        catch (...) {
            for (auto& share : rows) if (share.at("id") == share_id) share["state"] = "NeedsReconcile";
            throw;
        }
        entry.share_busy = true;
        try { entry.share_worker = std::thread([this, id, share_id, add = method == "share"] { run_share(id, share_id, add); }); }
        catch (...) {
            entry.share_busy = false;
            for (auto& share : rows) if (share.at("id") == share_id) share["state"] = "NeedsReconcile";
            try { persist(entry.record); } catch (...) {}
            throw;
        }
        return {{"workspace_id", id}, {"share_id", share_id}, {"pending", true},
                {"message", "Request accepted; inspect workspace shares for the final attachment state"}};
    }
    if (method == "viewer_session") {
        // The host admits one logged-on enhanced-session viewer at a time (I-55):
        // `workspace viewer` claims the slot for its workspace before issuing the
        // credential and releases it once the guest session is logged off. A second
        // workspace is refused while another owned, live workspace holds the claim; a
        // viewer_logoff that reports the session gone releases it too (recovery path).
        if (!request.contains("active") || !request["active"].is_boolean())
            throw Error("invalid_request", "active must be a boolean");
        if (request.contains("claim_id") && (!request["claim_id"].is_string() ||
            !valid_id(request["claim_id"].get<std::string>())))
            throw Error("invalid_request", "claim_id must be a canonical GUID");
        const auto claim_id = request.value("claim_id", std::string());
        const bool claimed = entry.record.contains("viewer_session") && entry.record["viewer_session"].is_object();
        const auto held_id = claimed ? entry.record["viewer_session"].value("claim_id", std::string()) : std::string();
        // A closed console viewer (D-20261029-01) leaves its session logged on as the
        // automation desktop. "console" marks that for the rest of the workspace's life - it
        // survives takeovers and releases - so the host slot stays with this workspace (I-55);
        // "kept" says no request holds the claim now, and this workspace's next viewer takes
        // it over. Only stopping the workspace ends it.
        const bool kept = claimed && entry.record["viewer_session"].value("kept", false) == true;
        const bool console_held = claimed && entry.record["viewer_session"].value("console", false) == true;
        const Json previous = claimed ? entry.record["viewer_session"] : Json();
        if (request.contains("kept") && (!request["kept"].is_boolean() || request["active"].get<bool>() || claim_id.empty()))
            throw Error("invalid_request", "kept marks a released console viewer claim: needs active=false and its claim_id");
        // attached: the kept session sits on the guest's console terminal. Recorded only: it still
        // holds the host slot - with one workspace's session attached, another workspace's first
        // logon stalled for 300 s on L1 (2026-10-29, I-99), as with a disconnected one (I-55).
        if (request.contains("attached") && (!request["attached"].is_boolean() || !request.value("kept", false)))
            throw Error("invalid_request", "attached describes a kept console claim: needs kept=true");
        // The holding request's report that the guest has no console session left: the one
        // way a console claim is released before the workspace stops.
        if (request.contains("console_gone") && (!request["console_gone"].is_boolean() || request["active"].get<bool>() ||
                                                 claim_id.empty() || request.contains("kept")))
            throw Error("invalid_request", "console_gone releases a console viewer claim: needs active=false and its claim_id");
        // Lab experiment (D-20261105-03): an explicit second desktop skips the one-per-host refusal below (another
        // workspace of this broker holding a viewer session) to measure on the current builds whether a second
        // workspace's first logon still stalls (I-55 and I-99 were seen on 29683 only). The host-wide slot is
        // still taken, so other brokers stay refused. Recorded on the claim with the workspaces it went past.
        if (request.contains("second_desktop") && (!request["second_desktop"].is_boolean() || !request["active"].get<bool>()))
            throw Error("invalid_request", "second_desktop is a boolean on an active claim");
        const bool second_desktop = request.value("second_desktop", false);
        // console on an active claim (desktop-logon, D-20261105-03 (b)): the claim is the console desktop's from the
        // start, so a plain release while the guest may still be logging on keeps it (kept) instead of freeing the
        // host slot, and a viewer_logoff "gone" never clears it; only console_gone or the workspace's stop does.
        if (request.contains("console") && (!request["console"].is_boolean() || !request["active"].get<bool>()))
            throw Error("invalid_request", "console is a boolean on an active claim");
        if (!entry.record.value("viewer", false))
            throw Error("viewer_not_requested", "The workspace was started without --viewer");
        if (request["active"].get<bool>()) {
            if (entry.record["state"] != "Running") throw Error("workspace_not_running", "A viewer needs a running workspace");
            if (claimed && held_id != claim_id && !kept)
                throw Error("viewer_busy", "Another request already holds this workspace's viewer session");
            // The workspaces a second-desktop claim goes past: recorded on its claim, so the evidence shows that
            // another desktop was logged on when this one was claimed.
            Json bypassed = Json::array();
            for (const auto& [other_id, other] : entries_) {
                if (other_id == id || terminal(other->record.at("state").get<std::string>())) continue;
                if (!other->record.contains("viewer_session") || !other->record["viewer_session"].is_object()) continue;
                const auto& other_session = other->record["viewer_session"];
                if (second_desktop) { bypassed.push_back(other_id); continue; }
                if (other_session.value("second_desktop", false) == true)
                    throw Error("viewer_busy", "Workspace " + other_id + " holds a second-desktop experiment claim; "
                                "stop that workspace first");
                if (other_session.value("console", false) == true)
                    throw Error("viewer_busy", "Workspace " + other_id + " keeps its console viewer session logged on; "
                                "stop that workspace first");
                throw Error("viewer_busy", "Workspace " + other_id + " holds this host's viewer session; close its viewer "
                            "(or run control viewer_logoff on it) first");
            }
            // Taken for a second desktop too: the broker serves one request at a time on one thread, so the named
            // mutex is acquired again recursively, and another broker on this host keeps seeing the slot held.
            if (!entry.viewer_slot) entry.viewer_slot = acquire_viewer_slot();  // throws viewer_busy for another process's claim
            if (!claimed || kept) {
                entry.record["viewer_session"] = {{"since", utc_now()}};
                if (!claim_id.empty()) entry.record["viewer_session"]["claim_id"] = claim_id;
                if (console_held || request.value("console", false)) entry.record["viewer_session"]["console"] = true;
                if (second_desktop) {
                    entry.record["viewer_session"]["second_desktop"] = true;
                    entry.record["viewer_session"]["bypassed"] = bypassed;
                }
                // Taken over from a session on the console terminal: if this request ends without a
                // client ever connecting (a plain release), the session never left the console.
                if (kept && previous.value("attached", false) == true) entry.record["viewer_session"]["was_attached"] = true;
            }
        } else {
            // Compensation for an uncertain reply may release only its own request.
            // The legacy tokenless release remains an explicit recovery operation.
            if (!claim_id.empty() && (!claimed || held_id != claim_id)) return entry.record;
            // kept always names the holding claim (checked above), so claimed holds here too.
            if (request.value("kept", false) || (console_held && !request.value("console_gone", false))) {
                // The console session stays logged on: the claim goes back to kept, never away.
                const bool restored = !request.value("kept", false) && entry.record["viewer_session"].value("was_attached", false) == true;
                entry.record["viewer_session"].erase("was_attached");
                entry.record["viewer_session"]["kept"] = true;
                entry.record["viewer_session"]["console"] = true;
                const bool attached = request.value("attached", false) || restored;
                entry.record["viewer_session"]["attached"] = attached;
            } else {
                entry.record["viewer_session"] = nullptr;
                release_viewer_slot(entry.viewer_slot);
            }
        }
        entry.record["updated_at"] = utc_now();
        try { persist(entry.record); }
        catch (...) {
            if (request["active"].get<bool>() && !claimed) {
                entry.record["viewer_session"] = nullptr;
                release_viewer_slot(entry.viewer_slot);
                try { persist(entry.record); } catch (...) {}
            } else if (request["active"].get<bool>() && kept) {
                entry.record["viewer_session"] = previous;  // the takeover did not happen
            }
            throw;
        }
        return entry.record;
    }
    if (method == "control") {
        if (!request.contains("action")) throw Error("invalid_action", "Control needs a guest action");
        validate_action(request["action"]);
        if (request["action"].value("cmd", "") == "network" &&
            (entry.record.value("network", std::string("none")) != "proxy" || !entry.egress || !entry.egress->running()))
            throw Error("network_not_enabled", "This workspace was not started with network proxy, or its egress listener is not running");
        if (request["action"].value("cmd", "") == "mount") {
            const auto share_id = request["action"].at("share").get<std::string>();
            bool attached = false;
            for (const auto& share : entry.record.at("host_shares"))
                attached = attached || (share.value("id", "") == share_id && share.value("state", "") == "Attached");
            if (!attached) throw Error("share_not_attached", "mount names an attached share of this workspace");
        }
        if (request["action"].value("cmd", "") == "copy_start") {
            // A copy goes through an attached share of this workspace; out of the VM only through a writable one.
            const auto share_id = request["action"].at("share").get<std::string>();
            const bool out_of_vm = request["action"].at("direction").get<std::string>() == "from_vm";
            bool usable = false;
            for (const auto& share : entry.record.at("host_shares"))
                usable = usable || (share.value("id", "") == share_id && share.value("state", "") == "Attached" &&
                                    (!out_of_vm || share.value("read_only", true) == false));
            if (!usable)
                throw Error("share_not_attached", out_of_vm ? "copy_start from_vm names an attached, writable share of this workspace"
                                                            : "copy_start names an attached share of this workspace");
        }
        // The logged-on desktop handed to another VM (D-20261104-04): only a console claim no viewer
        // request holds (kept) may be logged off, or none at all (recovery: the guest's session without a
        // claim). Any claim a request holds - a viewer window, the hidden -Resolution client, a separate-session
        // viewer - refuses it before the guest is asked. `gone` (desktop_released) is the guest's report.
        const bool console_logoff = request["action"].value("cmd", "") == "console_logoff";
        if (console_logoff && entry.record.contains("viewer_session") && entry.record["viewer_session"].is_object() &&
            !(entry.record["viewer_session"].value("console", false) == true && entry.record["viewer_session"].value("kept", false) == true))
            throw Error("viewer_busy", "A viewer request holds this workspace's desktop (a viewer window, or the -Resolution "
                        "connection); close it, or stop that workspace, before handing the desktop over");
        // A console logon needs the claim as much as a credential does: a second logged-on desktop on this
        // host is refused by Winlogon and costs that VM its agent connection (I-156).
        const bool credential = request["action"].value("cmd", "") == "viewer_credential" ||
                                request["action"].value("cmd", "") == "console_logon";
        if (request.contains("claim_id") && !credential)
            throw Error("invalid_request", "claim_id is only valid for viewer credentials and console logons");
        const auto validate_claim = [&] {
            if (!request.contains("claim_id") || !request["claim_id"].is_string() ||
                !valid_id(request["claim_id"].get<std::string>()) ||
                !entry.record.contains("viewer_session") || !entry.record["viewer_session"].is_object() ||
                entry.record["viewer_session"].value("claim_id", std::string()) != request["claim_id"].get<std::string>())
                throw Error("viewer_claim_lost", "Viewer credentials require the current request's claim");
        };
        if (credential) validate_claim();
        if (!controller_) throw Error("control_unavailable", "No guest transport is configured");
        if (entry.record["state"] != "Running" || entry.record["container_id"].is_null())
            throw Error("workspace_not_running", "Guest control requires an owned, running workspace");
        const auto record = entry.record;
        const auto token = entry.cancel.get_token();
        lock.unlock();
        std::lock_guard serial(entry.control_mutex);
        if (token.stop_requested()) throw Error("workspace_stopping", "Guest control was cancelled");
        if (credential) { std::lock_guard relock(mutex_); validate_claim(); }
        auto result = controller_(record, request["action"], token);
        if (credential) {
            std::lock_guard relock(mutex_);
            validate_claim(); // a concurrent explicit release cannot publish a stale credential
        }
        // The guest reply is untrusted JSON: only a boolean true `gone` counts.
        const bool gone = result.value("acknowledged", false) && result.contains("reply") && result["reply"].is_object() &&
                          result["reply"].contains("gone") && result["reply"]["gone"].is_boolean() && result["reply"]["gone"].get<bool>();
        if (request["action"].value("cmd", "") == "viewer_logoff" && gone) {
            // The guest reports no viewer session left: the host slot is free again. The
            // in-memory claim is cleared even if the record cannot be written; the logoff
            // itself succeeded, so that failure is attached to the result, not thrown.
            std::lock_guard relock(mutex_);
            const auto again = entries_.find(id);
            // A console viewer's session is never a viewer_logoff candidate: "gone" says
            // nothing about it, so a console claim is left as it is (D-20261029-01); the
            // request holding it hands it back to kept itself (workspace_viewer.cpp).
            if (again != entries_.end() && again->second->record.contains("viewer_session") &&
                again->second->record["viewer_session"].is_object() &&
                again->second->record["viewer_session"].value("console", false) != true) {
                again->second->record["viewer_session"] = nullptr;
                release_viewer_slot(again->second->viewer_slot);
                again->second->record["updated_at"] = utc_now();
                try { persist(again->second->record); }
                catch (const Error& error) { result["claim_persist_error"] = {{"code", error.code()}, {"message", error.what()}}; }
                catch (const std::exception& error) { result["claim_persist_error"] = {{"code", "persist_failed"}, {"message", error.what()}}; }
            }
        }
        if (console_logoff && gone) {
            // The guest reports no console account session left: the kept console claim ends with it and the
            // host slot is free for another workspace's logon (I-55, I-99). A claim a viewer request took
            // meanwhile is left to that request; nothing else is touched.
            std::lock_guard relock(mutex_);
            const auto again = entries_.find(id);
            if (again != entries_.end() && again->second->record.contains("viewer_session") &&
                again->second->record["viewer_session"].is_object() &&
                again->second->record["viewer_session"].value("console", false) == true &&
                again->second->record["viewer_session"].value("kept", false) == true) {
                again->second->record["viewer_session"] = nullptr;
                release_viewer_slot(again->second->viewer_slot);
                again->second->record["updated_at"] = utc_now();
                result["desktop_released"] = true;
                try { persist(again->second->record); }
                catch (const Error& error) { result["claim_persist_error"] = {{"code", error.code()}, {"message", error.what()}}; }
                catch (const std::exception& error) { result["claim_persist_error"] = {{"code", "persist_failed"}, {"message", error.what()}}; }
            }
        }
        return result;
    }
    if (method == "stop" && !terminal(entry.record["state"].get<std::string>())) {
        stop_egress(entry);
        entry.cancel.request_stop();
        if (!entry.share_busy) entry.runtime_cancel.request_stop();
        entry.record["state"] = "Stopping";
        entry.record["automation_ready"] = false;
        entry.record["updated_at"] = utc_now();
        persist(entry.record);
    }
    auto result = entry.record;
    result["startup_deadline_exceeded"] = !terminal(result.at("state").get<std::string>()) &&
        result["state"] != "Running" && result.contains("startup_deadline_tick") &&
        GetTickCount64() >= result["startup_deadline_tick"].get<ULONGLONG>();
    if (entry.egress) result["egress"]["counters"] = egress_counters(entry.egress->counters());
    return result;
}

// Called with mutex_ held, once the VM runs. The listener binds this VM's container id only; a failure to bind
// is recorded and the workspace stays up without network (nothing else can reach it).
void Manager::start_egress(const std::string& id, Entry& entry) {
    auto& record = entry.record;
    Json status{{"listening", false}, {"service", "42797f93-28a7-4e76-999a-05935c9e3f4f"}};
    try {
        GUID vm{};
        const auto container = record.at("container_id").get<std::string>();
        if (FAILED(CLSIDFromString(wide("{" + container + "}").c_str(), &vm)))
            throw Error("invalid_record", "The container id is not a GUID");
        std::vector<std::string> entries;
        for (const auto& item : record.at("network_allow")) entries.push_back(item.get<std::string>());
        std::string why;
        auto rules = dbi::egress::parse_rules(entries, &why);
        if (!rules || rules->empty()) throw Error("invalid_record", "network_allow: " + why);
        runtime::egress::Listener::Options options;
        options.rules = std::move(*rules);
        const auto folder = root_ / L"workspaces" / wide(id);
        fs::create_directories(folder);
        const auto audit = folder / L"egress.jsonl";
        options.audit_path = audit.wstring();
        auto listener = std::make_unique<runtime::egress::Listener>();
        const int error = egress_starter() ? egress_starter()(*listener, vm, options.audit_path, options.rules)
                                           : listener->start(vm, std::move(options));
        status["bind_error"] = error;
        status["audit"] = utf8(audit.wstring());
        if (!error) {
            status["listening"] = true;
            entry.egress = std::move(listener);
        }
    } catch (const Error& error) {
        status["error"] = {{"code", error.code()}, {"message", error.what()}};
    } catch (const std::exception& error) {
        status["error"] = {{"code", "egress_start_failed"}, {"message", error.what()}};
    }
    record["egress"] = status;
}

// Idempotent. The listener closes; open tunnels end within about a second; the counters stay in the record.
void Manager::stop_egress(Entry& entry) noexcept {
    if (!entry.egress) return;
    // Open tunnels are shut down; up to 500 ms for their threads to write their audit lines (mutex_ is held, so
    // the broker answers nobody meanwhile; no tunnel thread takes it). Lines that come later still reach the
    // audit file; counters_final says whether the counters already include them.
    const bool final = entry.egress->stop(500);
    try {
        auto& egress = entry.record["egress"];
        egress["listening"] = false;
        egress["counters"] = egress_counters(entry.egress->counters());
        egress["counters_final"] = final;
    } catch (...) {}
    entry.egress.reset();
}
void Manager::event(const std::string& id, const Json& value) {
    std::lock_guard lock(mutex_);
    auto& entry = *entries_.at(id);
    auto& record = entry.record;
    const auto phase = value.value("phase", std::string());
    const bool clearing_image_pending = phase == "prepared" && record.value("image_preparation_pending", false);
    if (value.contains("container_id")) {
        const auto container = value.at("container_id").get<std::string>();
        if (!valid_id(container)) throw Error("invalid_event", "Backend produced an invalid container identity");
        if (!record["container_id"].is_null() && record["container_id"] != container)
            throw Error("container_identity_changed", "Backend attempted to change workspace ownership");
        record["container_id"] = container;
    }
    if (value.contains("layer_id")) record["layer_id"] = value["layer_id"];
    if (value.contains("storage_id")) record["storage_id"] = value["storage_id"];
    if (value.contains("image_id")) record["image_id"] = value["image_id"];
    // Whether the admitting plan was an accepted trial (not merely requested).
    if (phase == "prepared" && value.contains("trial_accepted") && value.at("trial_accepted").is_boolean())
        record["trial_accepted"] = value.at("trial_accepted");
    if (value.contains("preparation")) record["preparation"] = value["preparation"];
    if (phase == "execution_context_ready") record["execution_identity"] = value.at("identity");
    // What a preparation saw before it made a new layer: this build's layers by owner (layer_census.hpp).
    if (phase == "layer_census") record["layer_census"] = value.at("layer_census");
    // Whether this preparation waits for another work folder's (waiting), got its turn (held), went on beside it
    // after its limit (passed) or could not use the gate at all (unavailable).
    if (phase == "image_gate") record["image_gate"] = value.at("image_gate");
    if (phase == "image_preparation_pending") {
        record["image_preparation_pending"] = true;
        record["image_key"] = value.at("image_key");
        if (value.contains("image_key_kind")) record["image_key_kind"] = value.at("image_key_kind");
        record["image_cache_directory"] = value.at("image_cache_directory");
    }
    if (phase == "prepared") record["image_preparation_pending"] = false;
    // A kept VM that starts again names its image without preparing one (open_kept_image): the record gets the
    // key, and no image preparation is open.
    if (phase == "kept_image_opened") {
        record["image_key"] = value.at("image_key");
        record["image_key_kind"] = "kept";
        record["image_cache_directory"] = value.at("image_cache_directory");
    }
    if (phase == "image_interrupted_set_aside")
        settle_stale_preparations(value.value("image_key", std::string()), id,
            {{"interrupted_image_set_aside", value.contains("interrupted") ? value["interrupted"].value("moved_to", "") : ""}});
    if (phase == "prepared" && record.contains("image_key") && record["image_key"].is_string())
        settle_stale_preparations(record["image_key"].get<std::string>(), id, {{"image_prepared", true}});
    // The start budget begins once the image is ready (see "start").
    if (phase == "prepared" && value.contains("startup_deadline_tick")) {
        if (!value.at("startup_deadline_tick").is_number_unsigned())
            throw Error("invalid_event", "Backend produced an invalid start deadline");
        record["startup_deadline_tick"] = value.at("startup_deadline_tick");
        record["deadline_phase"] = "start";
    }
    if (phase == "inspection_cleanup_unconfirmed") {
        // Sticky even if a backend later reports cancellation before VM creation.
        record["inspection_cleanup_unconfirmed"] = true;
        record["query_worker"] = value.at("query_worker");
    }
    if (phase == "creating") record["creation_attempted"] = true;
    // Whether a resumed kept VM's own image is the one a new workspace would get now (open_kept_image).
    if (phase == "kept_storage_checked" && value.contains("kept_image_current") && record.contains("kept"))
        record["kept"]["image_current"] = value.at("kept_image_current");
    // The guest shut itself down (cms_lifetime.hpp): the lifetime ends like a stop.
    if (phase == "guest_ended") record["ended_by"] = "guest_shutdown";
    // Run-time agent payload (D-20261028-04): which digest this workspace received and whether
    // the share reached the VM. Its absence after Running means the guest has no agent.
    if (phase == "payload_staged") record["payload_sha256"] = value.at("payload").at("sha256");
    if (phase == "payload_attached" || phase == "payload_attach_failed" || phase == "payload_attach_cancelled") {
        record["payload_attached"] = phase == "payload_attached";
        record["payload_hresult"] = value.value("hresult", Json("unknown"));
        // Every attempt's HRESULT and HCS result document stay in the record (at most five).
        if (value.contains("attempts") && value.at("attempts").is_array() && value.at("attempts").size() <= 5)
            record["payload_attempts"] = value.at("attempts");
        if (phase != "payload_attached") record["payload_error"] = phase;
    }
    // "running" only means the VM is running. It is deliberately not GUI readiness.
    if (!entry.cancel.stop_requested()) {
        if (phase == "prepared" || phase == "created") record["state"] = "Starting";
        if (phase == "running") record["state"] = "Running";
    }
    if (phase == "releasing" || phase == "stopped") {
        record["state"] = "Stopping";
        record["automation_ready"] = false;
    }
    // Network mode "proxy": the egress listener lives from "running" until the VM is released.
    if (phase == "running" && record["state"] == "Running" && record.value("network", std::string("none")) == "proxy" && !entry.egress &&
        !record.contains("egress"))
        start_egress(id, entry);
    if (phase == "releasing" || phase == "stopped") stop_egress(entry);
    record["updated_at"] = utc_now();
    try {
        // The kept VM's record learns its disk as soon as the workspace does (the event that names the storage
        // names the VM too), its image, and that it runs. No other event changes it, and a release must not fail
        // on a record it has no need to read. Written before the workspace's own record: a broker that ends
        // between the two is made up for at the next start (adopt_kept_identity).
        if (record.contains("kept") && record["kept"].is_object() &&
            (value.contains("storage_id") || phase == "prepared" || phase == "running"))
            follow_kept(record, phase);
        persist(record);
    } catch (...) {
        // A ready transition is not committed until its durable record is. If
        // replacement fails, the final error handler must retain uncertainty.
        if (clearing_image_pending) record.at("image_preparation_pending") = true;
        throw;
    }
}
void Manager::run(const std::string& id, const Json& request) noexcept {
    Json result;
    bool allocation_failed = false;
    try {
        std::stop_token token;
        { std::lock_guard lock(mutex_); token = entries_.at(id)->runtime_cancel.get_token(); }
        result = runner_(request, token, [this, &id](const Json& e) { event(id, e); });
    } catch (const Error& e) {
        result = {{"error", {{"code", e.code()}, {"message", e.what()}}}};
    } catch (const std::bad_alloc&) {
        // An allocation can fail while the backend is serializing its cleanup
        // observation, before event() receives it. Preserve uncertainty without
        // allocating here. The last durable non-terminal record is also kept if
        // subsequent persistence cannot allocate.
        allocation_failed = true;
    } catch (const std::exception&) {
        result = {{"error", {{"code", "backend_failed"}, {"message", "Backend failed; inspect the workspace record"}}}};
    } catch (...) {
        result = {{"error", {{"code", "backend_failed"}, {"message", "Unknown backend failure"}}}};
    }
    try {
        std::lock_guard lock(mutex_);
        auto& entry = *entries_.at(id);
        auto& record = entry.record;
        // A create that succeeded before a later step failed never sent "created": take its identity from the
        // result so reconcile can find the VM and its storage (a kernel debug storage may have been kept).
        if (record["container_id"].is_null() && result.is_object() && result.value("container_maybe_created", false) &&
            result.contains("container_id") && result["container_id"].is_string() && valid_id(result["container_id"].get<std::string>()))
            record["container_id"] = result["container_id"];
        const bool created = !record["container_id"].is_null() || record.contains("storage_id") ||
                             record.value("creation_attempted", false) ||
                             (result.is_object() && (result.value("container_created", false) ||
                                                     result.value("container_maybe_created", false)));
        const bool reported_not_attempted = result.is_object() && result.value("runtime_creation", "") == "not_attempted";
        const bool creation_conflict = reported_not_attempted && created;
        const bool query_uncertain = allocation_failed || record.value("inspection_cleanup_unconfirmed", false) ||
                                     record.value("image_preparation_pending", false) || creation_conflict;
        const bool cleaned = result.is_object() && result.value("cleaned_up", false) && !query_uncertain;
        // A shutdown from inside the guest ends a workspace like a stop does (cms_lifetime.hpp).
        const bool guest_ended = result.is_object() && result.value("guest_ended", false) && !result.contains("error");
        record["state"] = ((created || query_uncertain) && !cleaned) ? "NeedsReconcile" :
            (result.contains("error") || !(entry.cancel.stop_requested() || guest_ended) ? "Failed" : "Stopped");
        record["cleanup_confirmed"] = cleaned;
        if (record.contains("kept") && record["kept"].is_object()) {
            // Its disk stays (stopped), the workspace left none (drop), or it is not known (needs_reconcile):
            // decided from the record's final state (kept_target).
            record["storage_kept"] = result.is_object() && result.value("storage_kept", false);
            settle_kept(record, kept_target(record),
                        guest_ended ? "guest_shutdown" : entry.cancel.stop_requested() ? "stop" : "failed");
        }
        record["runtime_creation"] = creation_conflict ? "conflicting" :
            created ? "attempted" : reported_not_attempted ? "not_attempted" : "unknown";
        if (record.contains("host_shares")) for (auto& share : record["host_shares"]) {
            const auto state = share.value("state", "");
            if (state != "Detached" && state != "Rejected")
                share["state"] = cleaned ? "ReleasedByVmStop" : "NeedsReconcile";
        }
        if (cleaned && !entry.share_busy) entry.shares.clear();
        stop_egress(entry);
        record["automation_ready"] = false;
        if (allocation_failed) record["backend_allocation_failed"] = true;
        record["result"] = std::move(result);
        record["updated_at"] = utc_now();
        persist(record);
    } catch (...) {
        // The previous durable record stays non-terminal so restart reconciliation
        // cannot silently claim that resources were cleaned up.
        std::lock_guard lock(mutex_);
        entries_.at(id)->record["state"] = "NeedsReconcile";
        entries_.at(id)->record["cleanup_confirmed"] = false;
        entries_.at(id)->record["automation_ready"] = false;
    }
}

void Manager::run_share(const std::string& id, const std::string& share_id, bool attach) noexcept {
    bool attempted = false;
    std::shared_ptr<FolderShare> object;
    const auto row = [&](Entry& entry) -> Json& {
        auto& rows = entry.record.at("host_shares");
        const auto found = std::find_if(rows.begin(), rows.end(), [&](const Json& value) { return value.at("id") == share_id; });
        if (found == rows.end()) throw Error("share_not_owned", "Share operation lost its intent record");
        return *found;
    };
    try {
        Json workspace, share;
        {
            std::lock_guard lock(mutex_);
            auto& entry = *entries_.at(id);
            if (entry.cancel.stop_requested() || entry.record.at("state") != "Running")
                throw Error("workspace_stopping", "Sharing was cancelled before its platform call");
            workspace = entry.record;
            share = row(entry);
            if (!attach) object = entry.shares.at(share_id);
        }
        if (attach) object = shares_(workspace, share); // file-only admission + read-only runtime handle
        if (!object) throw Error("share_unavailable", "Folder backend returned no attachment");
        {
            std::lock_guard lock(mutex_);
            auto& entry = *entries_.at(id);
            if (entry.cancel.stop_requested() || entry.record.at("state") != "Running")
                throw Error("workspace_stopping", "Sharing was cancelled before its platform call");
            if (attach) {
                const auto description = object->description();
                if (description.at("id") != share_id || description.at("read_only") != share.at("read_only"))
                    throw Error("invalid_share", "Folder backend changed the requested identity or access policy");
                for (const auto& other : entry.record.at("host_shares"))
                    if (other.at("id") != share_id && other.value("state", "") == "Attached" &&
                        other.at("host_identity") == description.at("host_identity"))
                        throw Error("share_already_attached", "That directory is already attached to this workspace");
                row(entry) = description;
                entry.shares.emplace(share_id, object);
            }
            row(entry)["platform_call_pending"] = true;
            persist(entry.record); // exact canonical path/file identity precedes Add
            attempted = true;
        }
        const auto result = attach ? object->attach() : object->detach();
        std::lock_guard lock(mutex_);
        auto& entry = *entries_.at(id);
        auto& value = row(entry);
        const bool succeeded = result.contains("succeeded") && result.at("succeeded").is_boolean() && result.at("succeeded").get<bool>();
        value[attach ? "attach_result" : "detach_result"] = result;
        value["state"] = succeeded ? (attach ? "Attached" : "Detached") : "NeedsReconcile";
        value["platform_call_pending"] = false;
        value["updated_at"] = utc_now();
        if (entry.record.value("cleanup_confirmed", false) && value["state"] != "Detached") value["state"] = "ReleasedByVmStop";
        if (succeeded && !attach) entry.shares.erase(share_id);
        persist(entry.record);
    } catch (const std::exception& error) {
        try {
            std::lock_guard lock(mutex_);
            auto& entry = *entries_.at(id);
            auto& value = row(entry);
            value["state"] = attempted ? "NeedsReconcile" : (attach ? "Rejected" : "Attached");
            if (!attempted) value["platform_call_pending"] = false;
            if (entry.record.value("cleanup_confirmed", false) && value["state"] != "Rejected") value["state"] = "ReleasedByVmStop";
            value["error"] = {{"message", error.what()}, {"platform_call_attempted", attempted}};
            if (const auto* typed = dynamic_cast<const Error*>(&error)) value["error"]["code"] = typed->code();
            if (!attempted && attach) entry.shares.erase(share_id);
            value["updated_at"] = utc_now();
            persist(entry.record);
        } catch (...) {}
    } catch (...) {}
    // No Manager accesses after share_busy becomes false; dispatch may join us
    // while holding mutex_. A stop waits for this owned operation before ending
    // the runtime, including an HCS timeout with an uncertain completion.
    {
        std::lock_guard lock(mutex_);
        auto& entry = *entries_.at(id);
        if (entry.record.value("cleanup_confirmed", false)) entry.shares.clear();
        if (entry.cancel.stop_requested()) entry.runtime_cancel.request_stop();
        entry.share_busy = false;
    }
}
}
