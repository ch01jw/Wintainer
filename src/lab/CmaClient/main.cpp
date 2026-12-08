// CmaClient - send the CmAgent "Cma" HvSocket FirstBootExperienceComplete RPC to a running DBI container, to
// release the guest CmAgent OnCreateSession hook (winlogon WaitOnAddress) so the FirstBoot autologon proceeds -
// the step CmService's FirstBootOperation does during materialize but not on a plain restore. Runs in L1.
// Usage: CmaClient.exe <VmId-GUID> [timeout1-ms] [timeout2-ms]   (VmId = the container's HCS compute-system id)
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include "cma.h"  // MIDL-generated client header

extern "C" void* __RPC_USER MIDL_user_allocate(size_t n) { return malloc(n); }
extern "C" void  __RPC_USER MIDL_user_free(void* p) { free(p); }

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { wprintf(L"usage: CmaClient.exe <VmId-GUID> [t1ms] [t2ms]\n"); return 1; }
    const unsigned long t1 = (argc >= 3 && argv[2]) ? static_cast<unsigned long>(_wtoi64(argv[2])) : 0xFFFFFFFFu;
    const unsigned long t2 = (argc >= 4 && argv[3]) ? static_cast<unsigned long>(_wtoi64(argv[3])) : 0xFFFFFFFFu;

    RPC_WSTR sb = nullptr;
    RPC_STATUS s = RpcStringBindingComposeW(nullptr, reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"ncacn_hvsocket")),
                                            reinterpret_cast<RPC_WSTR>(argv[1]),
                                            reinterpret_cast<RPC_WSTR>(const_cast<wchar_t*>(L"687b1655-17a1-43ef-8eec-a68e2e3c1702")),
                                            nullptr, &sb);
    wprintf(L"compose=%ld binding=%s\n", s, sb ? reinterpret_cast<wchar_t*>(sb) : L"(null)");
    if (s != RPC_S_OK) return 2;

    handle_t hBinding = nullptr;
    s = RpcBindingFromStringBindingW(sb, &hBinding);
    wprintf(L"bind=%ld\n", s);
    if (s != RPC_S_OK) { RpcStringFreeW(&sb); return 3; }

    long complete = -1;
    long hr = -1;
    RpcTryExcept {
        hr = WaitForFirstBootExperienceComplete(hBinding, t1, t2, &complete);
        wprintf(L"WaitForFirstBootExperienceComplete hr=0x%08lx complete=%ld\n", static_cast<unsigned long>(hr), complete);
    } RpcExcept(1) {
        wprintf(L"RPC-exception=%lu\n", RpcExceptionCode());
    } RpcEndExcept

    if (hBinding) RpcBindingFree(&hBinding);
    if (sb) RpcStringFreeW(&sb);
    return 0;
}
