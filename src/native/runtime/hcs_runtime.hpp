#pragma once
#include "common/platform.hpp"

// The platform calls that create, start, query and stop one compute system.
//
// Everything here is the public HCS API (computecore.dll), resolved by name at run time the same way
// `dbictl inspect` already resolves the query exports: the product does not link against a DLL whose
// presence depends on an optional Windows feature.
//
// What this layer is for, beyond wrapping: HCS is asynchronous - every call takes an operation handle
// and the result arrives later - and a dropped operation handle is a leak that outlives the process
// that made it. Keeping the pattern in one place means a caller writes `start(system)` and cannot get
// that wrong.
namespace dbi::runtime {
// HCS_E_SYSTEM_NOT_FOUND: the platform does not know a compute system with that id.
inline constexpr long kHcsSystemNotFound = static_cast<long>(0x8037010Eu);

// Malformed/missing enumeration is unknown, never an empty successful list.
long parse_compute_system_list(std::wstring_view text, Json& out);

// Turns on every privilege our token holds.
//
// A token carries privileges disabled by default, and a privilege that is present but not enabled is
// not a privilege the kernel will honour. The platform creates its compute systems from a service
// whose thread has already enabled what it needs (SeBackup, SeRestore, SeTcb and others were observed
// being acquired around layer work, H-27); a process that asks for the same thing without them gets a
// different answer. Reports what it turned on, so the record says which ones were actually available.
Json enable_all_privileges();

// Impersonates a running service's token on this thread.
//
// The platform creates its compute systems from CmService, whose token carries NT SERVICE\CmService.
// Everything else about our call has been matched to the platform's - the document value for value,
// the call sequence, an open layer handle, every privilege the token holds - and the caller is what is
// left. If the share's placeholder resolution is granted by identity, this is where it shows.
//
// Reverts on destruction. Reports what it did, including when the service is not running.
class ServiceIdentity {
public:
    explicit ServiceIdentity(std::string_view service_name);
    ~ServiceIdentity();
    ServiceIdentity(const ServiceIdentity&) = delete;
    ServiceIdentity& operator=(const ServiceIdentity&) = delete;
    bool impersonating() const { return impersonating_; }
    const Json& detail() const { return detail_; }

private:
    bool impersonating_ = false;
    Json detail_ = Json::object();
};

// A compute system handle. Closing it does NOT stop the system when the document says
// ShouldTerminateOnLastHandleClosed is false, which is what a windowless instance wants.
class ComputeSystem {
public:
    ComputeSystem() = default;
    ~ComputeSystem();
    ComputeSystem(const ComputeSystem&) = delete;
    ComputeSystem& operator=(const ComputeSystem&) = delete;
    ComputeSystem(ComputeSystem&& other) noexcept;
    ComputeSystem& operator=(ComputeSystem&& other) noexcept;

    const std::string& id() const { return id_; }
    bool open() const { return handle_ != nullptr; }
    void* handle() const { return handle_; }

    friend class Hcs;

private:
    void* handle_ = nullptr;
    std::string id_;
};

// The resolved entry points. Constructing it loads computecore.dll (falling back to vmcompute.dll,
// as the inspector does) and fails if the platform does not offer the lifecycle exports - which is
// the honest answer on a machine where containers are turned off.
class Hcs {
public:
    Hcs();
    ~Hcs();
    Hcs(const Hcs&) = delete;
    Hcs& operator=(const Hcs&) = delete;

    const std::string& module_name() const { return module_name_; }

    // Each of these returns the HRESULT rather than throwing: the caller writes it into the record
    // next to the step name, and a failure is a result to report, not an exception to unwind.
    long create(std::string_view id, const Json& document, ComputeSystem& out, Json& detail);
    long start(ComputeSystem& system, Json& detail);
    long properties(ComputeSystem& system, Json& out, Json& detail);
    long terminate(ComputeSystem& system, Json& detail);
    long shutdown(ComputeSystem& system, Json& detail);
    long open_existing(std::string_view id, ComputeSystem& out, Json& detail);

    // Change a running compute system - the platform's own path for adding a device after start (H-16:
    // network, extra VSMB shares and GPU are all attached this way, never at create). `modification` is
    // the HCS modify document ({ResourcePath, RequestType, Settings, ...}); we pass it value for value.
    // This is how a windowless instance grows an enhanced-mode video pipe on demand without re-creating.
    long modify(ComputeSystem& system, const Json& modification, Json& detail);

    // Save a running compute system to a template (HcsSaveComputeSystem). `options` is the save document
    // (e.g. {"SaveType":"AsTemplate"}). This is the HCS-level primitive the platform's image pipeline uses to
    // produce the SavedAsTemplate snapshots that Sandbox restores via RestoreState - cmclient exposes no
    // client wrapper for it, so we call computecore directly.
    long save(ComputeSystem& system, const Json& options, Json& detail);

    // Pause (suspend) a running compute system (HcsPauseComputeSystem). Save-as-template requires a paused
    // system (a running one returns HCS_E_INVALID_STATE), so this runs first.
    long pause(ComputeSystem& system, const Json& options, Json& detail);

    // Every compute system the platform knows about, as `dbictl inspect` reports them. Used to tell
    // whether an instance we recorded is still backed by anything.
    // timeout_ms 0 = the lifecycle operation wait; a read-only query passes a shorter one.
    long enumerate(Json& out, unsigned long timeout_ms = 0);

private:
    void* module_ = nullptr;
    std::string module_name_;
    void* create_operation_ = nullptr;
    void* close_operation_ = nullptr;
    void* wait_result_ = nullptr;
    void* create_system_ = nullptr;
    void* start_system_ = nullptr;
    void* terminate_system_ = nullptr;
    void* shutdown_system_ = nullptr;
    void* open_system_ = nullptr;
    void* close_system_ = nullptr;
    void* modify_system_ = nullptr;
    void* save_system_ = nullptr;
    void* pause_system_ = nullptr;
    void* get_properties_ = nullptr;
    void* enumerate_systems_ = nullptr;
};
}
