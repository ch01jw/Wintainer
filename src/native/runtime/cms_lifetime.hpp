#pragma once
#include "runtime/cms_container.hpp"

namespace dbi::runtime {
// The resource/lifetime contract is testable without loading cmclient or a VM.
// Adapters assign output handles directly into the RAII owner's slots.
struct CmsCalls {
    std::function<long(void**)> create_storage;
    std::function<std::string(void*)> storage_id;
    std::function<long(void*, void**)> create_container;
    std::function<long(void*)> register_notifications;
    std::function<long(void*, void**)> create_activity;
    std::function<long(void*)> start_activity;
    std::function<long(void*, int*)> has_started;
    std::function<long(void*)> terminate;
    std::function<long(void**)> close_activity;
    std::function<long(void**)> close_container;
    std::function<long(void*)> delete_storage;
    std::function<long(void**)> close_storage;
    // Optional per-VM kernel debugging (D-20261104-05). enable_debug runs on the new storage before the
    // container exists. disable_debug runs after the container is closed and before the storage is
    // deleted: CmService sets two host-wide timeout overrides when it creates a debug VM, and only its
    // disable path removes them (code, CmService DebugConfigurationState::EnableOrDisableTimeoutSettings).
    // Both empty = off, which is every workspace without --kernel-debug.
    std::function<long(void*)> enable_debug;
    std::function<long(void*)> disable_debug;
    // A kept VM (D-20261209-03): its storage is not deleted when the VM ends, and a later start opens it again
    // by id (create_storage then opens instead of creating). Observed in the lab on 26300.9974 (I-236, I-238):
    // the next VM on that storage has what the earlier one wrote, also after the VM was ended without a guest
    // shutdown and after a restart of the PC.
    //   keep_storage: a storage this run created is kept once its VM has run; one whose VM never ran holds
    //                 nothing and is deleted as before.
    //   reopened_storage: the storage existed before this run. It is never deleted here, whatever happens.
    bool keep_storage = false;
    bool reopened_storage = false;
    // Optional: whether the platform still lists this VM - 1 listed, 0 not listed, anything else unknown.
    // CmsHasContainerStarted keeps answering "started" after a shutdown from inside the guest, while the compute
    // system is gone within seconds (I-235, I-239). Asked about every 3 s once the VM runs; once it has answered
    // 1, an unbroken run of answers 0 that is kGoneAnswers long and spans kGoneMs ends the lifetime like a stop,
    // with guest_ended in the result. An ordinary VM's storage is deleted then, so a VM that is only missing for
    // a moment must not be taken for ended. A restart from inside the guest is not such a moment: in the lab the
    // VM stayed off the list for more than kGoneMs and was taken for ended (I-245). A VM that was never listed is
    // never taken for ended. Empty = never asked. In the result, once asked: vm_listed_once (whether any answer
    // was 1: false means a guest shutdown would not be seen) and vm_listing_unknown (how many answers were
    // neither 0 nor 1, a query that threw included).
    std::function<int()> vm_listed;
    static constexpr unsigned kListedEvery = 30;  // x pause (100 ms in the product)
    static constexpr unsigned kGoneAnswers = 3;
    static constexpr ULONGLONG kGoneMs = 20000;
    std::function<ULONGLONG()> now = [] { return GetTickCount64(); };
    std::function<void()> pause = [] { Sleep(100); };
};
Json run_cms_lifetime(CmsCalls& api, const CmsLifetime& lifetime,
                     const std::string& container_id, const std::string& layer_id,
                     const std::function<void(const Json&)>& events);
// Also checks a failed create that returned a partial container handle.
void confirm_cms_cleanup(Json& result, const std::function<long(Json&)>& enumerate,
                         unsigned attempts = 20, const std::function<void()>& pause = [] { Sleep(250); });
}
