// WsbShim: hosts the WsbRemoteClient RPC interface (UUID A2C2C5F7-CFD1-46EC-B469-075397620AFC v1.0) that the
// real WindowsSandboxClient.exe requires in stage 1. Without it the client fails with 0x800706d9
// (EPT_S_NOT_REGISTERED), because normally WindowsSandbox.exe (the manager) registers this interface. We stand
// in for that manager with three no-op procs; the client then proceeds to stage 2 and connects the enhanced-
// session named pipe (\\.\pipe\<ContainerId>) of our restored DBI VM itself. Lab tool: runs in L1 while a user
// launches WindowsSandboxClient against a restored DBI VM. Read-mostly from the user's view (registers a local
// ALPC RPC endpoint only).
//
// Recovered wire (binary-analyst Q9-Q12): opnum0 Initialize([in] handle_t, [in] GUID, [out] ctx) -> HRESULT;
// opnum1 SessionConnected([in] ctx) -> HRESULT; opnum2 Close([in,out] ctx*) -> HRESULT. All return S_OK.
#include <windows.h>
#include <rpc.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "wsb.h"  // MIDL-generated server header (manager prototypes + WsbRemoteClient_v1_0_s_ifspec)

#pragma comment(lib, "rpcrt4.lib")

namespace {
FILE* g_log = nullptr;
void logln(const wchar_t* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vwprintf(fmt, ap);
    if (g_log) { va_list ap2; va_start(ap2, fmt); vfwprintf(g_log, fmt, ap2); va_end(ap2); fflush(g_log); }
    va_end(ap);
}
}  // namespace

// ---- RPC manager routines (no-ops; the real work is CmService's pipe + the client's own stage-2) ----
// NOTE: the exact parameter forms (GUID by value vs pointer) must match the MIDL-generated wsb.h. If the build
// fails on a prototype mismatch, adjust these to wsb.h's declared signatures.
HRESULT WsbRemoteClientInitialize(handle_t /*hBinding*/, WSB_GUID containerId, WSB_SESSION_HANDLE* phSession) {
    void* ctx = std::malloc(sizeof(WSB_GUID));
    if (!ctx) return E_OUTOFMEMORY;
    std::memcpy(ctx, &containerId, sizeof(WSB_GUID));
    *phSession = ctx;
    logln(L"[WsbShim] Initialize container={%08lX-%04X-%04X-...} ctx=%p -> S_OK\n",
          containerId.Data1, containerId.Data2, containerId.Data3, ctx);
    return S_OK;
}

HRESULT WsbRemoteSessionConnected(WSB_SESSION_HANDLE /*hSession*/) {
    logln(L"[WsbShim] SessionConnected -> S_OK\n");
    return S_OK;
}

HRESULT WsbRemoteClientClose(WSB_SESSION_HANDLE* phSession) {
    if (phSession && *phSession) { std::free(*phSession); *phSession = nullptr; }
    logln(L"[WsbShim] Close -> S_OK\n");
    return S_OK;
}

// Context-handle rundown: free the ctx if the client dies without calling Close.
void __RPC_USER WSB_SESSION_HANDLE_rundown(WSB_SESSION_HANDLE h) {
    if (h) std::free(h);
    logln(L"[WsbShim] ctx rundown\n");
}

// RPC NDR allocator (required by the generated stub).
void* __RPC_USER MIDL_user_allocate(size_t n) { return std::malloc(n); }
void __RPC_USER MIDL_user_free(void* p) { std::free(p); }

// Allow any local caller (the viewer runs as the interactive user, we may run as SYSTEM).
RPC_STATUS RPC_ENTRY SecurityCallback(RPC_IF_HANDLE /*ifspec*/, void* /*context*/) { return RPC_S_OK; }

int wmain() {
    g_log = _wfopen(L"C:\\lab\\demo\\wsbshim.log", L"w");
    RPC_STATUS s;

    s = RpcServerUseProtseqW(reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"ncalrpc")),
                             RPC_C_PROTSEQ_MAX_REQS_DEFAULT, nullptr);
    logln(L"RpcServerUseProtseqW(ncalrpc) = %ld\n", s);
    if (s != RPC_S_OK && s != RPC_S_DUPLICATE_ENDPOINT) return (int)s;

    s = RpcServerRegisterIf3(WsbRemoteClient_v1_0_s_ifspec, nullptr, nullptr,
                             RPC_IF_AUTOLISTEN | RPC_IF_ALLOW_CALLBACKS_WITH_NO_AUTH,
                             RPC_C_LISTEN_MAX_CALLS_DEFAULT, 0, SecurityCallback, nullptr);
    logln(L"RpcServerRegisterIf3 = %ld\n", s);
    if (s != RPC_S_OK) return (int)s;

    RPC_BINDING_VECTOR* bv = nullptr;
    s = RpcServerInqBindings(&bv);
    logln(L"RpcServerInqBindings = %ld (count=%lu)\n", s, (s == RPC_S_OK && bv) ? bv->Count : 0);
    if (s != RPC_S_OK) return (int)s;

    s = RpcEpRegisterW(WsbRemoteClient_v1_0_s_ifspec, bv, nullptr,
                       reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"DBI WsbShim")));
    logln(L"RpcEpRegisterW = %ld  (0 = endpoint published; 0x800706d9 now resolvable)\n", s);

    logln(L"WsbShim listening on ncalrpc. Launch WindowsSandboxClient now. (kill this process to stop)\n");
    s = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, FALSE);  // blocks until RpcMgmtStopServerListening
    logln(L"RpcServerListen returned = %ld\n", s);

    if (bv) { RpcEpUnregister(WsbRemoteClient_v1_0_s_ifspec, bv, nullptr); RpcBindingVectorFree(&bv); }
    if (g_log) std::fclose(g_log);
    return 0;
}
