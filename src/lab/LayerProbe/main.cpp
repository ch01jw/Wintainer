// LayerProbe: probes the Container Manager client API (`cmclient.dll`) that CmService exposes over local
// RPC, so the DBI builder can be written against calls we have actually seen work (gate P3-01).
//
//   LayerProbe.exe info   --out DIR [--label TEXT]
//   LayerProbe.exe create --out DIR --metadata FILE --confirm-create-layer [--client-id N]
//                         [--wait-ready] [--persist] [--delete-after] [--label TEXT]
//
// `info` only loads the library and resolves export names: it calls nothing, so it is safe to run
// anywhere. `create` asks CmService to create a *new* layer and therefore changes state: it refuses to
// run without `--confirm-create-layer`, and it is only ever run inside the lab VM (L1) after a
// checkpoint. It never opens or touches a layer it did not create.
//
// The library is undocumented. Every record says what was resolved and what was not, and nothing here
// assumes an ABI: resolving a name proves the export exists, not that it can be called (evidence-rules).
// The prototypes below come from static analysis of cmclient.dll (see the P3-01 evidence bundle); a call
// that returns a value is the observation, a call that crashes the process is also a result ??the start
// record and every step are written before the call so the record survives.
//
// Files in DIR (UTF-8, created new; an existing file is never overwritten):
//   layerprobe-<run>.start.json    command line, OS build, token, module identity
//   layerprobe-<run>.calls.jsonl   one record per resolve or call attempt
//   layerprobe-<run>.summary.json  counts and the outcome
#include <Windows.h>
#include <objbase.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winver.h>

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

using Json = nlohmann::ordered_json;

constexpr const char* kToolVersion = "0.1.0";

// The servicing calls the builder needs, plus the read-only ones used to check the service is there.
constexpr const wchar_t* kServicingExports[] = {
    L"CmsServicingWaitForPlatformReady", L"CmsServicingCreateLayer",   L"CmsServicingPersistLayer",
    L"CmsServicingAdjustLayer",          L"CmsServicingSetupViewOfLayer", L"CmsServicingOpenTransaction",
    L"CmsServicingActivateTransaction",  L"CmsServicingCommitTransaction", L"CmsServicingCloseTransaction",
    L"CmsServicingCreateStorageTransacted", L"CmsServicingGetLayerId",  L"CmsServicingGetLayerPath",
    L"CmsServicingCloseLayer",           L"CmsServicingDeleteLayer",   L"CmsServicingEnumerateStorages",
    L"CmsServicingEnumeratePersistedStorages", L"CmsServicingAdjustMappedStorage",
    L"CmsServicingQueryInformationPersistedStorage",
};

constexpr const wchar_t* kContainerExports[] = {
    L"CmsCreateContainer", L"CmsCreateStorage",      L"CmsOpenContainerStorage", L"CmsMapFolderToContainer",
    L"CmsCreateProcessInContainer", L"CmsTerminateContainer", L"CmsCloseContainer", L"CmsOpenLayer",
    L"CmsDiagEnumerateContainers", L"CmsGetContainerId", L"CmsQueryInformationStorage",
};

// Prototypes recovered by static analysis of cmclient.dll 10.0.26100.9444 (SHA-256 3BE158D8??99D).
// They are code evidence, not a published ABI: a wrong guess here would corrupt the stack, so every
// call is bracketed by a written record.
//
// `_CMS_LAYER_PROPERTIES`: field 0 is a wide-string path to a LayerMetadata JSON file (the server reads the
// real properties out of that file). The NDR descriptor GREW in 29683.1000 to 16 bytes = metadata_path +
// a second [unique] pointer (offset 8); dbictl's 8-byte struct crashed the 29683 marshaller (0xC0000005 in
// NdrComplexArrayBufferSize, reading uninitialized 0xCC at offset+8). The second field is a unique pointer,
// so null is legal and the 26100 server only reads the first 8 bytes - 16 bytes w/ extended_props=null is
// correct on all builds. (binary-analyst 2026-10-12, cmclient 26100.9444 vs 29683.1000.)
struct CmsLayerProperties {
    const wchar_t* metadata_path;   // offset 0  (all builds)
    const void*    extended_props;  // offset 8  (added 29683.1000; MUST stay null - unique ptr)
};
static_assert(sizeof(CmsLayerProperties) == 16, "29683 NDR reads a 16-byte complex struct");

using PfnCreateLayer = HRESULT(WINAPI*)(int client_id, const CmsLayerProperties* props, void** out_handle);
using PfnOpenLayer = HRESULT(WINAPI*)(const GUID* layer_id, int client_id, void** out_handle);
using PfnWaitForPlatformReady = HRESULT(WINAPI*)(void* layer);
using PfnPersistLayer = HRESULT(WINAPI*)(void* layer);
// CmsServicingAdjustLayer(layer, adjustmentsJsonPath). updateagent calls it between the worker and
// PersistLayer and logs "Failed to apply adjustments to the layer." on failure; the path is the
// recipe's Adjustments.json (code: servicingcontainerhelper.cpp).
using PfnAdjustLayer = HRESULT(WINAPI*)(void* layer, const wchar_t* adjustments_path);
using PfnDeleteLayer = HRESULT(WINAPI*)(void* layer);
using PfnCloseLayer = HRESULT(WINAPI*)(void** layer);
// The second argument is an [out, ref] slot: the server writes the layer's silo job object handle into
// it. It may not be NULL (NDR rejects a null [ref] client-side), but we put nothing in it.
using PfnSetupViewOfLayer = HRESULT(WINAPI*)(void* layer, void** out_view);
// container.dll. The decorated C++ name `?LaunchApplicationContainer@container@@YAPEAXPEAXPEBGK@Z`
// is the inner function, `void* (void*, wchar_t const*, unsigned long)`. The exported C wrapper takes
// a fourth argument and stores the result through it:
//     HRESULT WcLaunchApplicationContainer(void* siloJob, const wchar_t* cmdline, ULONG flags,
//                                          HANDLE* outProcess);
// Calling it with three arguments wrote the handle through whatever happened to be in r9 and took the
// process down (observed). The first argument is the silo job handle the layer view call hands back.
//
// The wrapper attaches the child with PROC_THREAD_ATTRIBUTE_JOB_LIST at CreateProcess time, which is
// why AssignProcessToJobObject after the fact does not give a process the layer's view of C:\
// (observed).
using PfnLaunchAppContainer = HRESULT(WINAPI*)(void* silo_job, const wchar_t* command_line,
                                               unsigned long flags, HANDLE* out_process);

// turbostack.dll, ordinal 21. It builds the minimal offline Windows tree (including the registry hives)
// that CBS then installs packages into; without it CBS cannot open the layer's SOFTWARE hive.
// The first argument selects the image type: one specific GUID takes a path that does NOT create the
// offline store, so passing anything else is what gets us the hives.
using PfnInitContainerBaseImage = HRESULT(WINAPI*)(const GUID* image_type, const wchar_t* host_root,
                                                   const wchar_t* container_root, const wchar_t* stack_dir,
                                                   const wchar_t* log_name);
// Transaction handles are raw RPC context handles: Activate/Commit take them by value, Close by address.
using PfnOpenTransaction = HRESULT(WINAPI*)(const GUID* layer_id, int client_id, void** out_txn);
using PfnTransaction = HRESULT(WINAPI*)(void* txn);
using PfnCloseTransaction = HRESULT(WINAPI*)(void** txn);
// Local accessors on the 32-byte client handle, not RPC calls: +0x08 is the id, +0x18 the path.
using PfnGetLayerId = GUID*(WINAPI*)(GUID* out, void* layer);
using PfnGetLayerPath = const wchar_t*(WINAPI*)(void* layer);

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring widen(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), size);
    return out;
}

std::string timestamp() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char buffer[32];
    sprintf_s(buffer, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", now.wYear, now.wMonth, now.wDay, now.wHour,
              now.wMinute, now.wSecond, now.wMilliseconds);
    return buffer;
}

std::string hex64(uint64_t value) {
    char buffer[24];
    sprintf_s(buffer, "0x%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

std::wstring new_run_id() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return L"norun";
    wchar_t text[40]{};
    StringFromGUID2(guid, text, 40);
    std::wstring out(text);
    if (out.size() > 2) out = out.substr(1, out.size() - 2);
    return out;
}

std::string guid_text(const GUID& guid) {
    wchar_t text[40]{};
    if (!StringFromGUID2(guid, text, 40)) return {};
    std::wstring out(text);
    if (out.size() > 2) out = out.substr(1, out.size() - 2);
    return utf8(out);
}

// HRESULTs are recorded as text so a JSON reader never sees a negative int that looks like a count.
std::string hr_text(HRESULT hr) {
    char buffer[16];
    sprintf_s(buffer, "0x%08lx", static_cast<unsigned long>(hr));
    return buffer;
}

std::wstring absolute_path(const std::wstring& path) {
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD size = GetFullPathNameW(path.c_str(), MAX_PATH * 4, buffer, nullptr);
    return size && size < MAX_PATH * 4 ? std::wstring(buffer, size) : path;
}

// Creates a new file; an existing file is never overwritten.
DWORD write_new_file(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error ? error : ERROR_WRITE_FAULT;
    }
    DWORD written = 0;
    DWORD error = ERROR_SUCCESS;
    if (!WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) || written != text.size()) {
        error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
    }
    CloseHandle(file);
    if (error != ERROR_SUCCESS) DeleteFileW(path.c_str());
    return error;
}

