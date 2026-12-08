#include "runtime/cms_storage.hpp"

#include <objbase.h>

#include <cstddef>

namespace dbi::runtime {
namespace {

// Signatures recovered from cmclient.dll with IDA (idasql), H-118:
//
//   HRESULT CmsCreateStorage(int client_id, _CMS_STORAGE_PROPERTIES* props, void** out_storage)
//   HRESULT CmsGetStorageId(void* storage, GUID* out)
//   HRESULT CmsDeleteStorage(void* storage)          // deletes the service storage; does NOT free the
//                                                    // client object (still CmsCloseStorage after)
//   HRESULT CmsCloseStorage(void** storage)          // double pointer; frees the object, nulls the handle
//
// client_id is validated 1..32 (else 0x80070057), the same gate as CmsOpenLayer. On x64 there is one
// calling convention, so WINAPI here is the __fastcall the decompilation shows.
//
// Note the whole "PersistedStorage" export family (CmsDeletePersistedStorage, CmsOpenPersistedStorage,
// CmsServicingEnumeratePersistedStorages, ...) is an unimplemented stub that returns 0x80070032
// (ERROR_NOT_SUPPORTED) in this build, so cleanup goes through CmsDeleteStorage on the live handle, not
// through a persisted-storage delete.
using PfnCreateStorage = HRESULT(WINAPI*)(int client_id, void* props, void** out_storage);
using PfnGetStorageId = HRESULT(WINAPI*)(void* storage, GUID* out);
using PfnDeleteStorage = HRESULT(WINAPI*)(void* storage);
using PfnCloseStorage = HRESULT(WINAPI*)(void** storage);

// _CMS_STORAGE_PROPERTIES, inferred (not from a symbol) from how cmdiag's ProcessCreateStorageCommand
// fills a 32-byte block before CmsCreateStorage(2, &block, ...), H-118:
//   +0  int       encrypt         (from -encrypt)
//   +4  GUID      layer_id        (from -layerid; required)
//   +24 wchar_t*  parent_folder   (from -parentFolder; optional, null when absent)
// The 4 bytes at +20 are padding the compiler inserts to 8-align the pointer, and cmdiag zeroes them.
// cmdiag's -StorageMaxSizeMb is not written into this block, so there is no size field here; the
// service picks the size.
struct CmsStorageProperties {
    int encrypt;
    GUID layer_id;
    const wchar_t* parent_folder;
};
static_assert(sizeof(CmsStorageProperties) == 32, "must match cmdiag's 32-byte block");
static_assert(offsetof(CmsStorageProperties, encrypt) == 0, "encrypt at +0");
static_assert(offsetof(CmsStorageProperties, layer_id) == 4, "layer_id at +4");
static_assert(offsetof(CmsStorageProperties, parent_folder) == 24, "parent_folder at +24");

// The create is an undocumented RPC entry with a struct we reconstructed; a wrong field could fault
// rather than fail. A structured handler turns that into a number, and it lives in its own frame
// because a __try frame cannot also unwind C++ objects.
HRESULT call_create_storage(PfnCreateStorage create, int client_id, void* props, void** out,
                            unsigned long* fault) {
    *fault = 0;
    __try {
        return create(client_id, props, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return E_FAIL;
    }
}

HRESULT call_get_storage_id(PfnGetStorageId get, void* storage, GUID* out) {
    __try {
        return get(storage, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT call_delete_storage(PfnDeleteStorage del, void* storage) {
    __try {
        return del(storage);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT call_close_storage(PfnCloseStorage close, void** storage) {
    __try {
        return close(storage);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

std::string guid_to_utf8(const GUID& g) {
    wchar_t buffer[64] = {};
    if (StringFromGUID2(g, buffer, 64) == 0) return {};
    return utf8(buffer);
}
}

Json probe_cms_create_storage(const std::string& layer_id, int client_id,
                              const std::wstring& parent_folder, bool encrypt, bool keep) {
    Json detail{{"kind", "dbi.cms-storage-probe"},
                {"client_id", client_id},
                {"layer_id", layer_id},
                {"encrypt", encrypt},
                {"parent_folder", parent_folder.empty() ? Json(nullptr) : Json(path_utf8(parent_folder))},
                {"created", false}};

    if (client_id < 1 || client_id > 32) {
        throw Error("invalid_arguments", "a CmService client id is 1..32");
    }
    GUID guid{};
    const std::wstring braced = L"{" + wide(layer_id) + L"}";
    if (FAILED(CLSIDFromString(braced.c_str(), &guid))) {
        throw Error("invalid_arguments", "--layer-id is not a GUID: " + layer_id);
    }

    const HMODULE cmclient = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!cmclient) {
        detail["cmclient_loaded"] = false;
        detail["load_error"] = hex_code(GetLastError());
        return detail;
    }
    detail["cmclient_loaded"] = true;
    const auto create = reinterpret_cast<PfnCreateStorage>(GetProcAddress(cmclient, "CmsCreateStorage"));
    const auto get_id = reinterpret_cast<PfnGetStorageId>(GetProcAddress(cmclient, "CmsGetStorageId"));
    const auto del = reinterpret_cast<PfnDeleteStorage>(GetProcAddress(cmclient, "CmsDeleteStorage"));
    const auto close = reinterpret_cast<PfnCloseStorage>(GetProcAddress(cmclient, "CmsCloseStorage"));
    detail["exports"] = Json{{"CmsCreateStorage", create != nullptr},
                             {"CmsGetStorageId", get_id != nullptr},
                             {"CmsDeleteStorage", del != nullptr},
                             {"CmsCloseStorage", close != nullptr}};
    if (!create) {
        FreeLibrary(cmclient);
        return detail;
    }

    CmsStorageProperties props{};
    props.encrypt = encrypt ? 1 : 0;
    props.layer_id = guid;
    props.parent_folder = parent_folder.empty() ? nullptr : parent_folder.c_str();

    void* storage = nullptr;
    unsigned long fault = 0;
    const HRESULT hr = call_create_storage(create, client_id, &props, &storage, &fault);
    detail["create_hresult"] = hex_code(static_cast<unsigned long>(hr));
    if (fault) detail["create_fault"] = hex_code(fault);

    if (SUCCEEDED(hr) && storage) {
        detail["created"] = true;
        if (get_id) {
            GUID out{};
            const HRESULT gh = call_get_storage_id(get_id, storage, &out);
            detail["getid_hresult"] = hex_code(static_cast<unsigned long>(gh));
            if (SUCCEEDED(gh)) detail["storage_id"] = guid_to_utf8(out);
        }
        if (keep) {
            // The one path that deliberately leaves state behind: handle open, storage persisted.
            detail["kept"] = true;
            detail["persisted_storage_remains"] = true;
            detail["note"] = "handle left open and the storage persisted; delete it with CmsDeleteStorage "
                             "on the handle, then CmsCloseStorage, before reusing the layer id";
        } else {
            // Default is self-cleaning: delete the service storage, then free the handle. Close alone is
            // not a delete (CmsCloseStorage, like CmsCloseLayer, only frees the handle's MIDL block, H-110),
            // so without the delete the service-registered storage would outlive the probe.
            bool deleted = false;
            if (del) {
                const HRESULT dh = call_delete_storage(del, storage);
                detail["delete_hresult"] = hex_code(static_cast<unsigned long>(dh));
                deleted = SUCCEEDED(dh);
            } else {
                detail["delete_hresult"] = nullptr;  // export missing; cannot self-clean
            }
            detail["deleted"] = deleted;
            detail["persisted_storage_remains"] = !deleted;
            if (close) {
                const HRESULT ch = call_close_storage(close, &storage);
                detail["close_hresult"] = hex_code(static_cast<unsigned long>(ch));
                detail["closed"] = SUCCEEDED(ch);
            }
            if (!deleted) {
                detail["note"] = "could not delete the service storage; it persists - delete it before "
                                 "reusing the layer id";
            }
        }
    }

    // Keep cmclient.dll loaded while a kept, open storage handle may still reference its stubs - the
    // same reason layer_handle keeps the module for an open layer. Otherwise free our own reference.
    if (!(keep && SUCCEEDED(hr) && storage)) FreeLibrary(cmclient);
    return detail;
}
}
