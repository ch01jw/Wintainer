#pragma once
#include "common/platform.hpp"

// Holding the layer open while an instance runs.
//
// The platform never boots a layer it has not opened: CmService keeps a layer handle for the whole
// life of the compute systems built from it. We did not, and the symptom fits - the firmware loads
// bootmgfw.efi (a real file in the layer's EFI directory, 0x2020) and then resets, which is where it
// would first have to read a file that IS a WCI placeholder (winload.efi, 0x3620: sparse, reparse,
// offline). Resolving those through the "os" share is what ReparseBaseLayer asks for, and nothing we
// pass in the compute system document can arrange it on its own.
//
// CmsOpenLayer's shape is code evidence recovered by static analysis, not a published ABI
// (H-28, H-29), so every call is recorded with its result.
namespace dbi::runtime {

// An open layer handle. Closing it is what the destructor is for; an instance that outlives this
// object is an instance whose layer is no longer held.
class OpenLayer {
public:
    OpenLayer() = default;
    ~OpenLayer();
    OpenLayer(const OpenLayer&) = delete;
    OpenLayer& operator=(const OpenLayer&) = delete;
    OpenLayer(OpenLayer&& other) noexcept;
    OpenLayer& operator=(OpenLayer&& other) noexcept;

    bool open() const { return handle_ != nullptr; }
    const Json& detail() const { return detail_; }

    // Layer id read back from the open handle (CmsServicingGetLayerId: the GUID at +8 of the
    // handle block, the same layout CmsOpenLayer fills on 26100.9444 and 29683). Empty when closed.
    std::string handle_layer_id() const;
    // Asks the service to delete this layer (CmsServicingDeleteLayer on the open handle; it reads
    // only the resource handle at +0, I-89). The handle stays open; closing it is what lets the
    // service collect the layer and its dependents.
    HRESULT request_delete(Json& detail);
    // Closes now (CmsCloseLayer) and reports the result. On failure the service kept the handle
    // block, so the destructor tries once more.
    HRESULT close(Json& detail);

    // Opens the layer by id. Reports rather than throws: a platform without cmclient.dll is an
    // answer, and so is a layer the service will not hand over.
    static OpenLayer open_by_id(std::string_view layer_id, int client_id);

private:
    // Releases the handle and forgets the module, leaving every member valid to assign over.
    // The destructor and the move-assignment both go through here; the move-assignment used to
    // call ~OpenLayer() directly, which destroyed detail_ and then assigned to it (H-111).
    void release() noexcept;

    void* module_ = nullptr;
    void* handle_ = nullptr;
    Json detail_ = Json::object();
};
}