struct Recorder {
    HANDLE file = INVALID_HANDLE_VALUE;
    unsigned failures = 0;

    Recorder() = default;
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    bool open(const std::wstring& path) {
        // Write-through: the calls this tool records can take the machine down, and a record that only
        // reached the cache would lose exactly the step we needed to see.
        file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
        return file != INVALID_HANDLE_VALUE;
    }
    void write(const Json& record) {
        const std::string line = record.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
        DWORD written = 0;
        if (!WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) || written != line.size()) ++failures;
    }
    ~Recorder() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

// The layer's own `State` value, as CmService keeps it. A layer that has been persisted (anything but 1)
// is not something this session created, and deleting one would be exactly the mistake the rules forbid.
Json layer_registry_state(const std::wstring& layer_id) {
    Json out{{"key_found", false}, {"state", nullptr}};
    const std::wstring path =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Containers\\CmService\\Layers\\" + layer_id;
    HKEY key = nullptr;
    const LSTATUS opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_QUERY_VALUE, &key);
    if (opened != ERROR_SUCCESS) {
        out["open_error"] = static_cast<uint32_t>(opened);
        return out;
    }
    out["key_found"] = true;
    DWORD state = 0;
    DWORD size = sizeof(state);
    DWORD type = 0;
    if (RegQueryValueExW(key, L"State", nullptr, &type, reinterpret_cast<LPBYTE>(&state), &size) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        out["state"] = state;
    }
    RegCloseKey(key);
    return out;
}

Json os_build() {
    HKEY key = nullptr;
    Json out{{"build", nullptr}, {"ubr", nullptr}};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return out;
    }
    wchar_t text[64]{};
    DWORD size = sizeof(text);
    if (RegQueryValueExW(key, L"CurrentBuild", nullptr, nullptr, reinterpret_cast<LPBYTE>(text), &size) == ERROR_SUCCESS) {
        out["build"] = utf8(text);
    }
    DWORD ubr = 0;
    size = sizeof(ubr);
    if (RegQueryValueExW(key, L"UBR", nullptr, nullptr, reinterpret_cast<LPBYTE>(&ubr), &size) == ERROR_SUCCESS) out["ubr"] = ubr;
    RegCloseKey(key);
    return out;
}

// Integrity level RID and elevation of the current token: calls into CmService are access checked.
Json token_info() {
    Json out{{"integrity_level", nullptr}, {"elevated", nullptr}};
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return out;
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<uint8_t> buffer(size ? size : 1);
    if (size && GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), size, &size)) {
        auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data());
        const UCHAR* count = GetSidSubAuthorityCount(label->Label.Sid);
        if (count && *count > 0) out["integrity_level"] = hex64(*GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(*count - 1)));
    }
    TOKEN_ELEVATION elevation{};
    size = sizeof(elevation);
    if (GetTokenInformation(token, TokenElevation, &elevation, size, &size)) out["elevated"] = elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return out;
}

std::string sha256_of(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            std::vector<uint8_t> buffer(65536);
            DWORD read = 0;
            while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0) {
                BCryptHashData(hash, buffer.data(), read, 0);
            }
            uint8_t digest[32]{};
            if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
                char text[65]{};
                for (int i = 0; i < 32; ++i) sprintf_s(text + i * 2, 3, "%02X", digest[i]);
                out = text;
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    CloseHandle(file);
    return out;
}

Json module_identity(HMODULE module) {
    Json out;
    wchar_t path[MAX_PATH * 2]{};
    const DWORD size = GetModuleFileNameW(module, path, MAX_PATH * 2);
    out["path"] = size ? Json(utf8(std::wstring(path, size))) : Json(nullptr);
    out["base"] = hex64(reinterpret_cast<uintptr_t>(module));
    if (size) {
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &attributes)) {
            out["bytes"] = (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
        }
        out["sha256"] = sha256_of(path);
        DWORD ignored = 0;
        const DWORD info_size = GetFileVersionInfoSizeW(path, &ignored);
        if (info_size) {
            std::vector<uint8_t> info(info_size);
            if (GetFileVersionInfoW(path, 0, info_size, info.data())) {
                VS_FIXEDFILEINFO* fixed = nullptr;
                UINT length = 0;
                if (VerQueryValueW(info.data(), L"\\", reinterpret_cast<LPVOID*>(&fixed), &length) && fixed) {
                    char text[64];
                    sprintf_s(text, "%u.%u.%u.%u", HIWORD(fixed->dwFileVersionMS), LOWORD(fixed->dwFileVersionMS),
                              HIWORD(fixed->dwFileVersionLS), LOWORD(fixed->dwFileVersionLS));
                    out["file_version"] = text;
                }
            }
        }
    }
    return out;
}

struct Options {
    std::wstring command;
    std::wstring out;
    std::wstring library = L"cmclient.dll";
    std::wstring label;
    std::wstring metadata;          // create: path to the LayerMetadata JSON the service will read
    std::wstring layer_id;          // delete: the one layer to act on, always named explicitly
    std::wstring worker;            // materialize: program run after the layer is prepared
    std::wstring worker_args;       // materialize: its command line (without the program name)
    std::wstring turbostack;        // materialize: full path to the servicing stack's turbostack.dll
    std::wstring host_root = L"C:\\";   // materialize: the image the nucleus is derived from
    // materialize: the nucleus image type. Empty means the zero GUID, which is what we have always
    // used; turbostack branches on one specific GUID, so naming it selects the other path. parse()
    // converts the text once into image_type_guid so the call site has nothing left to get wrong.
    std::wstring image_type;
    // materialize: path to the recipe's Adjustments.json. Empty means the step is skipped.
    std::wstring adjustments;
    GUID image_type_guid{};
    bool image_type_set = false;
    bool setup_view = false;        // materialize: call CmsServicingSetupViewOfLayer
    bool nucleus = false;           // materialize: call turbostack!InitializeContainerBaseImage
    bool worker_in_silo = false;    // materialize: put the worker into the layer's silo job
    bool worker_launch_api = false; // materialize: start the worker with container.dll's own launcher
    // materialize: run the worker as NT SERVICE\TrustedInstaller by borrowing the running service's
    // token. That is the identity the real servicing pipeline uses, and the one schtasks cannot give.
    bool worker_as_trustedinstaller = false;
    int client_id = 31;             // create: _CMS_CLIENT_ID, 1..32; 31 is what the live Sandbox layer uses
    bool confirmed = false;         // create: explicit opt-in, because this changes state
    bool confirmed_delete = false;  // delete: separate opt-in; deleting is not implied by creating
    // delete: also act on a layer that has been persisted. Experiment layers that ran through
    // materialize are persisted, so the State 1 guard alone leaves them behind; this is the deliberate
    // way to clean them up, and it still only ever touches the one layer named on the command line.
    bool force_delete_persisted = false;
    bool wait_ready = false;        // create: call CmsServicingWaitForPlatformReady after creating
    bool persist = false;           // create: call CmsServicingPersistLayer after creating
    bool delete_after = false;      // create: delete the layer we just made before closing the handle
};

