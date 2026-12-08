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
