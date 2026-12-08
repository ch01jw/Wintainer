#include "runtime/layer_handle.hpp"

#include <cstdio>

#include <objbase.h>

namespace dbi::runtime {
namespace {

using PfnOpenLayer = HRESULT(WINAPI*)(const GUID* layer_id, int client_id, void** out_handle);
using PfnCloseLayer = HRESULT(WINAPI*)(void** layer);
using PfnDeleteLayer = HRESULT(WINAPI*)(void* layer);
using PfnGetLayerId = GUID*(WINAPI*)(GUID* out, void* layer);

// The client id the servicing stack uses for container base images; the same one the build passes to
// CmsServicingCreateLayer (H-29).
constexpr int kDefaultClientId = 31;

// CmsOpenLayer's shape is recovered, not published, and a wrong guess faults rather than failing: the
// first attempt took the process down with no output at all (exit 3). A structured handler turns that
// into a number we can write down. It lives in its own function because a frame using __try cannot
// also unwind C++ objects.
//
// Recovered from cmclient.dll 10.0.26100.9444 with IDA (H-110):
//
//   __int64 __fastcall CmsOpenLayer(_OWORD *guid, int client_id, _QWORD *out)
//   __int64 __fastcall CmsCloseLayer(__int64 **handle)
//
// Two things the decompilation settled that guessing had not. First, the open validates
// `if (!client_id || client_id >= 33)` and returns 0x80070057 - the id must be 1..32. Second,
// CmsCloseLayer and CmsServicingCloseLayer are DIFFERENT exported functions (ordinals 4 and 77), and
// the open's handle is a heap block whose fourth QWORD is a MIDL allocation that only CmsCloseLayer
// frees. Closing an open-layer handle with the servicing close was a type-confused free, which is
// what corrupted the heap. (I-89, 2026-10-28: in the same 26100.9444 copy the two close bodies now
// decompile identically - same RPC, same +24 free. The open handle still closes with CmsCloseLayer.)
HRESULT call_open_layer(PfnOpenLayer open, const GUID* id, int client_id, void** handle,
                        unsigned long* fault) {
    *fault = 0;
    __try {
        return open(id, client_id, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return E_FAIL;
    }
}

HRESULT call_close_layer(PfnCloseLayer close, void** handle) {
    __try {
        return close(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT call_delete_layer(PfnDeleteLayer remove, void* handle, unsigned long* fault) {
    *fault = 0;
    __try {
        return remove(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = GetExceptionCode();
        return E_FAIL;
    }
}

bool call_get_layer_id(PfnGetLayerId get, void* handle, GUID* out) {
    __try {
        get(out, handle);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

std::string OpenLayer::handle_layer_id() const {
    if (!handle_ || !module_) return {};
    const auto get = reinterpret_cast<PfnGetLayerId>(
        GetProcAddress(static_cast<HMODULE>(module_), "CmsServicingGetLayerId"));
    GUID id{};
    if (!get || !call_get_layer_id(get, handle_, &id)) return {};
    wchar_t text[40]{};
    if (!StringFromGUID2(id, text, 40)) return {};
    std::string value = utf8(std::wstring(text + 1, 36));
    for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

HRESULT OpenLayer::close(Json& detail) {
    if (!handle_ || !module_) {
        detail = Json{{"closed", false}, {"why", "layer is not open"}};
        return S_FALSE;
    }
    const auto close = reinterpret_cast<PfnCloseLayer>(GetProcAddress(static_cast<HMODULE>(module_), "CmsCloseLayer"));
    if (!close) {
        detail = Json{{"closed", false}, {"why", "cmclient.dll does not export CmsCloseLayer"}};
        return E_NOTIMPL;
    }
    const HRESULT hr = call_close_layer(close, &handle_);
    detail = Json{{"closed", SUCCEEDED(hr)}, {"hresult", hex_code(static_cast<unsigned long>(hr))}};
    if (SUCCEEDED(hr)) handle_ = nullptr;  // CmsCloseLayer freed the block and cleared the pointer
    return hr;
}

HRESULT OpenLayer::request_delete(Json& detail) {
    if (!handle_ || !module_) {
        detail = Json{{"requested", false}, {"why", "layer is not open"}};
        return E_HANDLE;
    }
    const auto remove = reinterpret_cast<PfnDeleteLayer>(
        GetProcAddress(static_cast<HMODULE>(module_), "CmsServicingDeleteLayer"));
    if (!remove) {
        detail = Json{{"requested", false}, {"why", "cmclient.dll does not export CmsServicingDeleteLayer"}};
        return E_NOTIMPL;
    }
    unsigned long fault = 0;
    const HRESULT hr = call_delete_layer(remove, handle_, &fault);
    detail = Json{{"requested", true}, {"hresult", hex_code(static_cast<unsigned long>(hr))}};
    if (fault != 0) detail["fault"] = hex_code(fault);
    return hr;
}

void OpenLayer::release() noexcept {
    // Close with CmsCloseLayer, which is the matching close for a CmsOpenLayer handle (H-110; in the
    // 26100.9444 copy re-read on 2026-10-28 both close bodies decompile identically, I-89).
    //
    // This used to call CmsServicingCloseLayer and take the process down after the work was done -
    // exit 3 with no output, the signature of a corrupted heap that a structured handler cannot
    // catch. Then it closed nothing at all, which avoided the corruption by leaking. The
    // decompilation showed why: the two closes are different functions, and the open's handle owns
    // a MIDL allocation that only CmsCloseLayer releases.
    //
    // Still inside a structured handler. The signature is recovered, not published, so a wrong turn
    // should become a number in the record rather than a silent death.
    if (handle_ && module_) {
        const auto close = reinterpret_cast<PfnCloseLayer>(
            GetProcAddress(static_cast<HMODULE>(module_), "CmsCloseLayer"));
        if (close) call_close_layer(close, &handle_);
    }
    handle_ = nullptr;
    // The module is deliberately left loaded: the service's client library is used again by anything
    // else in this process that touches a layer.
    module_ = nullptr;
}

OpenLayer::~OpenLayer() { release(); }

OpenLayer::OpenLayer(OpenLayer&& other) noexcept
    : module_(other.module_), handle_(other.handle_), detail_(std::move(other.detail_)) {
    other.module_ = nullptr;
    other.handle_ = nullptr;
}

OpenLayer& OpenLayer::operator=(OpenLayer&& other) noexcept {
    if (this != &other) {
        // release(), NOT this->~OpenLayer().
        //
        // Calling the destructor explicitly ended detail_'s lifetime - it is a Json, which owns
        // heap storage - and the next line assigned to that destroyed object. The result was a
        // std::length_error ("vector too long") escaping where nothing could catch it, so the
        // process aborted with exit 3, no output, no crash dump and no Windows Error Reporting
        // record. That was read as "CmsOpenLayer corrupts the heap" and it blocked the open-layer
        // hypothesis for the whole of P4-01. The servicing API was never at fault (H-111).
        release();
        module_ = other.module_;
        handle_ = other.handle_;
        detail_ = std::move(other.detail_);
        other.module_ = nullptr;
        other.handle_ = nullptr;
    }
    return *this;
}

OpenLayer OpenLayer::open_by_id(std::string_view layer_id, int client_id) {
    OpenLayer result;
    if (client_id == 0) client_id = kDefaultClientId;
    GUID id{};
    const std::wstring braced = L"{" + wide(layer_id) + L"}";
    if (FAILED(CLSIDFromString(braced.c_str(), &id))) {
        result.detail_ = Json{{"opened", false}, {"why", "layer id is not a GUID"}, {"layer_id", std::string(layer_id)}};
        return result;
    }
    HMODULE module = LoadLibraryExW(L"cmclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        result.detail_ = Json{{"opened", false}, {"why", "cmclient.dll is not available"},
                              {"last_error", GetLastError()}};
        return result;
    }
    const auto open = reinterpret_cast<PfnOpenLayer>(GetProcAddress(module, "CmsOpenLayer"));
    if (!open) {
        FreeLibrary(module);
        result.detail_ = Json{{"opened", false}, {"why", "cmclient.dll does not export CmsOpenLayer"}};
        return result;
    }
    void* handle = nullptr;
    unsigned long fault = 0;
    const HRESULT hr = call_open_layer(open, &id, client_id, &handle, &fault);
    result.detail_ = Json{{"layer_id", std::string(layer_id)},
                          {"client_id", client_id},
                          {"hresult", hex_code(static_cast<unsigned long>(hr))},
                          {"opened", SUCCEEDED(hr) && handle != nullptr}};
    if (fault != 0) result.detail_["fault"] = hex_code(fault);
    if (SUCCEEDED(hr) && handle) {
        result.module_ = module;
        result.handle_ = handle;
    } else {
        FreeLibrary(module);
    }
    return result;
}
}