bool parse(Options& options, std::wstring& error) {
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) {
        error = L"CommandLineToArgvW failed";
        return false;
    }
    bool ok = true;
    if (count < 2) {
        error = L"Expected command: info | create";
        ok = false;
    } else {
        options.command = argv[1];
    }
    for (int i = 2; i < count && ok; ++i) {
        const std::wstring name = argv[i];
        // Flags take no value; everything else needs one.
        if (name == L"--confirm-create-layer") { options.confirmed = true; continue; }
        if (name == L"--confirm-delete-layer") { options.confirmed_delete = true; continue; }
        if (name == L"--force-delete-persisted") { options.force_delete_persisted = true; continue; }
        if (name == L"--wait-ready") { options.wait_ready = true; continue; }
        if (name == L"--persist") { options.persist = true; continue; }
        if (name == L"--delete-after") { options.delete_after = true; continue; }
        if (name == L"--setup-view") { options.setup_view = true; continue; }
        if (name == L"--nucleus") { options.nucleus = true; continue; }
        if (name == L"--worker-in-silo") { options.worker_in_silo = true; continue; }
        if (name == L"--worker-launch-api") { options.worker_launch_api = true; continue; }
        if (name == L"--worker-as-trustedinstaller") { options.worker_as_trustedinstaller = true; continue; }
        if (i + 1 >= count) {
            error = L"Missing value for " + name;
            ok = false;
            break;
        }
        const std::wstring value = argv[++i];
        if (name == L"--out") options.out = value;
        else if (name == L"--library") options.library = value;
        else if (name == L"--label") options.label = value;
        else if (name == L"--metadata") options.metadata = value;
        else if (name == L"--layer-id") options.layer_id = value;
        else if (name == L"--worker") options.worker = value;
        else if (name == L"--worker-args") options.worker_args = value;
        else if (name == L"--turbostack") options.turbostack = value;
        else if (name == L"--host-root") options.host_root = value;
        else if (name == L"--image-type") options.image_type = value;
        else if (name == L"--adjust") options.adjustments = value;
        else if (name == L"--client-id") {
            wchar_t* end = nullptr;
            const long parsed = wcstol(value.c_str(), &end, 10);
            if (!end || *end != L'\0' || parsed < 1 || parsed > 32) {
                error = L"--client-id must be 1..32 (the service rejects anything else)";
                ok = false;
            } else {
                options.client_id = static_cast<int>(parsed);
            }
        } else {
            error = L"Unknown option: " + name;
            ok = false;
        }
    }
    LocalFree(argv);
    if (!ok) return false;
    if (options.command != L"info" && options.command != L"create" && options.command != L"delete" &&
        options.command != L"materialize" && options.command != L"ready") {
        error = L"Unknown command: " + options.command;
        return false;
    }
    if (options.out.empty()) {
        error = L"--out is required";
        return false;
    }
    if ((options.command == L"create" || options.command == L"materialize") && options.metadata.empty()) {
        error = L"--metadata FILE is required for " + options.command;
        return false;
    }
    // delete never searches for a layer: the caller names exactly one, so a typo cannot widen the blast
    // radius to a layer we did not create.
    if ((options.command == L"delete" || options.command == L"ready") && options.layer_id.empty()) {
        error = L"--layer-id GUID is required for " + options.command;
        return false;
    }
    // Creating does not imply deleting, so --delete-after needs the delete opt-in of its own.
    if (options.delete_after && !options.confirmed_delete) {
        error = L"--delete-after also needs --confirm-delete-layer";
        return false;
    }
    // Launching into a container needs a container: --setup-view is what produces one.
    if (options.worker_launch_api && !options.setup_view) {
        error = L"--worker-launch-api needs --setup-view (it has no container object otherwise)";
        return false;
    }
    // container.dll's launcher picks the identity itself, so the two ways of starting the worker
    // cannot both be in force; refusing here keeps the record from claiming an identity it did not use.
    if (options.worker_as_trustedinstaller && options.worker_launch_api) {
        error = L"--worker-as-trustedinstaller cannot be combined with --worker-launch-api";
        return false;
    }
    if (options.worker_as_trustedinstaller && options.worker.empty()) {
        error = L"--worker-as-trustedinstaller needs --worker";
        return false;
    }
    // Parse the image type once, here, so the call site cannot drift from this check.
    if (!options.image_type.empty()) {
        const std::wstring braced = L"{" + options.image_type + L"}";
        if (FAILED(IIDFromString(braced.c_str(), &options.image_type_guid))) {
            error = L"--image-type must be a GUID without braces";
            return false;
        }
        options.image_type_set = true;
        // The image type is an argument to the nucleus call and nothing else. Accepting it without
        // --nucleus would silently turn a comparison run into a run that took no branch at all.
        if (!options.nucleus) {
            error = L"--image-type has no effect without --nucleus";
            return false;
        }
    }
    // Deleting a persisted layer is a second, louder opt-in: the State 1 guard is what keeps a typo
    // from reaching a layer this session did not create, so overriding it must be deliberate.
    if (options.force_delete_persisted && !options.confirmed_delete) {
        error = L"--force-delete-persisted also needs --confirm-delete-layer";
        return false;
    }
    return true;
}

int report(const std::wstring& message, int code) {
    fwprintf(stderr, L"LayerProbe: %s\n", message.c_str());
    return code;
}

// Output files, the loaded library, and the running record: shared by both commands so that a run that
// dies mid-call still leaves the same evidence shape behind.
struct Session {
    std::wstring run_id;
    std::wstring stem;
    Recorder records;
    HMODULE module = nullptr;
    DWORD load_error = ERROR_SUCCESS;
    unsigned seq = 0;

    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    ~Session() {
        if (module) FreeLibrary(module);
    }

    // Writes the summary, releases the library and returns the exit code.
    int finish(Json summary, int exit_code) {
        summary["finished_at"] = timestamp();
        summary["record_write_failures"] = records.failures;
        summary["exit_code"] = exit_code;
        if (write_new_file(stem + L".summary.json", summary.dump(2) + "\n") != ERROR_SUCCESS) {
            return report(L"Cannot write summary", 1);
        }
        return exit_code;
    }
};

// Creates DIR, opens the record, loads the library and writes the start record. Returns 0 on success,
// otherwise the exit code to return (the start record is written even when the library is missing).
int begin(const Options& options, const char* kind, Session& session, Json extra) {
    session.run_id = new_run_id();
    const std::wstring directory = absolute_path(options.out);
    // SHCreateDirectoryEx, not CreateDirectory: the caller usually passes a path whose parent is new too.
    const int made = SHCreateDirectoryExW(nullptr, directory.c_str(), nullptr);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS && made != ERROR_FILE_EXISTS) {
        return report(L"Cannot create " + directory + L" (error " + std::to_wstring(made) + L")", 1);
    }
    session.stem = directory + L"\\layerprobe-" + session.run_id;
    if (!session.records.open(session.stem + L".calls.jsonl")) {
        return report(L"Cannot create " + session.stem + L".calls.jsonl", 1);
    }

    // LoadLibraryW, not an import: the library is undocumented and may be missing on a host without the
    // feature. A missing library must be a recorded result, not a start-up failure.
    session.module = LoadLibraryExW(options.library.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    session.load_error = session.module ? ERROR_SUCCESS : GetLastError();

    Json start{{"kind", kind}, {"schema_version", 1}, {"tool_version", kToolVersion},
               {"run_id", utf8(session.run_id)}, {"pid", GetCurrentProcessId()}, {"started_at", timestamp()},
               {"label", utf8(options.label)}, {"library", utf8(options.library)}, {"os", os_build()},
               {"token", token_info()}, {"loaded", session.module != nullptr}, {"load_error", session.load_error},
               {"module", session.module ? module_identity(session.module) : Json(nullptr)},
               {"calls_file", utf8(session.stem + L".calls.jsonl")},
               {"summary_file", utf8(session.stem + L".summary.json")},
               // The header promises the start record holds the command line, and an option that is
               // only read later (--image-type) is invisible without it. No credentials pass here.
               {"command_line", utf8(GetCommandLineW() ? GetCommandLineW() : L"")}};
    for (auto& [key, value] : extra.items()) start[key] = value;
    if (write_new_file(session.stem + L".start.json", start.dump(2) + "\n") != ERROR_SUCCESS) {
        return report(L"Cannot write start record", 1);
    }
    return 0;
}

// Resolves one export and records the attempt. Returns the address, or nullptr.
FARPROC resolve(Session& session, const wchar_t* name, const char* group, unsigned* resolved, unsigned* missing) {
    const FARPROC address = GetProcAddress(session.module, utf8(name).c_str());
    const DWORD error = address ? ERROR_SUCCESS : GetLastError();
    Json record{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "resolve"}, {"group", group},
                {"name", utf8(name)}, {"resolved", address != nullptr}};
    if (address) {
        if (resolved) ++*resolved;
        record["address"] = hex64(reinterpret_cast<uintptr_t>(address));
        record["rva"] = hex64(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(session.module));
    } else {
        if (missing) ++*missing;
        record["error"] = error;
    }
    session.records.write(record);
    return address;
}

int run_info(const Options& options) {
    Session session;
    if (const int code = begin(options, "layerprobe.info.start", session, Json::object()); code != 0) return code;
    if (!session.module) {
        return session.finish(Json{{"kind", "layerprobe.info.summary"}, {"schema_version", 1},
                                   {"run_id", utf8(session.run_id)}, {"resolved", 0}, {"missing", 0},
                                   {"outcome", "library_not_loaded"}, {"load_error", session.load_error}},
                              3);
    }

    unsigned resolved = 0, missing = 0;
    for (const wchar_t* name : kServicingExports) resolve(session, name, "servicing", &resolved, &missing);
    for (const wchar_t* name : kContainerExports) resolve(session, name, "container", &resolved, &missing);

    const int exit_code = missing == 0 ? 0 : 4;
    const int code = session.finish(
        Json{{"kind", "layerprobe.info.summary"}, {"schema_version", 1}, {"run_id", utf8(session.run_id)},
             {"resolved", resolved}, {"missing", missing},
             {"note", "resolving a name proves the export exists, not that it can be called"},
             {"outcome", missing == 0 ? "all_resolved" : "some_missing"}},
        exit_code);
    if (code == exit_code) {
        wprintf(L"resolved %u, missing %u -> %s\n", resolved, missing, (session.stem + L".summary.json").c_str());
    }
    return code;
}

