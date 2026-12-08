#include "image/automation_assets.hpp"
#include <objbase.h>
#include <array>
#include <functional>
#include <exception>
#include <fstream>
#include <iterator>

namespace dbi::image {
namespace {
constexpr std::array<const wchar_t*, 5> os_files{
    LR"(System32\Sysprep\ActionFiles\Cleanup.xml)",
    LR"(System32\Sysprep\ActionFiles\Generalize.xml)",
    LR"(System32\Sysprep\ActionFiles\Respecialize.xml)",
    LR"(System32\Sysprep\ActionFiles\Specialize.xml)",
    LR"(System32\Pbr\ActionFiles\Plugins.xml)"};
// Only the bootstrap is baked into the layer (D-20261028-04): the agent binaries are the run-time
// payload the broker attaches as a read-only share, so changing them never changes the layer.
constexpr std::array<const wchar_t*, 1> tool_files{L"DbiBoot.exe"};
constexpr char state_ini[] = "[State]\r\nImageState=IMAGE_STATE_GENERALIZE_RESEAL_TO_OOBE\r\n";
// Generated (not copied from the host) with the same settings as the platform's own
// container answer file (professional-config unattend_container.xml), which Windows
// Sandbox uses: the utility account WDAGUtilityAccount with the platform's public
// default password, one autologon and the OOBE switches. An empty answer file was
// enough on 29683.1000; on 26200.9711 the platform-ready Sysprep VM sat idle for the
// full 600 s both with it and with OOBE switches alone (I-84), and the one 26200 success
// (H-148) used the platform file. The guest replaces the password with a random one
// once the account is logged on (WorkspaceSession utility_account.hpp, D-20261028-02).
// The first-logon wmic command of the platform file is left out (wmic is optional), and
// ProtectYourPC is 3 (no automatic protection/update settings) for both architectures,
// where the platform file uses 1 for amd64: the guest has no network to update from.
constexpr char answer_xml[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
    "<unattend xmlns=\"urn:schemas-microsoft-com:unattend\">\r\n"
    "  <settings pass=\"oobeSystem\">\r\n"
    "    <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"x86\" publicKeyToken=\"31bf3856ad364e35\""
    " language=\"neutral\" versionScope=\"nonSxS\">\r\n"
    "      <AutoLogon>\r\n"
    "        <Username>WDAGUtilityAccount</Username>\r\n"
    "        <Password><Value>Password!</Value><PlainText>true</PlainText></Password>\r\n"
    "        <Enabled>true</Enabled>\r\n"
    "        <LogonCount>1</LogonCount>\r\n"
    "      </AutoLogon>\r\n"
    "      <UserAccounts><LocalAccounts><LocalAccount>\r\n"
    "        <Password><Value>Password!</Value><PlainText>true</PlainText></Password>\r\n"
    "        <Description/><DisplayName>WDAGUtilityAccount</DisplayName><Group>RemoteDesktopUsers</Group><Name>WDAGUtilityAccount</Name>\r\n"
    "      </LocalAccount></LocalAccounts></UserAccounts>\r\n"
    "      <OOBE>\r\n"
    "        <HideEULAPage>true</HideEULAPage>\r\n"
    "        <HideOEMRegistrationScreen>true</HideOEMRegistrationScreen>\r\n"
    "        <HideOnlineAccountScreens>true</HideOnlineAccountScreens>\r\n"
    "        <HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE>\r\n"
    "        <NetworkLocation>Home</NetworkLocation>\r\n"
    "        <SkipUserOOBE>true</SkipUserOOBE>\r\n"
    "        <SkipMachineOOBE>true</SkipMachineOOBE>\r\n"
    "        <ProtectYourPC>3</ProtectYourPC>\r\n"
    "      </OOBE>\r\n"
    "    </component>\r\n"
    "    <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"amd64\" publicKeyToken=\"31bf3856ad364e35\""
    " language=\"neutral\" versionScope=\"nonSxS\">\r\n"
    "      <AutoLogon>\r\n"
    "        <Username>WDAGUtilityAccount</Username>\r\n"
    "        <Password><Value>Password!</Value><PlainText>true</PlainText></Password>\r\n"
    "        <Enabled>true</Enabled>\r\n"
    "        <LogonCount>1</LogonCount>\r\n"
    "      </AutoLogon>\r\n"
    "      <UserAccounts><LocalAccounts><LocalAccount>\r\n"
    "        <Password><Value>Password!</Value><PlainText>true</PlainText></Password>\r\n"
    "        <Description/><DisplayName>WDAGUtilityAccount</DisplayName><Group>RemoteDesktopUsers</Group><Name>WDAGUtilityAccount</Name>\r\n"
    "      </LocalAccount></LocalAccounts></UserAccounts>\r\n"
    "      <OOBE>\r\n"
    "        <HideEULAPage>true</HideEULAPage>\r\n"
    "        <HideOEMRegistrationScreen>true</HideOEMRegistrationScreen>\r\n"
    "        <HideOnlineAccountScreens>true</HideOnlineAccountScreens>\r\n"
    "        <HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE>\r\n"
    "        <NetworkLocation>Home</NetworkLocation>\r\n"
    "        <SkipUserOOBE>true</SkipUserOOBE>\r\n"
    "        <SkipMachineOOBE>true</SkipMachineOOBE>\r\n"
    "        <ProtectYourPC>3</ProtectYourPC>\r\n"
    "      </OOBE>\r\n"
    "    </component>\r\n"
    "  </settings>\r\n"
    "</unattend>\r\n";

void no_reparse(const fs::path& path) {
    for (auto current = fs::absolute(path).lexically_normal(); !current.empty();) {
        const auto attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error("unsafe_automation_path", "Reparse point in automation asset path");
        const auto parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
}
void fresh_text(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    no_reparse(path);
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    if (!file || !WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
        written != text.size() || !FlushFileBuffers(file.get()))
        throw Error("automation_asset_write", "Could not create and flush a new automation asset");
}
void copy_new_or_identical(const fs::path& source, const fs::path& target, const std::string& pinned_hash = {}) {
    no_reparse(source);
    no_reparse(target);
    fs::create_directories(target.parent_path());
    const auto before = file_identity(source);
    if (!before.contains("sha256")) throw Error("automation_source_missing", "Automation input cannot be read");
    const auto expected_hash = before.at("sha256").get<std::string>();
    if (!pinned_hash.empty() && expected_hash != pinned_hash)
        throw Error("automation_input_changed", "Staged input no longer matches the build's captured identity");
    if (fs::exists(target)) {
        if (file_identity(target).value("sha256", "") != expected_hash)
            throw Error("automation_target_conflict", "Existing target differs; refusing to overwrite it");
    } else if (!CopyFileW(source.c_str(), target.c_str(), TRUE)) {
        throw Error("automation_copy_failed", "Could not copy an automation input");
    }
    if (file_identity(source).value("sha256", "") != expected_hash ||
        file_identity(target).value("sha256", "") != expected_hash)
        throw Error("automation_input_changed", "Automation input changed during copying");
}
std::wstring mount_name() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) throw Error("guid_failed", "Could not allocate hive mount identity");
    wchar_t text[40]{};
    StringFromGUID2(id, text, 40);
    return L"dbi_workspace_" + std::wstring(text + 1, 36);
}
struct Key {
    HKEY value{};
    ~Key() { if (value) RegCloseKey(value); }
};
struct HivePrivileges {
    Handle previous, source, duplicate;
    bool active{};
    DWORD error{};
    ~HivePrivileges() {
        // Never return to the builder with our temporary privileged identity
        // still installed. The explicit restore can fail once; this is its
        // final retry, including exception-unwind paths.
        if (active && restore() != ERROR_SUCCESS) std::terminate();
    }
    bool enable() {
        HANDLE raw{};
        if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE, &raw)) {
            previous = Handle(raw);
        } else if (GetLastError() != ERROR_NO_TOKEN) {
            error = GetLastError();
            return false;
        }
        if (!previous) {
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw)) {
                error = GetLastError();
                return false;
            }
            source = Handle(raw);
        }
        if (!DuplicateTokenEx(previous ? previous.get() : source.get(),
                TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_PRIVILEGES, nullptr,
                SecurityImpersonation, TokenImpersonation, &raw)) {
            error = GetLastError();
            return false;
        }
        duplicate = Handle(raw);
        for (const auto* name : {SE_BACKUP_NAME, SE_RESTORE_NAME}) {
            TOKEN_PRIVILEGES privileges{};
            privileges.PrivilegeCount = 1;
            if (!LookupPrivilegeValueW(nullptr, name, &privileges.Privileges[0].Luid)) {
                error = GetLastError();
                return false;
            }
            privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            SetLastError(ERROR_SUCCESS);
            if (!AdjustTokenPrivileges(duplicate.get(), FALSE, &privileges, 0, nullptr, nullptr) ||
                GetLastError() != ERROR_SUCCESS) {
                error = GetLastError();
                return false;
            }
        }
        if (!SetThreadToken(nullptr, duplicate.get())) { error = GetLastError(); return false; }
        active = true;
        return true;
    }
    DWORD restore() {
        if (!active) return ERROR_SUCCESS;
        if (!(previous ? SetThreadToken(nullptr, previous.get()) : RevertToSelf())) return GetLastError();
        active = false;
        return ERROR_SUCCESS;
    }
};
void set_value(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD type,
               const void* value, DWORD length) {
    Key key;
    const auto created = RegCreateKeyExW(root, subkey, 0, nullptr, REG_OPTION_BACKUP_RESTORE,
                                         KEY_SET_VALUE, nullptr, &key.value, nullptr);
    if (created != ERROR_SUCCESS ||
        RegSetValueExW(key.value, name, 0, type, static_cast<const BYTE*>(value), length) != ERROR_SUCCESS)
        throw Error("automation_hive_write", "Could not configure the owned offline hive");
}
void set_dword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD value) {
    set_value(root, subkey, name, REG_DWORD, &value, sizeof(value));
}
void set_string(HKEY root, const wchar_t* subkey, const wchar_t* name, const wchar_t* value) {
    set_value(root, subkey, name, REG_SZ, value, static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
}
Json edit_hive(const fs::path& path, const std::function<void(HKEY)>& edit) {
    struct Mount {
        std::wstring name = mount_name();
        bool loaded{};
        ~Mount() { if (loaded) RegUnLoadKeyW(HKEY_LOCAL_MACHINE, name.c_str()); }
    } mount;
    Json result{{"path", path_utf8(path)}, {"ok", false}};
    const auto loaded = RegLoadKeyW(HKEY_LOCAL_MACHINE, mount.name.c_str(), path.c_str());
    mount.loaded = loaded == ERROR_SUCCESS;
    result["load_code"] = loaded;
    if (loaded != ERROR_SUCCESS) return result;
    // No exception is allowed to escape between load and unload.
    {
        Key root;
        const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, mount.name.c_str(), 0, KEY_READ, &root.value);
        result["open_code"] = opened;
        if (opened == ERROR_SUCCESS) {
            try {
                edit(root.value);
                const auto flushed = RegFlushKey(root.value);
                result["flush_code"] = flushed;
                result["ok"] = flushed == ERROR_SUCCESS;
            } catch (const std::exception& error) {
                result["error"] = error.what();
            }
        }
    }
    const auto unloaded = RegUnLoadKeyW(HKEY_LOCAL_MACHINE, mount.name.c_str());
    if (unloaded == ERROR_SUCCESS) mount.loaded = false;
    result["unload_code"] = unloaded;
    result["ok"] = result.value("ok", false) && unloaded == ERROR_SUCCESS;
    return result;
}
}
// Version of the viewer-listener split between this builder and the guest step;
// must match viewer::contract in src/guest/WorkspaceSession/viewer_plan.hpp.
constexpr DWORD viewer_contract = 7;  // Monitor completion is deferred until a runtime viewer request.
Json automation_inputs(const fs::path& windows, const fs::path& tools, bool viewer_listener) {
    Json inputs = Json::array();
    const auto add = [&](const fs::path& source, const fs::path& destination) {
        no_reparse(source);
        const auto identity = file_identity(source);
        if (!identity.contains("sha256"))
            throw Error("automation_source_missing", "A required automation source is missing");
        inputs.push_back({{"source", path_utf8(source)}, {"relative", path_utf8(destination)},
                          {"sha256", identity.at("sha256")}});
    };
    for (const auto* file : os_files) add(windows / file, fs::path(L"Windows") / file);
    for (const auto* file : tool_files) add(tools / file, fs::path(L"Windows\\System32") / file);
    Json manifest{{"kind", "dbi.automation-assets"}, {"version", 1}, {"layout", "boot-payload-1"}, {"inputs", inputs},
                  {"state_sha256", sha256(state_ini)}, {"answer_sha256", sha256(answer_xml)},
                  {"uses_existing_sandbox", false}, {"credentials", false}};
    // Recorded only when requested, so the identity (and cache key) of an image
    // without a viewer listener is unchanged from before this option existed.
    if (viewer_listener) {
        manifest["viewer_listener"] = true;
        manifest["viewer_listener_contract"] = viewer_contract;
    }
    return manifest;
}
Json stage_automation_assets(const fs::path& windows, const fs::path& tools, const fs::path& output,
                             const Json& expected_inputs, bool viewer_listener) {
    no_reparse(output);
    const auto manifest = automation_inputs(windows, tools, viewer_listener);
    if (!expected_inputs.is_null() && expected_inputs.value("viewer_listener", false) != viewer_listener)
        throw Error("automation_viewer_mismatch", "The pinned image identity and the viewer option disagree");
    if (!expected_inputs.is_null() && expected_inputs != manifest)
        throw Error("automation_input_changed", "Cache-key inputs changed before asset staging");
    if (fs::exists(output)) throw Error("automation_assets_exist", "Asset directory must be new");
    fs::create_directories(output);
    for (const auto& item : manifest.at("inputs")) {
        copy_new_or_identical(wide(item.at("source").get<std::string>()),
                             output / wide(item.at("relative").get<std::string>()),
                             item.at("sha256").get<std::string>());
    }
    fresh_text(output / LR"(Windows\Setup\State\State.ini)", state_ini);
    fresh_text(output / LR"(Windows\Panther\unattend.xml)", answer_xml);
    if (automation_inputs(windows, tools, viewer_listener) != manifest)
        throw Error("automation_input_changed", "Automation inputs changed while staging");
    write_new_json(output / L"manifest.json", manifest);
    return manifest;
}
void verify_automation_assets(const fs::path& assets, const Json& expected) {
    if (expected.at("inputs").size() != os_files.size() + tool_files.size())
        throw Error("automation_manifest_invalid", "Unexpected asset count");
    std::vector<fs::path> allowed;
    for (const auto* file : os_files) allowed.push_back(fs::path(L"Windows") / file);
    for (const auto* file : tool_files) allowed.push_back(fs::path(L"Windows\\System32") / file);
    for (const auto& relative : allowed) {
        std::string expected_hash;
        unsigned count{};
        for (const auto& item : expected.at("inputs")) {
            if (item.at("relative").get<std::string>() == path_utf8(relative)) {
                expected_hash = item.at("sha256").get<std::string>();
                ++count;
            }
        }
        no_reparse(assets / relative);
        if (count != 1 || expected_hash.size() != 64 ||
            file_identity(assets / relative).value("sha256", "") != expected_hash)
            throw Error("automation_input_changed", "Staged asset failed its original build manifest");
    }
    for (const auto& item : std::array<std::pair<fs::path, std::string>, 2>{
            std::pair{fs::path(L"Windows\\Setup\\State\\State.ini"), sha256(state_ini)},
            std::pair{fs::path(L"Windows\\Panther\\unattend.xml"), sha256(answer_xml)}}) {
        no_reparse(assets / item.first);
        if (file_identity(assets / item.first).value("sha256", "") != item.second)
            throw Error("automation_input_changed", "Generated asset changed before installation");
    }
}
std::string filter_sysprep_actions(const std::string& text, const std::function<bool(const std::string&)>& module_present,
                                   Json& removed) {
    removed = Json::array();
    const auto attribute = [](const std::string& block, const std::string& name, size_t from, size_t& at) {
        const auto key = name + "=\"";
        at = block.find(key, from);
        if (at == std::string::npos) return std::string();
        const auto begin = at + key.size();
        const auto end = block.find('"', begin);
        if (end == std::string::npos) throw Error("action_file_unparsable", "Unterminated attribute in a Sysprep action file");
        at = end;
        return block.substr(begin, end - begin);
    };
    std::string out;
    out.reserve(text.size());
    size_t position = 0;
    for (;;) {
        const auto open = text.find("<imaging", position);
        const auto stray = text.find("</imaging>", position);
        if (stray != std::string::npos && (open == std::string::npos || stray < open))
            throw Error("action_file_unparsable", "Unbalanced </imaging> in a Sysprep action file");
        if (open == std::string::npos) break;
        const auto close = text.find("</imaging>", open);
        const auto next_open = text.find("<imaging", open + 1);
        if (close == std::string::npos || (next_open != std::string::npos && next_open < close))
            throw Error("action_file_unparsable", "Unbalanced <imaging> blocks in a Sysprep action file");
        const auto end = close + std::string_view("</imaging>").size();
        const auto block = text.substr(open, end - open);
        Json missing = Json::array();
        size_t at = 0;
        for (size_t from = 0;; from = at + 1) {
            const auto module = attribute(block, "moduleName", from, at);
            if (at == std::string::npos) break;
            if (!module_present(module)) missing.push_back(module);
        }
        out.append(text, position, open - position);
        if (missing.empty()) out += block;
        else {
            size_t ignored = 0;
            const auto identity = block.find("<assemblyIdentity");
            removed.push_back({{"assembly", identity == std::string::npos ? std::string() : attribute(block, "name", identity, ignored)},
                               {"modules", missing}});
        }
        position = end;
    }
    out.append(text, position, std::string::npos);
    return out;
}

