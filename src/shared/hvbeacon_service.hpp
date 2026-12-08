#pragma once
#include <guiddef.h>

// The service id the dbi guest<->host beacon uses on the wire.
//
// A CmService-managed container VM (our windowless DBI guest) only lets a guest reach the host on a service
// that is in the VM's HvSocketConfig.ServiceTable - and that table is built by CmService, not us, so we
// cannot add a service of our own to it. A guest connect on an unlisted id is refused (observed: every
// custom/unlisted id returns WSAECONNREFUSED, never reaches a host listener).
//
// Of the platform's own ServiceTable ids (H-16), befcbc10 is in the table, allows a wildcard host bind, and
// is NOT used by the platform in our boot, so a host HvListen bound to it receives the guest's data while
// nothing else competes for it (proven: 25 reports delivered guest->host, VmId = the container's). The
// others are either taken by the platform (e5afd2e3/f58797f6/abd802e8 accept = platform listening) or do
// not reach a wildcard host bind (7b3014c3/e97910d9/a715ac94 = no delivery). So befcbc10 is our transport.
// This is a reused platform id, not one of ours; if a future build makes the platform listen on it, revisit.
namespace dbi {
// {befcbc10-1381-45ab-946e-b1a12d6bce94} - a platform ServiceTable id we borrow as the guest->host transport.
constexpr GUID kDbiBeaconService = {
    0xbefcbc10, 0x1381, 0x45ab, {0x94, 0x6e, 0xb1, 0xa1, 0x2d, 0x6b, 0xce, 0x94}};
}  // namespace dbi