// Asks CmService for a new layer. Every step is written before it runs, so a call that kills the process
// still leaves the last attempted step in the record.
int run_create(const Options& options) {
    const std::wstring metadata = absolute_path(options.metadata);
    Session session;
    Json extra{{"command", "create"},
               {"metadata_path", utf8(metadata)},
               {"client_id", options.client_id},
               {"confirmed", options.confirmed},
               {"steps", Json::array()}};
    for (const char* step : {"create"}) extra["steps"].push_back(step);
    if (options.wait_ready) extra["steps"].push_back("wait_for_platform_ready");
    if (options.persist) extra["steps"].push_back("persist");
    if (options.delete_after) extra["steps"].push_back("delete");
    extra["steps"].push_back("close");
    if (const int code = begin(options, "layerprobe.create.start", session, extra); code != 0) return code;

    auto summary = [&](const char* outcome) {
        return Json{{"kind", "layerprobe.create.summary"}, {"schema_version", 1},
                    {"run_id", utf8(session.run_id)}, {"outcome", outcome}};
    };

    // Opt-in first: refusing is a recorded result, not a silent no-op.
    if (!options.confirmed) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "missing --confirm-create-layer"}});
        return session.finish(summary("refused_not_confirmed"), 5);
    }
    if (!session.module) {
        Json out = summary("library_not_loaded");
        out["load_error"] = session.load_error;
        return session.finish(out, 3);
    }
    // A missing file comes back from the service as the same 0x8007000D an encoding mistake does, so
    // check it here where we can still say which it was.
    if (GetFileAttributesW(metadata.c_str()) == INVALID_FILE_ATTRIBUTES) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "metadata file not found"}, {"path", utf8(metadata)}});
        return session.finish(summary("metadata_missing"), 2);
    }

    unsigned missing = 0;
    auto create_layer = reinterpret_cast<PfnCreateLayer>(resolve(session, L"CmsServicingCreateLayer", "servicing", nullptr, &missing));
    auto get_id = reinterpret_cast<PfnGetLayerId>(resolve(session, L"CmsServicingGetLayerId", "servicing", nullptr, &missing));
    auto get_path = reinterpret_cast<PfnGetLayerPath>(resolve(session, L"CmsServicingGetLayerPath", "servicing", nullptr, &missing));
    auto close_layer = reinterpret_cast<PfnCloseLayer>(resolve(session, L"CmsServicingCloseLayer", "servicing", nullptr, &missing));
    auto wait_ready = reinterpret_cast<PfnWaitForPlatformReady>(resolve(session, L"CmsServicingWaitForPlatformReady", "servicing", nullptr, &missing));
    auto persist = reinterpret_cast<PfnPersistLayer>(resolve(session, L"CmsServicingPersistLayer", "servicing", nullptr, &missing));
    auto delete_layer = reinterpret_cast<PfnDeleteLayer>(resolve(session, L"CmsServicingDeleteLayer", "servicing", nullptr, &missing));
    if (missing != 0) {
        Json out = summary("some_missing");
        out["missing"] = missing;
        return session.finish(out, 4);
    }

    // Records a step before calling, so the record names the call that did not come back.
    auto step = [&](const char* op, Json detail) {
        detail["seq"] = ++session.seq;
        detail["at"] = timestamp();
        detail["op"] = op;
        detail["phase"] = "before";
        session.records.write(detail);
        return session.seq;
    };
    auto done = [&](unsigned seq, const char* op, HRESULT hr, Json detail) {
        detail["seq"] = seq;
        detail["at"] = timestamp();
        detail["op"] = op;
        detail["phase"] = "after";
        detail["hr"] = hr_text(hr);
        detail["succeeded"] = SUCCEEDED(hr);
        session.records.write(detail);
    };

    const CmsLayerProperties props{metadata.c_str(), nullptr};  // extended_props MUST be null (29683 unique ptr)
    void* layer = nullptr;
    const unsigned create_seq = step("create_layer", Json{{"client_id", options.client_id},
                                                          {"metadata_path", utf8(metadata)},
                                                          {"properties_bytes", sizeof(props)}});
    const HRESULT created = create_layer(options.client_id, &props, &layer);
    done(create_seq, "create_layer", created, Json{{"handle", hex64(reinterpret_cast<uintptr_t>(layer))}});

    if (FAILED(created) || !layer) {
        Json out = summary(FAILED(created) ? "create_failed" : "create_returned_no_handle");
        out["create_hr"] = hr_text(created);
        return session.finish(out, 6);
    }

    // The id and path are read out of the handle object, so they are the service's answer, not ours.
    GUID id{};
    get_id(&id, layer);
    const wchar_t* path = get_path(layer);
    const std::string layer_id = guid_text(id);
    const std::string layer_path = path ? utf8(path) : std::string();
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_identity"},
                               {"layer_id", layer_id}, {"layer_path", layer_path}});

    Json out = summary("created");
    out["create_hr"] = hr_text(created);
    out["layer_id"] = layer_id;
    out["layer_path"] = layer_path;

    if (options.wait_ready) {
        const unsigned seq = step("wait_for_platform_ready", Json::object());
        const HRESULT hr = wait_ready(layer);
        done(seq, "wait_for_platform_ready", hr, Json::object());
        out["wait_ready_hr"] = hr_text(hr);
    }
    if (options.persist) {
        const unsigned seq = step("persist_layer", Json::object());
        const HRESULT hr = persist(layer);
        done(seq, "persist_layer", hr, Json::object());
        out["persist_hr"] = hr_text(hr);
        if (FAILED(hr)) out["outcome"] = "created_persist_failed";
    }
    if (options.delete_after) {
        const unsigned seq = step("delete_layer", Json{{"layer_id", layer_id}});
        const HRESULT hr = delete_layer(layer);
        done(seq, "delete_layer", hr, Json::object());
        out["delete_hr"] = hr_text(hr);
        out["outcome"] = SUCCEEDED(hr) ? "created_then_deleted" : "created_delete_failed";
    }

    const unsigned close_seq = step("close_layer", Json::object());
    const HRESULT closed = close_layer(&layer);
    done(close_seq, "close_layer", closed, Json{{"handle_after", hex64(reinterpret_cast<uintptr_t>(layer))}});
    out["close_hr"] = hr_text(closed);

    const int code = session.finish(out, 0);
    if (code == 0) wprintf(L"layer %hs at %hs\n", layer_id.c_str(), layer_path.c_str());
    return code;
}

// Opens one named layer and deletes it. Nothing here enumerates: the id comes from the command line, so
// this can only ever act on a layer the caller already knows about.
// Opens one named layer and calls CmsServicingWaitForPlatformReady on it.
//
// PersistLayer leaves the layer's own key at State 3, the same value the layer the OS built carries,
// but its storage and snapshot records sit at State 1 while the OS layer's are at State 2 and have a
// folder on disk (observed). WaitForPlatformReady is the step the servicing orchestrator runs after
// PersistLayer, and this is how we find out whether it is what moves them.
//
// Opening is enough to act, so the only guard is that the registry must already know the layer: that
// keeps a typo from reaching the service with a GUID that names nothing.
int run_ready(const Options& options) {
    Session session;
    Json extra{{"command", "ready"}, {"layer_id", utf8(options.layer_id)}, {"client_id", options.client_id}};
    if (const int code = begin(options, "layerprobe.ready.start", session, extra); code != 0) return code;

    auto summary = [&](const char* outcome) {
        return Json{{"kind", "layerprobe.ready.summary"}, {"schema_version", 1},
                    {"run_id", utf8(session.run_id)}, {"requested_layer_id", utf8(options.layer_id)},
                    {"outcome", outcome}};
    };
    if (!session.module) {
        Json out = summary("library_not_loaded");
        out["load_error"] = session.load_error;
        return session.finish(out, 3);
    }
    GUID wanted{};
    const std::wstring braced = L"{" + options.layer_id + L"}";
    if (FAILED(IIDFromString(braced.c_str(), &wanted))) {
        return session.finish(summary("bad_layer_id"), 2);
    }
    const Json before = layer_registry_state(options.layer_id);
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_registry_state"},
                               {"phase", "before"}, {"detail", before}});
    if (!before.value("key_found", false)) {
        Json out = summary("refused_layer_not_registered");
        out["layer_registry_state"] = before;
        return session.finish(out, 5);
    }

    unsigned missing = 0;
    auto open_layer = reinterpret_cast<PfnOpenLayer>(resolve(session, L"CmsOpenLayer", "container", nullptr, &missing));
    auto wait_ready =
        reinterpret_cast<PfnWaitForPlatformReady>(resolve(session, L"CmsServicingWaitForPlatformReady", "servicing", nullptr, &missing));
    auto close_layer = reinterpret_cast<PfnCloseLayer>(resolve(session, L"CmsServicingCloseLayer", "servicing", nullptr, &missing));
    if (missing != 0) {
        Json out = summary("some_missing");
        out["missing"] = missing;
        return session.finish(out, 4);
    }

    void* layer = nullptr;
    const HRESULT opened = open_layer(&wanted, options.client_id, &layer);
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "open_layer"},
                               {"hr", hr_text(opened)}, {"succeeded", SUCCEEDED(opened)}});
    if (FAILED(opened) || !layer) {
        Json out = summary("open_failed");
        out["open_hr"] = hr_text(opened);
        out["layer_registry_state"] = before;
        return session.finish(out, 6);
    }

    Json out = summary("waited");
    out["layer_registry_state_before"] = before;
    const ULONGLONG started = GetTickCount64();
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "wait_for_platform_ready"},
                               {"phase", "before"}});
    const HRESULT waited = wait_ready(layer);
    out["elapsed_ms"] = GetTickCount64() - started;
    session.records.write(Json{{"seq", session.seq}, {"at", timestamp()}, {"op", "wait_for_platform_ready"},
                               {"phase", "after"}, {"hr", hr_text(waited)}, {"succeeded", SUCCEEDED(waited)},
                               {"elapsed_ms", out["elapsed_ms"]}});
    out["wait_ready_hr"] = hr_text(waited);
    out["close_hr"] = hr_text(close_layer(&layer));
    const Json after = layer_registry_state(options.layer_id);
    out["layer_registry_state_after"] = after;
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_registry_state"},
                               {"phase", "after"}, {"detail", after}});
    if (FAILED(waited)) out["outcome"] = "wait_failed";
    const int exit_code = SUCCEEDED(waited) ? 0 : 6;
    const int code = session.finish(out, exit_code);
    if (code == exit_code) {
        wprintf(L"ready %hs -> %hs\n", utf8(options.layer_id).c_str(), hr_text(waited).c_str());
    }
    return code;
}