Json install_automation_assets(const fs::path& assets, const fs::path& layer, const Json& expected) {
    Json result{{"ok", false}};
    // Validation checks the exact fixed allow-list against the in-memory manifest
    // captured before servicing, not a mutable manifest file read afterwards.
    verify_automation_assets(assets, expected);
    // A module is absent only when its resolved path lies inside the layer and neither
    // the name nor name + ".dll" exists there. Anything undecidable (unknown token,
    // a path that leaves the layer, a file-system error) keeps the block and is
    // reported in "undetermined", so only a positive "not in the layer" removes one.
    Json undetermined = Json::array();
    const auto layer_root = layer.lexically_normal();
    const auto inside_layer = [&layer_root](const fs::path& candidate) {
        const auto normal = candidate.lexically_normal();
        auto a = layer_root.begin(); auto b = normal.begin();
        for (; a != layer_root.end() && !a->empty(); ++a, ++b)
            if (b == normal.end() || _wcsicmp(a->c_str(), b->c_str()) != 0) return false;
        return true;
    };
    const auto module_present = [&](const std::string& module) {
        auto name = wide(module);
        const std::pair<std::wstring, fs::path> roots[] = {
            {L"$(runtime.system32)", layer / L"Windows" / L"System32"}, {L"$(runtime.windows)", layer / L"Windows"}};
        fs::path resolved;
        for (const auto& [token, directory] : roots) {
            if (name.size() >= token.size() && _wcsnicmp(name.c_str(), token.c_str(), token.size()) == 0) {
                auto rest = name.substr(token.size());
                while (!rest.empty() && (rest.front() == L'\\' || rest.front() == L'/')) rest.erase(0, 1);
                resolved = directory / rest;
            }
        }
        if (resolved.empty() && name.find_first_of(L"\\/:") == std::wstring::npos && name.find(L"$(") == std::wstring::npos)
            resolved = layer / L"Windows" / L"System32" / name;
        if (resolved.empty() || resolved.native().find(L"$(") != std::wstring::npos || !inside_layer(resolved)) {
            undetermined.push_back({{"module", module}, {"reason", "unresolvable_or_outside_layer"}});
            return true;
        }
        for (const auto& candidate : {resolved.lexically_normal(), fs::path(resolved.lexically_normal().native() + L".dll")}) {
            std::error_code error;
            const bool found = fs::exists(candidate, error);
            if (error) {
                undetermined.push_back({{"module", module}, {"reason", "exists_failed"}, {"code", error.value()}});
                return true;
            }
            if (found) return true;
        }
        return false;
    };
    result["action_files"] = Json::array();
    for (const auto& item : expected.at("inputs")) {
        const auto relative = wide(item.at("relative").get<std::string>());
        const auto pinned = item.at("sha256").get<std::string>();
        const bool sysprep_actions = relative.find(LR"(System32\Sysprep\ActionFiles\)") != std::wstring::npos;
        if (!sysprep_actions) { copy_new_or_identical(assets / relative, layer / relative, pinned); continue; }
        const auto source = assets / relative, target = layer / relative;
        no_reparse(source);
        no_reparse(target);
        if (file_identity(source).value("sha256", "") != pinned)
            throw Error("automation_input_changed", "Staged input no longer matches the build's captured identity");
        std::ifstream stream(source, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        // The bytes actually filtered must be the pinned bytes (a short or changed read fails here).
        if (sha256(text) != pinned) throw Error("automation_input_changed", "Staged action file bytes differ from the pinned identity");
        Json removed;
        const auto before_undetermined = undetermined.size();
        const auto filtered = filter_sysprep_actions(text, module_present, removed);
        if (fs::exists(target)) {
            if (file_identity(target).value("sha256", "") != sha256(filtered))
                throw Error("automation_target_conflict", "Existing target differs; refusing to overwrite it");
        } else fresh_text(target, filtered);
        if (file_identity(target).value("sha256", "") != sha256(filtered))
            throw Error("automation_input_changed", "Filtered action file was not written as computed");
        Json file_undetermined = Json::array();
        for (size_t i = before_undetermined; i < undetermined.size(); ++i) file_undetermined.push_back(undetermined[i]);
        result["action_files"].push_back({{"relative", item.at("relative")}, {"source_sha256", pinned},
                                          {"written_sha256", sha256(filtered)}, {"removed", removed},
                                          {"undetermined", file_undetermined}});
    }
    copy_new_or_identical(assets / LR"(Windows\Setup\State\State.ini)",
                         layer / LR"(Windows\Setup\State\State.ini)", sha256(state_ini));
    copy_new_or_identical(assets / LR"(Windows\Panther\unattend.xml)",
                         layer / LR"(Windows\Panther\unattend.xml)", sha256(answer_xml));
    HivePrivileges privileges;
    if (!privileges.enable()) {
        result["privileges_error"] = privileges.error;
        return result;
    }
    const bool viewer_listener = expected.value("viewer_listener", false);
    result["viewer_listener"] = viewer_listener;
    result["system"] = edit_hive(layer / LR"(Windows\System32\config\SYSTEM)", [viewer_listener](HKEY root) {
        set_dword(root, LR"(Setup\Status\SysprepStatus)", L"GeneralizationState", 4);
        // New DBI nucleus currently uses ControlSet001. Refuse if it isn't there;
        // do not invent a control set on a different image contract.
        Key control;
        if (RegOpenKeyExW(root, L"ControlSet001", 0, KEY_READ, &control.value) != ERROR_SUCCESS)
            throw Error("control_set_missing", "Expected control set absent from new image");
        set_dword(root, LR"(ControlSet001\Control\Session Manager)", L"NumberOfInitialSessions", 2);
        // DbiBoot installs and starts DbiWorkspaceSession from the attached payload (src/guest/DbiBoot).
        const wchar_t* service = LR"(ControlSet001\Services\DbiBoot)";
        set_dword(root, service, L"Type", SERVICE_WIN32_OWN_PROCESS);
        set_dword(root, service, L"Start", SERVICE_AUTO_START);
        set_dword(root, service, L"ErrorControl", SERVICE_ERROR_NORMAL);
        set_string(root, service, L"ImagePath", L"\"C:\\Windows\\System32\\DbiBoot.exe\"");
        set_string(root, service, L"ObjectName", L"LocalSystem");
        if (viewer_listener) {
            // Opt-in: let a WindowsSandboxClient viewer reach this VM. Two of the
            // values the lab bridge image used (build_runner.cpp inject_bridge):
            // the enhanced-session accept gate the Sandbox manager normally sets
            // and the HvSocket listener switch. Setup\Upgrade is deliberately not
            // written offline: an image built with it booted with OOBEInProgress=1
            // on 29683, and LSM then never started the connection manager (I-41).
            // The answer file (answer_xml) sets the platform-style utility account (D-20261028-02); nothing here does; the viewer reaches only
            // what the guest itself offers.
            // Like the control set above: do not invent Terminal Server keys on an
            // image that lacks them; a listener could never start there.
            Key winstations;
            if (RegOpenKeyExW(root, LR"(ControlSet001\Control\Terminal Server\WinStations)", 0, KEY_READ,
                              &winstations.value) != ERROR_SUCCESS)
                throw Error("terminal_server_missing", "The image has no Terminal Server configuration to enable");
            const wchar_t* terminal = LR"(ControlSet001\Control\Terminal Server)";
            set_dword(root, terminal, L"b8ba549e-fb39-441c-b71e-44e9e4818210", 1);
            set_dword(root, LR"(ControlSet001\Control\Terminal Server\WinStations)", L"StartHvSocketListener", 1);
            // Contract 4: the Connected Devices Platform service and its per-user
            // template are disabled. Repeated viewer logon/logoff cycles left CDPSvc
            // unresponsive to the service controller (System 7011 every 30 s) and the
            // guest reset itself on the 7th viewer session twice (I-57/I-58); the
            // automation VM has no use for CDP. Only existing service keys are touched.
            for (const wchar_t* name : {L"CDPSvc", L"CDPUserSvc"}) {
                const auto path = std::wstring(LR"(ControlSet001\Services\)") + name;
                Key existing;
                if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &existing.value) == ERROR_SUCCESS)
                    set_dword(root, path.c_str(), L"Start", SERVICE_DISABLED);
            }
        }
    });
    if (result["system"].value("ok", false)) {
        result["software"] = edit_hive(layer / LR"(Windows\System32\config\SOFTWARE)", [viewer_listener](HKEY root) {
            set_dword(root, LR"(DBI\WorkspaceRuntime)", L"ProtocolVersion", 1);
            // Tells WorkspaceSession to finish the viewer setup once first-boot setup is over
            // (WorkspaceSession/main.cpp); the value is the contract version both sides know.
            if (viewer_listener) {
                set_dword(root, LR"(DBI\WorkspaceRuntime)", L"ViewerListener", viewer_contract);
                // The viewer logs a fresh local account in for the first time. With the
                // user OOBE / privacy experience left on, that first sign-in stayed on
                // LogonUI "Please wait" indefinitely in the no-network guest (I-45); with
                // both off the desktop appears. Contract 3 = listener + account + these.
                set_dword(root, LR"(Microsoft\Windows\CurrentVersion\OOBE)", L"LaunchUserOOBE", 0);
                set_dword(root, LR"(Policies\Microsoft\Windows\OOBE)", L"DisablePrivacyExperience", 1);
            }
        });
        result["ok"] = result["software"].value("ok", false);
    }
    const auto restored = privileges.restore();
    result["privileges_restore_code"] = restored;
    result["ok"] = result.value("ok", false) && restored == ERROR_SUCCESS;
    return result;
}
}
