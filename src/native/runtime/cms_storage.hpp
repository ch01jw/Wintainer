#pragma once
#include "common/platform.hpp"

// Create an instance storage the way the platform does: through CmService, not VirtDisk.
//
// Our own instance storage is a plain VirtDisk!CreateVirtualDisk (instance_storage.cpp). The platform
// instead asks CmService to make it (CmsCreateStorage, an RPC to the service that also registers the
// storage in PersistedStorages) and then maps it into a container (CmsMapStorageToContainer). H-117
// showed every HCS-document-expressible lever already equals the platform's, so the remaining
// difference for an independent boot (P4-01) is host-side state the service sets up out of band - and
// a service-created storage is the concrete candidate.
//
// cmdiag.exe exposes the same call but its output is a MUI resource that does not render through a
// redirected handle (H-28), so `cmdiag createstorage` returned 0x80070057 with no readable reason
// (H-119). Calling the export ourselves is how we read the real HRESULT - whether the service rejects
// the request, and with what - rather than guessing from a code that cmdiag also returns for bad args.
//
// This is a probe, not yet the boot path: CmsMapStorageToContainer needs a container to map into, so
// wiring a service storage into a real boot is a larger, container-centric change. This call answers
// the narrower question first.
namespace dbi::runtime {

// Calls CmsCreateStorage(client_id, props, &handle) with props built to match cmdiag's layout and
// reads CmsGetStorageId on success. Reports every HRESULT and any structured-exception code rather
// than throwing on the undocumented call.
//
// Self-cleaning by default: CmsCreateStorage persists the storage with the service, and a close is not
// a delete (CmsCloseStorage, like CmsCloseLayer, only frees the handle's MIDL block), so the default
// path deletes the storage with CmsDeleteStorage on the live handle and then closes it - nothing
// persists. `keep` is the one path that deliberately leaves the storage registered (for inspection);
// the result's `persisted_storage_remains` says which happened. Even so this belongs in the lab (L1)
// on a layer you built. (The CmsDeletePersistedStorage export family is a NOT_SUPPORTED stub here.)
Json probe_cms_create_storage(const std::string& layer_id, int client_id,
                              const std::wstring& parent_folder, bool encrypt, bool keep);
}