int run_delete(const Options& options) {
    Session session;
    Json extra{{"command", "delete"}, {"layer_id", utf8(options.layer_id)}, {"client_id", options.client_id},
               {"confirmed", options.confirmed_delete},
               {"force_delete_persisted", options.force_delete_persisted}};
    if (const int code = begin(options, "layerprobe.delete.start", session, extra); code != 0) return code;

    auto summary = [&](const char* outcome) {
        return Json{{"kind", "layerprobe.delete.summary"}, {"schema_version", 1},
                    {"run_id", utf8(session.run_id)}, {"requested_layer_id", utf8(options.layer_id)},
                    {"outcome", outcome}};
    };
    if (!options.confirmed_delete) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "missing --confirm-delete-layer"}});
        return session.finish(summary("refused_not_confirmed"), 5);
    }
    if (!session.module) {
        Json out = summary("library_not_loaded");
        out["load_error"] = session.load_error;
        return session.finish(out, 3);
    }

    GUID wanted{};
    const std::wstring braced = L"{" + options.layer_id + L"}";
    // IIDFromString, not CLSIDFromString: the latter can fall back to a ProgID registry lookup.
    if (FAILED(IIDFromString(braced.c_str(), &wanted))) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "--layer-id is not a GUID"}});
        return session.finish(summary("bad_layer_id"), 2);
    }

    // Only a layer that has not been persisted can be one this session created. Anything else belongs to
    // the machine and must not be deleted, however correctly it was named.
    const Json state = layer_registry_state(options.layer_id);
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_registry_state"},
                               {"layer_id", utf8(options.layer_id)}, {"detail", state}});
    const bool known = state.value("key_found", false) && state["state"].is_number_unsigned();
    const unsigned state_value = known ? state["state"].get<unsigned>() : 0u;
    const bool unpersisted = known && state_value == 1u;
    // --force-delete-persisted widens the guard by exactly one case: a layer the registry knows and
    // reports as persisted. A layer the registry does not know at all is still refused, so a typo in
    // the GUID cannot reach the service.
    const bool forced = !unpersisted && known && state_value != 1u && options.force_delete_persisted;
    if (!unpersisted && !forced) {
        Json out = summary("refused_not_an_unpersisted_layer");
        out["layer_registry_state"] = state;
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "layer is not one this tool may delete"}});
        return session.finish(out, 5);
    }
    if (forced) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "forced"},
                                   {"reason", "--force-delete-persisted: deleting a layer the registry reports as persisted"},
                                   {"layer_registry_state", state}});
    }

    unsigned missing = 0;
    auto open_layer = reinterpret_cast<PfnOpenLayer>(resolve(session, L"CmsOpenLayer", "container", nullptr, &missing));
    auto get_id = reinterpret_cast<PfnGetLayerId>(resolve(session, L"CmsServicingGetLayerId", "servicing", nullptr, &missing));
    auto get_path = reinterpret_cast<PfnGetLayerPath>(resolve(session, L"CmsServicingGetLayerPath", "servicing", nullptr, &missing));
    auto delete_layer = reinterpret_cast<PfnDeleteLayer>(resolve(session, L"CmsServicingDeleteLayer", "servicing", nullptr, &missing));
    auto close_layer = reinterpret_cast<PfnCloseLayer>(resolve(session, L"CmsServicingCloseLayer", "servicing", nullptr, &missing));
    if (missing != 0) {
        Json out = summary("some_missing");
        out["missing"] = missing;
        return session.finish(out, 4);
    }

    void* layer = nullptr;
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "open_layer"},
                               {"phase", "before"}, {"layer_id", utf8(options.layer_id)}});
    const HRESULT opened = open_layer(&wanted, options.client_id, &layer);
    session.records.write(Json{{"seq", session.seq}, {"at", timestamp()}, {"op", "open_layer"},
                               {"phase", "after"}, {"hr", hr_text(opened)}, {"succeeded", SUCCEEDED(opened)},
                               {"handle", hex64(reinterpret_cast<uintptr_t>(layer))}});
    if (FAILED(opened) || !layer) {
        Json out = summary("open_failed");
        out["open_hr"] = hr_text(opened);
        return session.finish(out, 6);
    }

    // Re-read the id out of the handle: if the service handed us a different layer, stop before deleting.
    GUID got{};
    get_id(&got, layer);
    // get_path points into the handle object, so it dies with close_layer. Copy it while it is alive:
    // the path is what we check afterwards to see whether the delete actually removed anything.
    const wchar_t* path_ptr = get_path(layer);
    const std::wstring layer_path = path_ptr ? path_ptr : L"";
    Json out = summary("deleted");
    out["forced"] = forced;
    out["layer_registry_state"] = state;
    out["opened_layer_id"] = guid_text(got);
    out["layer_path"] = utf8(layer_path);
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_identity"},
                               {"layer_id", out["opened_layer_id"]}, {"layer_path", out["layer_path"]}});
    if (!IsEqualGUID(got, wanted)) {
        close_layer(&layer);
        out["outcome"] = "identity_mismatch";
        return session.finish(out, 7);
    }

    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "delete_layer"}, {"phase", "before"}});
    const HRESULT deleted = delete_layer(layer);
    session.records.write(Json{{"seq", session.seq}, {"at", timestamp()}, {"op", "delete_layer"},
                               {"phase", "after"}, {"hr", hr_text(deleted)}, {"succeeded", SUCCEEDED(deleted)}});
    const HRESULT closed = close_layer(&layer);
    out["delete_hr"] = hr_text(deleted);
    out["close_hr"] = hr_text(closed);

    // H-30 observed CmsServicingDeleteLayer returning S_OK while the registry key and the directory
    // stayed put, so the HRESULT alone does not say the layer is gone. Look, and report what is there.
    const Json after = layer_registry_state(options.layer_id);
    const bool key_gone = !after.value("key_found", false);
    const bool dir_gone = layer_path.empty() ||
                          GetFileAttributesW(layer_path.c_str()) == INVALID_FILE_ATTRIBUTES;
    out["removed_registry_key"] = key_gone;
    out["removed_directory"] = dir_gone;
    out["layer_registry_state_after"] = after;
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "verify_removed"},
                               {"removed_registry_key", key_gone}, {"removed_directory", dir_gone},
                               {"layer_registry_state", after}});

    if (FAILED(deleted)) {
        out["outcome"] = "delete_failed";
    } else if (!key_gone || !dir_gone) {
        // Saying "deleted" here would make a caller believe the layer is gone when it is not.
        out["outcome"] = "delete_returned_ok_but_present";
    } else if (forced) {
        out["outcome"] = "deleted_forced";
    }
    const int exit_code = (SUCCEEDED(deleted) && key_gone && dir_gone) ? 0 : 6;
    const int code = session.finish(out, exit_code);
    if (code == exit_code) {
        wprintf(L"delete %hs -> %hs (key gone %d, directory gone %d)\n", utf8(options.layer_id).c_str(),
                hr_text(deleted).c_str(), key_gone ? 1 : 0, dir_gone ? 1 : 0);
    }
    return code;
}

