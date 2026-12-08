// VideoAttach: lab tool. Can we give our windowless DBI VM an enhanced-mode video pipe on demand, the way
// Windows Sandbox does? The Sandbox's HCS document carries Devices.EnhancedModeVideo.ConnectionOptions
// {AccessSids, NamedPipe = \\.\pipe\<system id>} (H-16), and WindowsSandboxClient RDP-connects to that pipe.
// The platform attaches devices to a running system with HcsModifyComputeSystem (H-16: network, VSMB, GPU
// are all added post-start). This tool opens an already-running compute system by id and tries to ADD the
// EnhancedModeVideo device the same way, then reports the HRESULTs so we learn whether the path is open to
// us (open + modify a CmService-owned system) before building the viewer.
//
//   VideoAttach.exe --system-id GUID [--pipe \\.\pipe\NAME] [--sid S-1-5-...] [--resource-path PATH]
//
// Read-mostly from the user's view: it changes a lab VM that we booted, inside L1, after a checkpoint.
#include "common/platform.hpp"
#include "runtime/hcs_runtime.hpp"
#include <Windows.h>
#include <sddl.h>
#include <string>
#include <cstdio>

#pragma comment(lib, "advapi32.lib")

using dbi::Json;

namespace {

std::string current_user_sid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::string out;
    if (size) {
        std::string buf(size, '\0');
        if (GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
            auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
            LPSTR s = nullptr;
            if (ConvertSidToStringSidA(tu->User.Sid, &s) && s) { out = s; LocalFree(s); }
        }
    }
    CloseHandle(token);
    return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::string system_id, pipe, sid, resource_path = "VirtualMachine/Devices/EnhancedModeVideo";
    int variant = 0;  // 0 = the default ConnectionOptions/Add; 1..N = schema variations (see below)
    bool hvsocket = false;  // --hvsocket: instead modify Devices/HvSocket to add the enhanced-session config
    bool save_template = false;  // --save-template: HcsSaveComputeSystem {SaveType:AsTemplate}
    std::string save_type = "AsTemplate";
    bool disable_shared_mem = false;  // --disable-shared-mem: modify Memory.DisableSharedMemoryMapping=true before save
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? dbi::utf8(argv[++i]) : std::string{}; };
        if (a == L"--system-id") system_id = next();
        else if (a == L"--pipe") pipe = next();
        else if (a == L"--sid") sid = next();
        else if (a == L"--resource-path") resource_path = next();
        else if (a == L"--variant") variant = std::stoi(next());
        else if (a == L"--hvsocket") hvsocket = true;
        else if (a == L"--save-template") save_template = true;
        else if (a == L"--save-type") save_type = next();
        else if (a == L"--disable-shared-mem") disable_shared_mem = true;
    }
    if (system_id.empty()) { std::printf("{\"error\":\"--system-id required\"}\n"); return 2; }
    if (pipe.empty()) pipe = "\\\\.\\pipe\\" + system_id;
    if (sid.empty()) sid = current_user_sid();

    Json out = Json::object();
    out["system_id"] = system_id;
    out["pipe"] = pipe;
    out["access_sid"] = sid;
    out["resource_path"] = resource_path;

    try {
        dbi::runtime::Hcs hcs;
        out["hcs_module"] = hcs.module_name();
        out["privileges"] = dbi::runtime::enable_all_privileges();

        dbi::runtime::ComputeSystem system;
        Json open_detail = Json::object();
        const long opened = hcs.open_existing(system_id, system, open_detail);
        out["open"] = open_detail;
        if (FAILED(opened)) { std::printf("%s\n", out.dump(2).c_str()); return 1; }

        // Confirm the handle is live by reading properties (and so we can see the system's state).
        Json props = Json::object(), props_detail = Json::object();
        hcs.properties(system, props, props_detail);
        out["properties_detail"] = props_detail;
        out["properties"] = props;  // full runtime properties, to see if video/RDP is configured
        if (props.contains("State")) out["state"] = props["State"];

        // Several candidate shapes for adding EnhancedModeVideo via modify; we do not know the exact one
        // the platform accepts (it only ever appeared in a CREATE document, H-16), so we try variations and
        // watch which, if any, is accepted and makes the pipe appear (= RdpEncoder::PowerOn was reached).
        if (save_template) {
            // The VSMB device save (0x8007054F) fails unless the VM has Memory.DisableSharedMemoryMapping=true
            // (trc06: only CmSnapshot/CmZygote, which carry it, save successfully; CmSysprep/CmFirstBoot do
            // not). Our create-cms VM lacks it, so try to set it at runtime via modify before the save. Memory
            // layout is usually a boot-time decision, so this may be rejected - the HRESULT tells us whether
            // the runtime-modify route is open (vs needing it set at create time).
            if (disable_shared_mem) {
                const Json mod = {{"ResourcePath", "VirtualMachine/ComputeTopology/Memory"},
                                  {"RequestType", "Update"},
                                  {"Settings", {{"DisableSharedMemoryMapping", true}}}};
                Json dmd = Json::object();
                const long dm = hcs.modify(system, mod, dmd);
                out["disable_shared_mem_modification"] = mod;
                out["disable_shared_mem_modify"] = dmd;
                out["disable_shared_mem_ok"] = SUCCEEDED(dm);
            }
            // The Sandbox pipeline pauses then saves (trc04 bp order). A Running system returns
            // HCS_E_INVALID_STATE on save, so pause first. Try a couple of pause option shapes by variant.
            Json pauseOpts;
            if (variant == 1) pauseOpts = {{"SuspensionLevel", "Suspend"}};
            else if (variant == 2) pauseOpts = {{"SuspensionLevel", "MemoryBufferingDisabled"}};
            else pauseOpts = Json(nullptr);
            Json pd = Json::object();
            const long pr = hcs.pause(system, pauseOpts, pd);
            out["pause_options"] = pauseOpts;
            out["pause"] = pd;
            out["pause_ok"] = SUCCEEDED(pr);
            // Save options. The platform's template pipeline (H-20) first saves with {RuntimeStateFilePath:
            // ...vmrs} (no SaveType) on a DisableSharedMemoryMapping VM, then later {SaveType: AsTemplate} on
            // the restored VM. Try the RuntimeStateFilePath shape too (save_type "Runtime").
            Json opts;
            if (save_type == "Runtime") opts = {{"RuntimeStateFilePath", "C:\\lab\\tmpl\\" + system_id + ".vmrs"}};
            else { opts = {{"SaveType", save_type}}; if (save_type == "ToFile") opts["SaveStateFilePath"] = "C:\\lab\\tmpl\\" + system_id + ".vmrs"; }
            out["save_options"] = opts;
            Json sd = Json::object();
            const long r = hcs.save(system, opts, sd);
            out["save"] = sd;
            out["save_ok"] = SUCCEEDED(r);
            std::printf("%s\n", out.dump(2).c_str());
            return 0;
        }
        const Json conn = {{"AccessSids", Json::array({sid})}, {"NamedPipe", pipe}};
        Json modification;
        if (hvsocket) {
            // Add the enhanced-session HvSocket config the Sandbox doc has and ours lacked (H-181): grant the
            // viewer's SID connect/bind access over HvSocket, and allow wildcard binds of the two enhanced-
            // session RDP service ids. SDDL: full access to SYSTEM and the rdp SID.
            const std::string sddl = "D:P(A;;FA;;;SY)(A;;FA;;;" + sid + ")";
            const Json cfg = {{"DefaultConnectSecurityDescriptor", sddl},
                              {"DefaultBindSecurityDescriptor", sddl},
                              {"ServiceTable", {{"a715ac94-b745-4889-9a0f-772d85a3cfa4", {{"AllowWildcardBinds", true}}},
                                                {"f58797f6-c9f3-4d63-9bd4-e52ac020e586", {{"AllowWildcardBinds", true}}}}}};
            // variant selects the shape: 0 = Update Devices/HvSocket {HvSocketConfig}, 1 = Update
            // Devices/HvSocket/HvSocketConfig inline, 2 = Add.
            if (variant == 1)
                modification = {{"ResourcePath", "VirtualMachine/Devices/HvSocket/HvSocketConfig"}, {"RequestType", "Update"}, {"Settings", cfg}};
            else if (variant == 2)
                modification = {{"ResourcePath", "VirtualMachine/Devices/HvSocket"}, {"RequestType", "Add"}, {"Settings", {{"HvSocketConfig", cfg}}}};
            else
                modification = {{"ResourcePath", "VirtualMachine/Devices/HvSocket"}, {"RequestType", "Update"}, {"Settings", {{"HvSocketConfig", cfg}}}};
            out["variant"] = variant;
            out["modification"] = modification;
            Json md = Json::object();
            const long m = hcs.modify(system, modification, md);
            out["modify"] = md;
            out["modify_ok"] = SUCCEEDED(m);
            std::printf("%s\n", out.dump(2).c_str());
            return 0;
        }
        switch (variant) {
        case 0:  // device settings = {ConnectionOptions}, Add
            modification = {{"ResourcePath", resource_path}, {"RequestType", "Add"},
                            {"Settings", {{"ConnectionOptions", conn}}}};
            break;
        case 1:  // same, RequestType Update
            modification = {{"ResourcePath", resource_path}, {"RequestType", "Update"},
                            {"Settings", {{"ConnectionOptions", conn}}}};
            break;
        case 2:  // settings = ConnectionOptions inline (no wrapper)
            modification = {{"ResourcePath", resource_path}, {"RequestType", "Add"}, {"Settings", conn}};
            break;
        case 3:  // RdpAccessSids field name (vmuidevices reads "RdpAccessSids")
            modification = {{"ResourcePath", resource_path}, {"RequestType", "Add"},
                            {"Settings", {{"ConnectionOptions", {{"RdpAccessSids", Json::array({sid})}, {"NamedPipe", pipe}}}}}};
            break;
        case 4:  // path points at ConnectionOptions directly
            modification = {{"ResourcePath", resource_path + "/ConnectionOptions"}, {"RequestType", "Add"},
                            {"Settings", conn}};
            break;
        default:
            modification = {{"ResourcePath", resource_path}, {"RequestType", "Add"},
                            {"Settings", {{"ConnectionOptions", conn}}}};
        }
        out["variant"] = variant;
        out["modification"] = modification;
        Json modify_detail = Json::object();
        const long modified = hcs.modify(system, modification, modify_detail);
        out["modify"] = modify_detail;
        out["modify_ok"] = SUCCEEDED(modified);
        // If the pipe now exists, a client could connect to it.
        out["pipe_present_after"] = (GetFileAttributesA(pipe.c_str()) != INVALID_FILE_ATTRIBUTES) ||
                                    (WaitNamedPipeA(pipe.c_str(), 200) != 0);
    } catch (const std::exception& e) {
        out["exception"] = e.what();
    }
    std::printf("%s\n", out.dump(2).c_str());
    return 0;
}
