#pragma once
// Host-side names that let the windows showing a workspace's live view take turns (D-20261029-02). The
// guest streams to one listener at a time, so the Wintainer overview steps aside when a DbiView window for
// the same workspace opens. Host only: nothing here is on the wire or in the guest.
#include <Windows.h>
#include <objbase.h>
#include <string>

namespace dbi::view::host {
// "{XXXXXXXX-XXXX-...}" as StringFromGUID2 writes it.
inline std::wstring canonical(const GUID& vmid) {
    wchar_t text[64]{};
    StringFromGUID2(vmid, text, 64);
    return text;
}
// Held by the DbiView window of that workspace for its whole life (one window per workspace).
inline std::wstring window_mutex(const GUID& vmid) { return L"Local\\DbiView" + canonical(vmid); }
// Exists while the overview holds that workspace's listener. A DbiView that cannot bind sets it, and the
// overview lets the listener go.
inline std::wstring yield_event(const GUID& vmid) { return L"Local\\WintainerYield" + canonical(vmid); }
}  // namespace dbi::view::host