// What is the value CmsServicingSetupViewOfLayer handed back? If the service duplicated a real handle
// into us it is usable; if it is only the server's handle value it is meaningless here. Asking is
// cheap and the answer decides whether we can put a worker into the layer's silo.
Json describe_view_handle(void* value) {
    Json out{{"value", hex64(reinterpret_cast<uintptr_t>(value))}};
    if (!value) {
        out["kind"] = "null";
        return out;
    }
    DWORD flags = 0;
    const bool valid = GetHandleInformation(value, &flags) != 0;
    out["valid_in_this_process"] = valid;
    const DWORD handle_error = valid ? ERROR_SUCCESS : GetLastError();
    if (!valid) {
        out["error"] = handle_error;
        out["kind"] = "not_ours";
        return out;
    }
    out["handle_flags"] = flags;
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    // Is it a silo, or only a job with silo settings attached? A process assigned to a plain job keeps
    // the host object namespace, which is what the layer view would have to replace.
    struct SiloBasicInformation {
        ULONG silo_id;
        ULONG silo_parent_id;
        ULONG number_of_processes;
        BOOLEAN is_in_server_silo;
        UCHAR reserved[3];
    } silo{};
    DWORD silo_returned = 0;
    constexpr int kJobObjectSiloBasicInformation = 29;
    const BOOL is_silo = QueryInformationJobObject(
        value, static_cast<JOBOBJECTINFOCLASS>(kJobObjectSiloBasicInformation), &silo, sizeof(silo), &silo_returned);
    const DWORD silo_error = is_silo ? ERROR_SUCCESS : GetLastError();
    if (is_silo) {
        out["silo_query"] = "answered";
        out["silo_id"] = silo.silo_id;
        out["silo_parent_id"] = silo.silo_parent_id;
        out["silo_processes"] = silo.number_of_processes;
        out["in_server_silo"] = silo.is_in_server_silo != 0;
    } else {
        // ERROR_BAD_LENGTH means the class or the struct we guessed is wrong, which says nothing about
        // whether the job is a silo. Only a query that answers can say that.
        out["silo_query"] = silo_error == ERROR_BAD_LENGTH ? "inconclusive (wrong class or struct size)"
                                                           : "failed";
        out["silo_query_error"] = silo_error;
        out["silo_query_class"] = kJobObjectSiloBasicInformation;
        out["silo_query_struct_bytes"] = static_cast<unsigned>(sizeof(silo));
    }

    DWORD returned = 0;
    const BOOL is_job = QueryInformationJobObject(value, JobObjectBasicAccountingInformation, &accounting,
                                                  sizeof(accounting), &returned);
    const DWORD query_error = is_job ? ERROR_SUCCESS : GetLastError();
    if (is_job) {
        out["kind"] = "job";
        out["active_processes"] = accounting.ActiveProcesses;
        out["total_processes"] = accounting.TotalProcesses;
    } else {
        out["kind"] = "handle_but_not_a_job";
        out["query_error"] = query_error;
    }
    return out;
}

// Borrows a primary token from the running TrustedInstaller service.
//
// The real servicing pipeline's worker runs as NT SERVICE\TrustedInstaller, and the layer's WinSxS is
// owned by that account - SYSTEM cannot even create a directory under it (observed). schtasks accepts
// the account name but silently runs as SYSTEM, so this is the only way to test that identity.
//
// The caller must already be SYSTEM (or hold SeDebugPrivilege and SeImpersonatePrivilege). Every step
// is reported, so a refusal is a result rather than a silent fall back to SYSTEM.
Json open_trustedinstaller_token(HANDLE* out_token) {
    Json out{{"wanted", "NT SERVICE\\TrustedInstaller"}};
    *out_token = nullptr;

    HANDLE self = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &self)) {
        TOKEN_PRIVILEGES privileges{};
        privileges.PrivilegeCount = 1;
        if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &privileges.Privileges[0].Luid)) {
            privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(self, FALSE, &privileges, 0, nullptr, nullptr);
            out["se_debug"] = GetLastError() == ERROR_SUCCESS;
        }
        CloseHandle(self);
    }

    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        out["error"] = "OpenSCManager";
        out["last_error"] = GetLastError();
        return out;
    }
    SC_HANDLE service = OpenServiceW(manager, L"TrustedInstaller", SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        out["error"] = "OpenService";
        out["last_error"] = GetLastError();
        CloseServiceHandle(manager);
        return out;
    }
    // Already running is the normal case while CBS is active; ERROR_SERVICE_ALREADY_RUNNING is fine.
    if (!StartServiceW(service, 0, nullptr)) {
        const DWORD error = GetLastError();
        out["start_error"] = error;
        out["already_running"] = error == ERROR_SERVICE_ALREADY_RUNNING;
    } else {
        out["started_service"] = true;
    }

    DWORD pid = 0;
    for (int attempt = 0; attempt < 30 && pid == 0; ++attempt) {
        SERVICE_STATUS_PROCESS status{};
        DWORD needed = 0;
        if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status),
                                 sizeof(status), &needed) &&
            status.dwCurrentState == SERVICE_RUNNING) {
            pid = status.dwProcessId;
            break;
        }
        Sleep(200);
    }
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    out["service_pid"] = pid;
    if (pid == 0) {
        out["error"] = "service did not reach SERVICE_RUNNING";
        return out;
    }

    const HANDLE target = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!target) {
        out["error"] = "OpenProcess";
        out["last_error"] = GetLastError();
        return out;
    }
    HANDLE borrowed = nullptr;
    const BOOL opened = OpenProcessToken(target, TOKEN_DUPLICATE | TOKEN_QUERY, &borrowed);
    const DWORD open_error = opened ? ERROR_SUCCESS : GetLastError();
    CloseHandle(target);
    if (!opened) {
        out["error"] = "OpenProcessToken";
        out["last_error"] = open_error;
        return out;
    }
    HANDLE primary = nullptr;
    const BOOL duplicated = DuplicateTokenEx(borrowed, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation,
                                             TokenPrimary, &primary);
    const DWORD duplicate_error = duplicated ? ERROR_SUCCESS : GetLastError();
    CloseHandle(borrowed);
    if (!duplicated) {
        out["error"] = "DuplicateTokenEx";
        out["last_error"] = duplicate_error;
        return out;
    }
    *out_token = primary;
    out["ok"] = true;
    return out;
}

// Runs the worker and waits for it. With a silo job, the process is created suspended, assigned to the
// job and then resumed, so that it sees the layer's view of the file system rather than the host's.
// With a token, the process runs as that identity instead of ours.
Json run_worker(const std::wstring& program, const std::wstring& arguments, DWORD timeout_ms, void* silo_job,
                HANDLE as_token = nullptr) {
    Json out{{"program", utf8(program)}, {"arguments", utf8(arguments)}, {"silo", silo_job != nullptr},
             {"as_token", as_token != nullptr}};
    std::wstring line = L"\"" + program + L"\"";
    if (!arguments.empty()) line += L" " + arguments;
    std::vector<wchar_t> buffer(line.begin(), line.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const DWORD flags = CREATE_NO_WINDOW | (silo_job ? CREATE_SUSPENDED : 0u);
    const ULONGLONG started = GetTickCount64();
    const BOOL created =
        as_token ? CreateProcessAsUserW(as_token, program.c_str(), buffer.data(), nullptr, nullptr, FALSE,
                                        flags, nullptr, nullptr, &startup, &process)
                 : CreateProcessW(program.c_str(), buffer.data(), nullptr, nullptr, FALSE, flags, nullptr,
                                  nullptr, &startup, &process);
    const DWORD create_error = created ? ERROR_SUCCESS : GetLastError();
    if (!created) {
        out["started"] = false;
        out["error"] = create_error;
        return out;
    }
    out["started"] = true;
    out["pid"] = process.dwProcessId;
    if (silo_job) {
        // A silo is a job: assigning the process puts it inside, which is what makes the layer's view
        // its view of C:\. If the assignment fails the run is meaningless, so stop rather than resume.
        const BOOL assigned = AssignProcessToJobObject(silo_job, process.hProcess);
        const DWORD assign_error = assigned ? ERROR_SUCCESS : GetLastError();
        if (!assigned) {
            out["assigned_to_silo"] = false;
            out["assign_error"] = assign_error;
            TerminateProcess(process.hProcess, 1);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return out;
        }
        out["assigned_to_silo"] = true;
        const DWORD suspend_count = ResumeThread(process.hThread);
        out["resume_suspend_count"] = suspend_count;  // (DWORD)-1 means the thread never started
    }
    const DWORD waited = WaitForSingleObject(process.hProcess, timeout_ms);
    out["timed_out"] = waited == WAIT_TIMEOUT;
    if (waited == WAIT_TIMEOUT) {
        // A worker that is still writing into the layer must not outlive this call: the caller goes on
        // to persist the layer, and a half-finished install underneath that would be unexplainable.
        out["terminated"] = TerminateProcess(process.hProcess, ERROR_TIMEOUT) != 0;
        if (!out["terminated"]) out["terminate_error"] = GetLastError();
        out["terminate_wait"] = WaitForSingleObject(process.hProcess, 10000);
    }
    DWORD code = 0;
    if (waited == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code)) {
        out["exit_code"] = static_cast<uint32_t>(code);
        out["exit_code_hex"] = hr_text(static_cast<HRESULT>(code));
    }
    // The exit code belongs to the program we launched. When that program is a shell, the thing that
    // actually did the work is its child, and a shell returns 0 even when the child failed - so a
    // reader must not take this as the installer's result. Say so in the record rather than imply it.
    out["exit_code_is_of"] = utf8(program);
    out["exit_code_covers_children"] = false;
    out["elapsed_ms"] = GetTickCount64() - started;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return out;
}

// Creates a layer, holds a servicing transaction open over it while a worker fills it, then commits and
// persists. This is the shape the product's builder needs; here it exists to find out which of those
// steps the service actually requires.
int run_materialize(const Options& options) {
    const std::wstring metadata = absolute_path(options.metadata);
    Session session;
    // The nucleus arguments go in the start record, not only in the summary: this call has taken the
    // process down before (H-34), and a run that dies must still say which branch it was asking for.
    Json extra{{"command", "materialize"}, {"metadata_path", utf8(metadata)}, {"client_id", options.client_id},
               {"confirmed", options.confirmed}, {"setup_view", options.setup_view},
               {"nucleus", options.nucleus}, {"turbostack", utf8(options.turbostack)},
               {"host_root", utf8(options.host_root)},
               {"image_type_requested", utf8(options.image_type)},
               {"image_type", guid_text(options.image_type_guid)},
               {"worker", utf8(options.worker)}, {"worker_args", utf8(options.worker_args)}};
    if (const int code = begin(options, "layerprobe.materialize.start", session, extra); code != 0) return code;

    Json out{{"kind", "layerprobe.materialize.summary"}, {"schema_version", 1}, {"run_id", utf8(session.run_id)},
             {"outcome", "incomplete"}};
    if (!options.confirmed) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "missing --confirm-create-layer"}});
        out["outcome"] = "refused_not_confirmed";
        return session.finish(out, 5);
    }
    if (!session.module) {
        out["outcome"] = "library_not_loaded";
        out["load_error"] = session.load_error;
        return session.finish(out, 3);
    }

    // Same reason as in `create`: a missing file and a wrongly encoded one both come back as 0x8007000D.
    if (GetFileAttributesW(metadata.c_str()) == INVALID_FILE_ATTRIBUTES) {
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "refuse"},
                                   {"reason", "metadata file not found"}, {"path", utf8(metadata)}});
        out["outcome"] = "metadata_missing";
        return session.finish(out, 2);
    }

    unsigned missing = 0;
    auto create_layer = reinterpret_cast<PfnCreateLayer>(resolve(session, L"CmsServicingCreateLayer", "servicing", nullptr, &missing));
    auto get_id = reinterpret_cast<PfnGetLayerId>(resolve(session, L"CmsServicingGetLayerId", "servicing", nullptr, &missing));
    auto get_path = reinterpret_cast<PfnGetLayerPath>(resolve(session, L"CmsServicingGetLayerPath", "servicing", nullptr, &missing));
    auto setup_view = reinterpret_cast<PfnSetupViewOfLayer>(resolve(session, L"CmsServicingSetupViewOfLayer", "servicing", nullptr, &missing));
    auto open_txn = reinterpret_cast<PfnOpenTransaction>(resolve(session, L"CmsServicingOpenTransaction", "servicing", nullptr, &missing));
    auto activate_txn = reinterpret_cast<PfnTransaction>(resolve(session, L"CmsServicingActivateTransaction", "servicing", nullptr, &missing));
    auto commit_txn = reinterpret_cast<PfnTransaction>(resolve(session, L"CmsServicingCommitTransaction", "servicing", nullptr, &missing));
    auto close_txn = reinterpret_cast<PfnCloseTransaction>(resolve(session, L"CmsServicingCloseTransaction", "servicing", nullptr, &missing));
    auto persist = reinterpret_cast<PfnPersistLayer>(resolve(session, L"CmsServicingPersistLayer", "servicing", nullptr, &missing));
    auto adjust = reinterpret_cast<PfnAdjustLayer>(
        resolve(session, L"CmsServicingAdjustLayer", "servicing", nullptr, options.adjustments.empty() ? nullptr : &missing));
    auto close_layer = reinterpret_cast<PfnCloseLayer>(resolve(session, L"CmsServicingCloseLayer", "servicing", nullptr, &missing));
    if (missing != 0) {
        out["outcome"] = "some_missing";
        out["missing"] = missing;
        return session.finish(out, 4);
    }

    // Each call is written before and after, so an abort names the step that did not return.
    auto call = [&](const char* op, Json detail, auto&& action) {
        detail["seq"] = ++session.seq;
        detail["at"] = timestamp();
        detail["op"] = op;
        detail["phase"] = "before";
        const unsigned seq = session.seq;
        session.records.write(detail);
        const HRESULT hr = action();
        session.records.write(Json{{"seq", seq}, {"at", timestamp()}, {"op", op}, {"phase", "after"},
                                   {"hr", hr_text(hr)}, {"succeeded", SUCCEEDED(hr)}});
        return hr;
    };

    const CmsLayerProperties props{metadata.c_str(), nullptr};  // extended_props MUST be null (29683 unique ptr)
    void* layer = nullptr;
    const HRESULT created = call("create_layer", Json{{"client_id", options.client_id}},
                                 [&] { return create_layer(options.client_id, &props, &layer); });
    out["create_hr"] = hr_text(created);
    if (FAILED(created) || !layer) {
        out["outcome"] = "create_failed";
        return session.finish(out, 6);
    }
    GUID id{};
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "read_handle_fields"},
                               {"phase", "before"}});
    get_id(&id, layer);
    const wchar_t* path = get_path(layer);
    const std::wstring layer_path = path ? path : L"";
    session.records.write(Json{{"seq", session.seq}, {"at", timestamp()}, {"op", "read_handle_fields"},
                               {"phase", "after"}});
    out["layer_id"] = guid_text(id);
    out["layer_path"] = utf8(layer_path);
    session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "layer_identity"},
                               {"layer_id", out["layer_id"]}, {"layer_path", out["layer_path"]}});

    // The nucleus comes before the layer view: that is the order the servicing orchestrator uses, and
    // the view step prunes everything under the layer's WinSxS except Manifests.
    if (options.nucleus) {
        Json detail{{"turbostack", utf8(options.turbostack)}, {"host_root", utf8(options.host_root)},
                    {"container_root", utf8(layer_path)}};
        // turbostack lives in the servicing stack folder and loads wcp.dll from beside itself, so the
        // library must be loaded by full path with the altered search path.
        const std::wstring turbostack = options.turbostack.empty() ? std::wstring()
                                                                  : absolute_path(options.turbostack);
        detail["turbostack_resolved"] = utf8(turbostack);
        const HMODULE stack = turbostack.empty()
                                  ? nullptr
                                  : LoadLibraryExW(turbostack.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const DWORD stack_error = stack ? ERROR_SUCCESS : GetLastError();
        detail["loaded"] = stack != nullptr;
        if (!stack) detail["load_error"] = stack_error;
        auto init = stack ? reinterpret_cast<PfnInitContainerBaseImage>(
                                GetProcAddress(stack, "InitializeContainerBaseImage"))
                          : nullptr;
        detail["resolved"] = init != nullptr;
        const unsigned seq = ++session.seq;
        detail["seq"] = seq;
        detail["at"] = timestamp();
        detail["op"] = "initialize_container_base_image";
        detail["phase"] = "before";
        detail["image_type"] = guid_text(options.image_type_guid);
        detail["image_type_requested"] = utf8(options.image_type);
        session.records.write(detail);
        if (init) {
            // Zero is any GUID other than the one that selects the no-offline-store path, and is what
            // this tool has always sent. parse() already converted --image-type, so there is one source.
            const GUID image_type = options.image_type_guid;
            const size_t cut = turbostack.find_last_of(L"\\/");
            const std::wstring stack_dir = cut == std::wstring::npos ? std::wstring() : turbostack.substr(0, cut + 1);
            const HRESULT hr = init(&image_type, options.host_root.c_str(), layer_path.c_str(),
                                    stack_dir.empty() ? nullptr : stack_dir.c_str(), L"layerprobe-nucleus");
            session.records.write(Json{{"seq", seq}, {"at", timestamp()}, {"op", "initialize_container_base_image"},
                                       {"phase", "after"}, {"hr", hr_text(hr)}, {"succeeded", SUCCEEDED(hr)},
                                       {"stack_dir", utf8(stack_dir)}, {"image_type", guid_text(image_type)}});
            out["nucleus_hr"] = hr_text(hr);
            out["nucleus_image_type"] = guid_text(image_type);
            // The zero GUID is both the default and a value the caller may have typed; keep the text.
            out["nucleus_image_type_requested"] = utf8(options.image_type);
        } else {
            out["nucleus_hr"] = "not_called";
        }
        if (stack) FreeLibrary(stack);
    }

    void* view = nullptr;
    if (options.setup_view) {
        out["setup_view_hr"] = hr_text(call("setup_view_of_layer", Json{{"second_argument", "&out slot"}},
                                            [&] { return setup_view(layer, &view); }));
        out["view_handle"] = describe_view_handle(view);
        session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()}, {"op", "view_handle"},
                                   {"detail", out["view_handle"]}});
    }

    // Deliberately before persist: every observation so far says a layer that has not been persisted is
    // not in the servicing store yet, so this is the check of that, not a step we expect to succeed.
    // Everything after it (activate/commit/close) therefore does not run until that changes.
    void* txn = nullptr;
    out["transaction_order"] = "before persist (expected to fail until the layer is persisted)";
    out["open_transaction_hr"] = hr_text(call("open_transaction", Json{{"layer_id", out["layer_id"]}},
                                              [&] { return open_txn(&id, options.client_id, &txn); }));
    if (txn) {
        out["activate_transaction_hr"] = hr_text(call("activate_transaction", Json::object(),
                                                      [&] { return activate_txn(txn); }));
    }

    if (!options.worker.empty()) {
        // The layer path is only known now, so the caller writes %LAYER% where it needs to go.
        std::wstring worker_args = options.worker_args;
        for (size_t at = worker_args.find(L"%LAYER%"); at != std::wstring::npos;
             at = worker_args.find(L"%LAYER%", at + layer_path.size())) {
            worker_args.replace(at, 7, layer_path);
        }
        const unsigned seq = ++session.seq;
        session.records.write(Json{{"seq", seq}, {"at", timestamp()}, {"op", "worker"}, {"phase", "before"},
                                   {"program", utf8(options.worker)}, {"arguments", utf8(worker_args)}});
        Json result;
        if (options.worker_launch_api) {
            // container.dll's own launcher, with the layer's container object as the first argument.
            result = Json{{"program", utf8(options.worker)}, {"arguments", utf8(worker_args)},
                          {"method", "WcLaunchApplicationContainer"}};
            const HMODULE container = LoadLibraryExW(L"container.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            result["container_dll_loaded"] = container != nullptr;
            auto launch = container ? reinterpret_cast<PfnLaunchAppContainer>(
                                          GetProcAddress(container, "WcLaunchApplicationContainer"))
                                    : nullptr;
            result["resolved"] = launch != nullptr;
            if (!view) {
                // Without a container to launch into there is nothing to learn, and passing NULL to an
                // undocumented function that already took the process down once is not a test.
                result["refused"] = "no container object (use --setup-view)";
            } else if (launch) {
                std::wstring line = L"\"" + options.worker + L"\" " + worker_args;
                const ULONGLONG started = GetTickCount64();
                HANDLE handle = nullptr;
                const HRESULT hr = launch(view, line.c_str(), 0, &handle);
                const DWORD last_error = GetLastError();
                result["hr"] = hr_text(hr);
                result["succeeded"] = SUCCEEDED(hr);
                result["returned"] = hex64(reinterpret_cast<uintptr_t>(handle));
                result["last_error"] = last_error;
                result["elapsed_ms"] = GetTickCount64() - started;
                // Treat the handle as a process handle only once this process agrees that it is one:
                // closing a value that happens to collide with one of our own handles would quietly
                // break the record we are writing.
                if (handle) {
                    result["returned_handle"] = describe_view_handle(handle);
                    const DWORD pid = GetProcessId(handle);
                    result["returned_pid"] = pid;
                    if (pid != 0) {
                        const DWORD waited = WaitForSingleObject(handle, 25 * 60 * 1000);
                        result["wait_result"] = waited;
                        if (waited == WAIT_TIMEOUT) {
                            result["terminated"] = TerminateProcess(handle, ERROR_TIMEOUT) != 0;
                            WaitForSingleObject(handle, 10000);
                        }
                        DWORD code = 0;
                        if (waited == WAIT_OBJECT_0 && GetExitCodeProcess(handle, &code)) {
                            result["exit_code"] = static_cast<uint32_t>(code);
                            result["exit_code_hex"] = hr_text(static_cast<HRESULT>(code));
                        }
                        CloseHandle(handle);
                    } else {
                        result["note"] = "the returned value is not a process handle here; it was not closed";
                    }
                }
            }
            if (container) FreeLibrary(container);
        } else {
            // Only hand the job over if it really is one in this process; otherwise run plainly and say so.
            void* silo = (options.worker_in_silo && out.contains("view_handle") &&
                          out["view_handle"].value("kind", std::string()) == "job")
                             ? view
                             : nullptr;
            // Borrowing TrustedInstaller's token is the one identity we have never managed to run as.
            // If it cannot be borrowed, say so and do not quietly run as ourselves.
            HANDLE as_token = nullptr;
            Json identity;
            if (options.worker_as_trustedinstaller) {
                identity = open_trustedinstaller_token(&as_token);
                session.records.write(Json{{"seq", ++session.seq}, {"at", timestamp()},
                                           {"op", "borrow_trustedinstaller_token"}, {"detail", identity}});
            }
            if (options.worker_as_trustedinstaller && !as_token) {
                result = Json{{"started", false}, {"error", "could not borrow the TrustedInstaller token"}};
            } else {
                result = run_worker(options.worker, worker_args, 25 * 60 * 1000, silo, as_token);
            }
            if (as_token) CloseHandle(as_token);
            if (!identity.is_null()) result["trustedinstaller"] = identity;
            result["silo_requested"] = options.worker_in_silo;
        }
        // Did the worker actually end up inside the silo? The job's own accounting is the only answer
        // that does not depend on what the process saw.
        if (view) {
            result["silo_after_worker"] = describe_view_handle(view);
        }
        result["seq"] = seq;
        result["at"] = timestamp();
        result["op"] = "worker";
        result["phase"] = "after";
        session.records.write(result);
        out["worker"] = result;
    }

    if (txn) {
        out["commit_transaction_hr"] = hr_text(call("commit_transaction", Json::object(),
                                                    [&] { return commit_txn(txn); }));
        out["close_transaction_hr"] = hr_text(call("close_transaction", Json::object(),
                                                   [&] { return close_txn(&txn); }));
    }
    // updateagent applies the recipe's adjustments between the worker and PersistLayer.
    if (!options.adjustments.empty() && adjust) {
        out["adjust_hr"] = hr_text(call("adjust_layer", Json{{"adjustments", utf8(options.adjustments)}},
                                        [&] { return adjust(layer, options.adjustments.c_str()); }));
    }
    out["persist_hr"] = hr_text(call("persist_layer", Json::object(), [&] { return persist(layer); }));
    out["close_layer_hr"] = hr_text(call("close_layer", Json::object(), [&] { return close_layer(&layer); }));

    // Every step the caller asked for has to have worked. Judging only on the persist result would
    // report a run whose nucleus was skipped, whose view failed or whose worker died as a success.
    const auto step_ok = [&](const char* key) { return out.value(key, std::string()) == "0x00000000"; };
    const bool persisted = step_ok("persist_hr");
    const bool nucleus_ok = !options.nucleus || step_ok("nucleus_hr");
    const bool view_ok = !options.setup_view || step_ok("setup_view_hr");
    const bool adjust_ok = options.adjustments.empty() || step_ok("adjust_hr");
    const bool worker_ok =
        options.worker.empty() || (out.contains("worker") && out["worker"].value("started", false) &&
                                   !out["worker"].value("timed_out", true) &&
                                   out["worker"].value("exit_code", 1u) == 0u);
    out["steps"] = Json{{"adjust", options.adjustments.empty() ? "not requested" : (adjust_ok ? "ok" : "failed")},
                        {"nucleus", options.nucleus ? (nucleus_ok ? "ok" : "failed") : "not requested"},
                        {"setup_view", options.setup_view ? (view_ok ? "ok" : "failed") : "not requested"},
                        {"worker", options.worker.empty() ? "not requested" : (worker_ok ? "ok" : "failed")},
                        {"persist", persisted ? "ok" : "failed"}};
    const bool complete = persisted && nucleus_ok && view_ok && worker_ok && adjust_ok;
    out["outcome"] = complete      ? "persisted"
                     : persisted   ? "persisted_with_failed_steps"
                                   : "created_not_persisted";
    const int exit_code = complete ? 0 : 6;
    const int code = session.finish(out, exit_code);
    if (code == exit_code) {
        wprintf(L"layer %hs persist=%hs\n", out["layer_id"].get<std::string>().c_str(),
                out["persist_hr"].get<std::string>().c_str());
    }
    return code;
}

}  // namespace

int wmain() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return report(L"CoInitializeEx failed", 1);
    Options options;
    std::wstring error;
    if (!parse(options, error)) {
        CoUninitialize();
        return report(error +
                          L"\nLayerProbe.exe info   --out DIR [--library NAME] [--label TEXT]"
                          L"\nLayerProbe.exe create --out DIR --metadata FILE --confirm-create-layer"
                          L"\n                      [--client-id N] [--wait-ready] [--persist] [--delete-after]"
                          L"\nLayerProbe.exe delete --out DIR --layer-id GUID --confirm-delete-layer [--client-id N]"
                          L"\n                      [--force-delete-persisted]"
                          L"\nLayerProbe.exe materialize --out DIR --metadata FILE --confirm-create-layer"
                          L"\n                      [--nucleus --turbostack PATH [--host-root C:\\] [--image-type GUID]] [--setup-view]"
                          L"\n                      [--worker PATH --worker-args TEXT [--worker-in-silo | --worker-launch-api]]"
                          L"\n                      [--worker-as-trustedinstaller] [--client-id N]"
                          L"\n  --worker-args may contain %LAYER%, which becomes the new layer's Files path."
                          L"\n  --image-type selects the nucleus image type; without it the zero GUID is sent."
                          L"\n  --delete-after and --force-delete-persisted also need --confirm-delete-layer;"
                          L"\n  --worker-launch-api needs --setup-view.",
                      2);
    }
    int code = 1;
    try {
        if (options.command == L"create") code = run_create(options);
        else if (options.command == L"materialize") code = run_materialize(options);
        else if (options.command == L"delete") code = run_delete(options);
        else if (options.command == L"ready") code = run_ready(options);
        else code = run_info(options);
    } catch (const std::exception& failure) {
        code = report(L"Fatal: " + widen(failure.what()), 1);
    } catch (...) {
        code = report(L"Fatal: unknown exception", 1);
    }
    CoUninitialize();
    return code;
}
