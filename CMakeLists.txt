cmake_minimum_required(VERSION 3.25)
project(host_dbi_runtime VERSION 0.2.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "dbictl currently requires Windows x64 and MSVC")
endif()
file(REAL_PATH "${CMAKE_SOURCE_DIR}/tmp" dbi_tmp)
file(REAL_PATH "${CMAKE_BINARY_DIR}" dbi_binary)
string(TOLOWER "${dbi_tmp}/" dbi_tmp_prefix)
string(TOLOWER "${dbi_binary}/" dbi_binary_prefix)
string(FIND "${dbi_binary_prefix}" "${dbi_tmp_prefix}" dbi_within_tmp)
if(NOT dbi_within_tmp EQUAL 0)
  message(FATAL_ERROR "Build artifacts must be placed under the project's tmp directory")
endif()

# Static CRT (/MT, /MTd for Debug): the executables also run inside clean lab and DBI guests, which have
# no Visual C++ runtime, let alone the debug one.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(json_version 3.12.0)
set(json_hash aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63)
set(json_include "${dbi_tmp}/deps/nlohmann-json-${json_version}/include")
set(json_header "${json_include}/nlohmann/json.hpp")
if(NOT EXISTS "${json_header}")
  file(MAKE_DIRECTORY "${json_include}/nlohmann")
  file(DOWNLOAD "https://github.com/nlohmann/json/releases/download/v${json_version}/json.hpp"
    "${json_header}" EXPECTED_HASH "SHA256=${json_hash}" TLS_VERIFY ON STATUS json_status)
  list(GET json_status 0 json_status_code)
  if(NOT json_status_code EQUAL 0)
    message(FATAL_ERROR "Pinned JSON dependency download failed: ${json_status}")
  endif()
endif()
file(SHA256 "${json_header}" actual_json_hash)
if(NOT actual_json_hash STREQUAL json_hash)
  message(FATAL_ERROR "JSON dependency SHA-256 mismatch")
endif()

add_library(dbi_core STATIC
  src/native/common/execution_identity.cpp
  src/native/common/platform.cpp
  src/native/inspect/host_inspector.cpp
  src/native/inspect/query_worker.cpp
  src/native/inspect/features_worker.cpp
  src/native/image/build_record.cpp
  src/native/image/operation_log.cpp
  src/native/image/build_runner.cpp
  src/native/image/build_worker.cpp
  src/native/image/automation_assets.cpp
  src/native/image/builder.cpp
  src/native/image/image_plan.cpp
  src/native/image/layer_metadata.cpp
  src/native/image/profile.cpp
  src/native/image/recipe.cpp
  src/native/image/verify.cpp
  src/native/orchestrator/orchestrator.cpp
  src/native/runtime/boot_contract.cpp
  src/native/runtime/cms_storage.cpp
  src/native/runtime/cms_container.cpp
  src/native/runtime/cms_lifetime.cpp
  src/native/runtime/hcs_runtime.cpp
  src/native/runtime/instance.cpp
  src/native/runtime/instance_storage.cpp
  src/native/runtime/layer_filter.cpp
  src/native/runtime/layer_handle.cpp
  src/native/runtime/workspace.cpp
  src/native/runtime/workspace_broker.cpp
  src/native/runtime/broker_launch.cpp
  src/native/runtime/workspace_control.cpp
  src/native/runtime/workspace_share.cpp
  src/native/runtime/workspace_native.cpp
  src/native/runtime/workspace_image.cpp
  src/native/runtime/workspace_cleanup.cpp
  src/native/runtime/image_retire.cpp
  src/native/runtime/layer_census.cpp
  src/native/runtime/workspace_reconcile.cpp
  src/native/runtime/sandbox_presence.cpp
  src/native/runtime/guest_payload.cpp
  src/native/runtime/workspace_view.cpp
  src/native/runtime/workspace_view_page.cpp
  src/native/runtime/workspace_viewer.cpp
  src/native/runtime/egress_proxy.cpp)
target_compile_features(dbi_core PUBLIC cxx_std_20)
target_include_directories(dbi_core PUBLIC src/native)
target_include_directories(dbi_core SYSTEM PUBLIC "${json_include}")
target_compile_definitions(dbi_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(dbi_core PUBLIC /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(dbi_core PUBLIC advapi32 bcrypt version ole32 oleaut32 wbemuuid virtdisk ws2_32 rpcrt4 shell32 iphlpapi)
# Image records add a digest and GUID below the user's root. Opt the host programs and their
# filesystem tests into Windows' long-path support; do not change the machine-wide policy.
target_sources(dbi_core INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src/native/common/long-path.manifest")

add_executable(dbictl src/native/cli/main.cpp)
target_link_libraries(dbictl PRIVATE dbi_core)

add_executable(WorkspaceSmoke src/lab/WorkspaceSmoke/main.cpp)
target_link_libraries(WorkspaceSmoke PRIVATE dbi_core)

add_executable(ImageFailureProbe src/lab/ImageFailureProbe/main.cpp)
target_link_libraries(ImageFailureProbe PRIVATE dbi_core)

# Guest-side programs: standalone Win32, no dbi_core dependency (they run inside guests).
# They share src/guest/common (GuiProbe's counter code, which SessionAgent decodes).
add_library(dbi_guest_common INTERFACE)
target_compile_features(dbi_guest_common INTERFACE cxx_std_20)
target_include_directories(dbi_guest_common INTERFACE src/guest)
target_compile_definitions(dbi_guest_common INTERFACE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(dbi_guest_common INTERFACE /W4 /WX /permissive- /utf-8 /EHsc)

add_executable(GuiProbe WIN32 src/guest/GuiProbe/main.cpp)
target_link_libraries(GuiProbe PRIVATE dbi_guest_common user32 gdi32 shell32 ole32)

# JSON is header-only, so the agent stays a single executable without runtime dependencies.
add_executable(SessionAgent WIN32 src/guest/SessionAgent/main.cpp)
target_include_directories(SessionAgent SYSTEM PRIVATE "${json_include}")
target_link_libraries(SessionAgent PRIVATE dbi_guest_common user32 shell32 ole32 advapi32 wtsapi32 d3d11 dxgi windowscodecs wer)

# Credential-free product bootstrap; refuses outside an explicitly prepared image.
add_executable(WorkspaceSession src/guest/WorkspaceSession/main.cpp)
target_link_libraries(WorkspaceSession PRIVATE dbi_guest_common advapi32 userenv wtsapi32 ole32 oleaut32 taskschd)
# DbiBoot: the only DBI program in the layer; starts the agent payload the host attaches at run time.
add_executable(DbiBoot src/guest/DbiBoot/main.cpp)
target_include_directories(DbiBoot SYSTEM PRIVATE "${json_include}")
target_link_libraries(DbiBoot PRIVATE dbi_guest_common advapi32 bcrypt shell32 ole32)
# Its bytes key the layer (automation inputs). Since a contract no longer pins them (scope v4, D-20261103-01),
# a relink that changes only a timestamp or a PDB would silently start a new layer on every PC: reproducible
# compile and link, no incremental link, and no PDB at all (with one, the PDB GUID changed on every relink,
# also with /Z7 and /Brepro - observed 2026-11-03). DbiBoot reports its steps in the guest registry instead.
# The same bytes from any checkout folder (D-20261105-02; observed 2026-11-05: another folder gave another DbiBoot,
# so another layer on every PC that used that package):
# - the release CRT and no assertions in every configuration: the debug CRT/STL and nlohmann/json assertions
#   embed absolute header paths (this checkout's tmp\deps, the Visual Studio install). An assertion dialog in a
#   headless guest would only hang the boot anyway. DbiBoot links nothing built here, so no CRT mismatch.
# - no debug information at all (no PDB, nothing embedded; the old /Z7 objects also carried the command line).
# - deterministic objects with this checkout mapped to one name: the object still records its own path, and
#   /Brepro hashes the objects into the image's timestamp and repro entry.
set_property(TARGET DbiBoot PROPERTY MSVC_DEBUG_INFORMATION_FORMAT "")
set_property(TARGET DbiBoot PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_definitions(DbiBoot PRIVATE NDEBUG _ITERATOR_DEBUG_LEVEL=0)
file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" dbi_source_native)
target_compile_options(DbiBoot PRIVATE /Brepro /experimental:deterministic "/pathmap:${dbi_source_native}=\\minobox")
target_link_options(DbiBoot PRIVATE /Brepro /INCREMENTAL:NO /DEBUG:NONE)
# Wintainer Display (D-20261110-02): an IddCx virtual monitor inside each VM so every VM has its own screen size.
# The driver needs the WDK's UMDF/IddCx headers and stub libraries: the unpacked Microsoft.Windows.WDK.x64 NuGet
# package (its "c" folder; build-dbi.ps1 passes tmp\wdk\<version>\c when it is there). Without it neither the
# driver nor its setup tool is built, and the agent payload simply goes without them (guest_payload.hpp).
set(DBI_WDK_DIR "" CACHE PATH "Unpacked Microsoft.Windows.WDK.x64 NuGet package (its c folder) for the Wintainer Display driver")
set(dbi_wdk_sdk 10.0.26100.0)
if(DBI_WDK_DIR AND EXISTS "${DBI_WDK_DIR}/Include/wdf/umdf/2.25/wdf.h" AND EXISTS "${DBI_WDK_DIR}/Include/${dbi_wdk_sdk}/um/iddcx/1.2/IddCx.h")
  add_library(WintainerDisplayDriver SHARED src/guest/WintainerDisplay/driver.cpp)
  set_target_properties(WintainerDisplayDriver PROPERTIES OUTPUT_NAME WintainerDisplay)
  target_include_directories(WintainerDisplayDriver PRIVATE src/guest/WintainerDisplay)
  target_include_directories(WintainerDisplayDriver SYSTEM PRIVATE "${DBI_WDK_DIR}/Include/wdf/umdf/2.25" "${DBI_WDK_DIR}/Include/${dbi_wdk_sdk}/um/iddcx/1.2")
  target_compile_features(WintainerDisplayDriver PRIVATE cxx_std_20)
  # Release CRT and no assertions in every configuration, as DbiBoot: the driver runs in WUDFHost in session 0, where a
  # debug-CRT assertion dialog would only stall the adapter (IddCx gives callbacks seconds, not a person).
  set_property(TARGET WintainerDisplayDriver PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
  target_compile_definitions(WintainerDisplayDriver PRIVATE NDEBUG _ITERATOR_DEBUG_LEVEL=0 UNICODE _UNICODE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
                             UMDF_VERSION_MAJOR=2 UMDF_VERSION_MINOR=25)
  target_compile_options(WintainerDisplayDriver PRIVATE /W4 /WX /permissive- /utf-8 /EHsc /external:W0)
  target_link_libraries(WintainerDisplayDriver PRIVATE "${DBI_WDK_DIR}/Lib/wdf/umdf/x64/2.25/WdfDriverStubUm.lib"
    "${DBI_WDK_DIR}/Lib/${dbi_wdk_sdk}/um/x64/iddcx/1.2/iddcxstub.lib" d3d11 dxgi avrt advapi32 ntdll)
  # The package Inf2Cat signs off (the catalog); WintainerDisplay.exe carries the INF and the catalog and signs them
  # inside the VM with a one-time certificate (I-169).
  set(dbi_display_package "${CMAKE_BINARY_DIR}/display_package")
  set(dbi_display_inf "${CMAKE_SOURCE_DIR}/src/guest/WintainerDisplay/WintainerDisplay.inf")
  add_custom_command(
    OUTPUT "${dbi_display_package}/wintainerdisplay.cat" "${CMAKE_BINARY_DIR}/generated/display_package.hpp"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${dbi_display_package}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${dbi_display_package}" "${CMAKE_BINARY_DIR}/generated"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:WintainerDisplayDriver>" "${dbi_display_inf}" "${dbi_display_package}"
    COMMAND "${DBI_WDK_DIR}/bin/${dbi_wdk_sdk}/x86/Inf2Cat.exe" "/driver:${dbi_display_package}" /os:10_GE_X64
    COMMAND "${CMAKE_COMMAND}" -DINF=${dbi_display_inf} -DCAT=${dbi_display_package}/wintainerdisplay.cat
            -DOUT=${CMAKE_BINARY_DIR}/generated/display_package.hpp -P "${CMAKE_SOURCE_DIR}/src/guest/WintainerDisplay/make_package_header.cmake"
    DEPENDS WintainerDisplayDriver "${dbi_display_inf}" "${CMAKE_SOURCE_DIR}/src/guest/WintainerDisplay/make_package_header.cmake"
    COMMENT "Wintainer Display driver catalog (Inf2Cat) and package header"
    VERBATIM)
  add_executable(WintainerDisplayTool src/guest/WintainerDisplay/setup_main.cpp "${CMAKE_BINARY_DIR}/generated/display_package.hpp")
  set_target_properties(WintainerDisplayTool PROPERTIES OUTPUT_NAME WintainerDisplay)
  target_include_directories(WintainerDisplayTool PRIVATE src/guest/WintainerDisplay "${CMAKE_BINARY_DIR}/generated")
  target_link_libraries(WintainerDisplayTool PRIVATE dbi_guest_common setupapi newdev cfgmgr32 crypt32 user32 advapi32)
endif()

add_executable(WorkspaceAgent src/guest/WorkspaceAgent/main.cpp)
target_include_directories(WorkspaceAgent PRIVATE src)
target_include_directories(WorkspaceAgent SYSTEM PRIVATE "${json_include}")
target_link_libraries(WorkspaceAgent PRIVATE dbi_guest_common advapi32 ws2_32 ole32 user32 gdi32 windowscodecs wtsapi32 dwmapi wininet shell32)
target_link_options(WorkspaceAgent PRIVATE /DELAYLOAD:wininet.dll)
target_link_libraries(WorkspaceAgent PRIVATE delayimp)
# DbiLogon: one-shot SYSTEM-service bootstrap that gives the VM a working auto-logon (fresh password on a
# built-in account), so a desktop session exists for the AI-access agent. Baked into the layer as a service.
add_executable(DbiLogon src/guest/DbiLogon/main.cpp)
target_compile_features(DbiLogon PRIVATE cxx_std_20)
target_include_directories(DbiLogon PRIVATE src)
target_compile_definitions(DbiLogon PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(DbiLogon PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(DbiLogon PRIVATE advapi32 bcrypt netapi32 ws2_32)

# GuestBridge: the AI-access agent inside a DBI VM. Serves screenshot/click/type over a guest-initiated
# AF_HYPERV connection (D3D11 capture + SendInput), so an AI can drive the windowless VM natively.
add_executable(GuestBridge src/guest/GuestBridge/main.cpp)
target_compile_features(GuestBridge PRIVATE cxx_std_20)
target_include_directories(GuestBridge PRIVATE src)
target_compile_definitions(GuestBridge PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(GuestBridge PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(GuestBridge PRIVATE ws2_32 d3d11 dxgi windowscodecs user32 wtsapi32 ole32 advapi32)

# HvBeacon: guest-side Hyper-V-socket beacon. Console subsystem (no window), standalone, baked into the
# layer and started at boot; it reports the guest's session state to the host over AF_HYPERV. ws2_32 for
# the socket, wtsapi32 for the session query.
add_executable(HvBeacon src/guest/HvBeacon/main.cpp)
target_compile_features(HvBeacon PRIVATE cxx_std_20)
target_include_directories(HvBeacon PRIVATE src)
target_compile_definitions(HvBeacon PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(HvBeacon PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(HvBeacon PRIVATE ws2_32 wtsapi32 ole32 advapi32)

# GuestControl: the host side of the AI-access channel. Accepts GuestBridge's connection and relays
# screenshot/click/type commands - the CLI an AI (or the MCP wrapper) uses to drive the DBI VM.
add_executable(GuestControl src/host/GuestControl/main.cpp)
target_include_directories(GuestControl SYSTEM PRIVATE "${json_include}")
target_compile_features(GuestControl PRIVATE cxx_std_20)
target_include_directories(GuestControl PRIVATE src)
target_compile_definitions(GuestControl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(GuestControl PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(GuestControl PRIVATE ws2_32 ole32 advapi32)

# DbiView: the window for one workspace (D-20261029-02). Draws the guest agent's live-view stream and
# sends mouse and keyboard back over AF_HYPERV; no RDP, no logon. Packaged next to dbictl.
add_executable(DbiView WIN32 src/host/DbiView/main.cpp)
target_include_directories(DbiView SYSTEM PRIVATE "${json_include}")
target_compile_features(DbiView PRIVATE cxx_std_20)
target_include_directories(DbiView PRIVATE src)
target_compile_definitions(DbiView PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(DbiView PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(DbiView PRIVATE ws2_32 ole32 shell32 user32 gdi32 gdiplus dwmapi)

# Wintainer: the overview of every workspace in progress (live thumbnails), opening a workspace's DbiView
# window and starting or stopping workspaces through dbictl and the launcher. Packaged next to dbictl.
add_executable(Wintainer WIN32 src/host/Wintainer/main.cpp)
target_include_directories(Wintainer SYSTEM PRIVATE "${json_include}")
target_compile_features(Wintainer PRIVATE cxx_std_20)
target_include_directories(Wintainer PRIVATE src)
target_compile_definitions(Wintainer PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(Wintainer PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(Wintainer PRIVATE dbi_core ws2_32 ole32 shell32 user32 gdi32 gdiplus dwmapi comctl32)

# HvListen: the L1-host side of that channel. Registers the service id under GuestCommunicationServices
# and prints every JSON line a guest sends over AF_HYPERV. Runs where CmService runs, so it is a lab tool.
add_executable(HvListen src/lab/HvListen/main.cpp)
target_compile_features(HvListen PRIVATE cxx_std_20)
target_include_directories(HvListen PRIVATE src)
target_compile_definitions(HvListen PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(HvListen PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(HvListen PRIVATE ws2_32 ole32 advapi32)

# Lab-side probe for the Container Manager client API (cmclient.dll). It runs where CmService runs, so it
# lives apart from the guest-session tools; it resolves undocumented exports and records what it found.
add_executable(LayerProbe src/lab/LayerProbe/main.cpp)
target_include_directories(LayerProbe SYSTEM PRIVATE "${json_include}")
target_compile_features(LayerProbe PRIVATE cxx_std_20)
target_compile_definitions(LayerProbe PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(LayerProbe PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(LayerProbe PRIVATE ole32 advapi32 shell32 bcrypt version)

# VideoAttach: lab tool that opens a running compute system and adds the enhanced-mode video pipe
# (HcsModifyComputeSystem), to test whether we can give a windowless DBI VM a Sandbox-style screen on
# demand. Links dbi_core for the HCS wrappers; runs where CmService runs (L1).
add_executable(VideoAttach src/lab/VideoAttach/main.cpp)
target_link_libraries(VideoAttach PRIVATE dbi_core)

# IddCreate: creates a software device (SwDeviceCreate) with hardware id RdpIdd_IndirectDisplay so the
# Rdp Indirect Display Driver stack instantiates a WDDM display adapter inside a minimal DBI container
# (the device node the real Sandbox manager creates, which ours never does). Runs inside the container.
add_executable(IddCreate src/lab/IddCreate/main.cpp)
target_compile_features(IddCreate PRIVATE cxx_std_20)
target_compile_definitions(IddCreate PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(IddCreate PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
# SwDeviceCreate is resolved dynamically from cfgmgr32.dll at runtime (see main.cpp); dxgi for the
# real graphics-adapter LUID that RdpIdd's AdapterLuid property needs.
target_link_libraries(IddCreate PRIVATE dxgi)

# HeadlessSession: calls winsta!WinStationCreateHeadlessSession to create a viewer-less logged-on session with an
# explicit credential (RE 2026-10-13). Run as SYSTEM in the guest. secur32 for SspiEncode/MarshalAuthIdentity.
add_executable(HeadlessSession src/lab/HeadlessSession/main.cpp)
target_compile_features(HeadlessSession PRIVATE cxx_std_20)
target_compile_definitions(HeadlessSession PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(HeadlessSession PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(HeadlessSession PRIVATE secur32)

# SessionRun: launches a program in the active interactive console session (winsta0\default) via
# CreateProcessAsUser; run as SYSTEM to inject the enhanced-session viewer into the logged-in desktop.
add_executable(SessionRun src/lab/SessionRun/main.cpp)
target_compile_features(SessionRun PRIVATE cxx_std_20)
target_compile_definitions(SessionRun PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(SessionRun PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
target_link_libraries(SessionRun PRIVATE wtsapi32 userenv advapi32)

# WsbShim: hosts the WsbRemoteClient RPC interface so the real WindowsSandboxClient.exe can connect to a
# restored DBI VM (it otherwise fails 0x800706d9 because WindowsSandbox.exe normally registers it). The
# interface is generated from wsb.idl by MIDL (in PATH inside the VS dev shell); we compile only the server
# stub. Lab tool; runs in L1.
find_program(MIDL_EXECUTABLE midl)
if(MIDL_EXECUTABLE)
  enable_language(C)  # the MIDL-generated server stub (wsb_s.c / wsb_i.c) is C; the project is otherwise CXX-only
  set(wsb_gen_dir "${CMAKE_BINARY_DIR}/wsbshim_gen")
  file(MAKE_DIRECTORY "${wsb_gen_dir}")
  add_custom_command(
    OUTPUT "${wsb_gen_dir}/wsb_s.c" "${wsb_gen_dir}/wsb.h"
    COMMAND "${MIDL_EXECUTABLE}" /nologo /env x64 /out "${wsb_gen_dir}"
            /h wsb.h /server stub /client none
            "${CMAKE_SOURCE_DIR}/src/lab/WsbShim/wsb.idl"
    DEPENDS "${CMAKE_SOURCE_DIR}/src/lab/WsbShim/wsb.idl"
    COMMENT "MIDL wsb.idl -> wsb_s.c/wsb.h"
    VERBATIM)
  # The same server stub, as a library for the product viewer command (`dbictl workspace viewer`
  # hosts this endpoint while WindowsSandboxClient runs). Without MIDL the command reports
  # viewer_unavailable; everything else in dbi_core builds the same.
  add_library(dbi_wsb_stub STATIC "${wsb_gen_dir}/wsb_s.c")
  target_include_directories(dbi_wsb_stub PUBLIC "${wsb_gen_dir}")
  target_compile_definitions(dbi_wsb_stub PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(dbi_wsb_stub PRIVATE /W3 /utf-8)
  target_link_libraries(dbi_wsb_stub PUBLIC rpcrt4)
  target_link_libraries(dbi_core PUBLIC dbi_wsb_stub)
  target_compile_definitions(dbi_core PUBLIC DBI_WSB_STUB=1)
  add_executable(WsbShim src/lab/WsbShim/main.cpp "${wsb_gen_dir}/wsb_s.c")
  target_include_directories(WsbShim PRIVATE "${wsb_gen_dir}")
  target_compile_definitions(WsbShim PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  # No /WX here: MIDL-generated stub code is not warning-clean under /W4.
  target_compile_options(WsbShim PRIVATE /W3 /utf-8 /EHsc)
  target_link_libraries(WsbShim PRIVATE rpcrt4)

  # CmaClient: ncacn_hvsocket CLIENT for the CmAgent "Cma" RPC. Sends opnum 8 (WaitForFirstBootExperienceComplete)
  # to a restored container's VmId to release the guest winlogon FirstBoot hook (the step CmService's materialize
  # sends but a plain restore does not). We compile only the client stub (cma_c.c). Lab tool; runs in L1.
  set(cma_gen_dir "${CMAKE_BINARY_DIR}/cmaclient_gen")
  file(MAKE_DIRECTORY "${cma_gen_dir}")
  add_custom_command(
    OUTPUT "${cma_gen_dir}/cma_c.c" "${cma_gen_dir}/cma.h"
    COMMAND "${MIDL_EXECUTABLE}" /nologo /env x64 /out "${cma_gen_dir}"
            /h cma.h /client stub /server none
            "${CMAKE_SOURCE_DIR}/src/lab/CmaClient/cma.idl"
    DEPENDS "${CMAKE_SOURCE_DIR}/src/lab/CmaClient/cma.idl"
    COMMENT "MIDL cma.idl -> cma_c.c/cma.h"
    VERBATIM)
  add_executable(CmaClient src/lab/CmaClient/main.cpp "${cma_gen_dir}/cma_c.c")
  target_include_directories(CmaClient PRIVATE "${cma_gen_dir}")
  target_compile_definitions(CmaClient PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(CmaClient PRIVATE /W3 /utf-8 /EHsc)
  target_link_libraries(CmaClient PRIVATE rpcrt4)

  # HeadlessRpc: ncalrpc+PKT_PRIVACY CLIENT for termsrv/LSM RpcCreateHeadlessFullSession (opnum 11, iface
  # {1f260487-...}) to create a viewer-less logged-on session, bypassing the ACCESS_DENIED the public winsta
  # export hits. Compile only the client stub (headless_c.c). Lab tool; runs in L1 as SYSTEM.
  set(hdl_gen_dir "${CMAKE_BINARY_DIR}/headlessrpc_gen")
  file(MAKE_DIRECTORY "${hdl_gen_dir}")
  add_custom_command(
    OUTPUT "${hdl_gen_dir}/headless_c.c" "${hdl_gen_dir}/headless_h.h"
    COMMAND "${MIDL_EXECUTABLE}" /nologo /env x64 /out "${hdl_gen_dir}"
            /h headless_h.h /client stub /server none
            "${CMAKE_SOURCE_DIR}/src/lab/HeadlessRpc/headless.idl"
    DEPENDS "${CMAKE_SOURCE_DIR}/src/lab/HeadlessRpc/headless.idl"
    COMMENT "MIDL headless.idl -> headless_c.c/headless_h.h"
    VERBATIM)
  add_executable(HeadlessRpc src/lab/HeadlessRpc/main.cpp "${hdl_gen_dir}/headless_c.c")
  target_include_directories(HeadlessRpc PRIVATE "${hdl_gen_dir}")
  target_compile_definitions(HeadlessRpc PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(HeadlessRpc PRIVATE /W3 /utf-8 /EHsc)
  target_link_libraries(HeadlessRpc PRIVATE rpcrt4 secur32)
else()
  message(WARNING "midl.exe not found; WsbShim/CmaClient will not be built")
endif()

add_custom_target(dbi_profiles ALL
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_SOURCE_DIR}/profiles" "${CMAKE_BINARY_DIR}/profiles"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_SOURCE_DIR}/contracts" "${CMAKE_BINARY_DIR}/contracts")

include(CTest)
if(BUILD_TESTING)
  add_executable(dbi_execution_identity_tests tests/native/execution_identity_tests.cpp)
  target_link_libraries(dbi_execution_identity_tests PRIVATE dbi_core)
  add_test(NAME actual_execution_identity_boundaries COMMAND dbi_execution_identity_tests)
  add_executable(dbi_plan_tests tests/native/plan_tests.cpp)
  add_executable(dbi_build_worker_tests tests/native/build_worker_tests.cpp)
  target_link_libraries(dbi_build_worker_tests PRIVATE dbi_core)
  add_test(NAME owned_build_worker_lifetime COMMAND dbi_build_worker_tests)
add_executable(dbi_image_cache_tests tests/native/image_cache_tests.cpp)
target_link_libraries(dbi_image_cache_tests PRIVATE dbi_core)
add_test(NAME image_cache_failure_admission COMMAND dbi_image_cache_tests)
  add_executable(dbi_layer_census_tests tests/native/layer_census_tests.cpp)
  target_link_libraries(dbi_layer_census_tests PRIVATE dbi_core)
  add_test(NAME layer_census_and_image_limit COMMAND dbi_layer_census_tests)
  target_link_libraries(dbi_plan_tests PRIVATE dbi_core)
  add_test(NAME planner_invariants COMMAND dbi_plan_tests)
  add_executable(dbi_agent_tests tests/native/agent_tests.cpp)
  target_link_libraries(dbi_agent_tests PRIVATE dbi_guest_common)
  add_test(NAME guest_agent_invariants COMMAND dbi_agent_tests)
  add_executable(dbi_layer_tests tests/native/layer_tests.cpp)
  target_link_libraries(dbi_layer_tests PRIVATE dbi_core)
  add_test(NAME layer_metadata_invariants COMMAND dbi_layer_tests)
  add_executable(dbi_recipe_tests tests/native/recipe_tests.cpp)
  target_link_libraries(dbi_recipe_tests PRIVATE dbi_core)
  add_test(NAME recipe_and_record_invariants COMMAND dbi_recipe_tests)
  add_executable(dbi_runtime_tests tests/native/runtime_tests.cpp)
  target_link_libraries(dbi_runtime_tests PRIVATE dbi_core)
  add_test(NAME instance_runtime_invariants COMMAND dbi_runtime_tests)

  add_executable(dbi_verify_tests tests/native/verify_tests.cpp)
  target_link_libraries(dbi_verify_tests PRIVATE dbi_core)
  add_test(NAME layer_verification_reporting COMMAND dbi_verify_tests)

  add_executable(dbi_guest_control_tests tests/native/guest_control_tests.cpp)
  target_link_libraries(dbi_guest_control_tests PRIVATE dbi_core)
  target_include_directories(dbi_guest_control_tests PRIVATE src)
  add_test(NAME guest_control_secret_filter COMMAND dbi_guest_control_tests)

  add_executable(dbi_orchestrator_tests tests/native/orchestrator_tests.cpp)
  target_link_libraries(dbi_orchestrator_tests PRIVATE dbi_core)
  add_test(NAME orchestrator_policy_invariants COMMAND dbi_orchestrator_tests)
  add_executable(dbi_workspace_tests tests/native/workspace_tests.cpp)
  add_executable(dbi_broker_launch_tests tests/native/broker_launch_tests.cpp)
  target_link_libraries(dbi_broker_launch_tests PRIVATE dbi_core)
  add_test(NAME broker_launch_context_contract COMMAND dbi_broker_launch_tests)
  set_tests_properties(broker_launch_context_contract PROPERTIES TIMEOUT 30)
  target_link_libraries(dbi_workspace_tests PRIVATE dbi_core)
  # GuestControl's header-only command parser: the broker's argument mapping is checked against it.
  target_include_directories(dbi_workspace_tests PRIVATE src)
  add_test(NAME owned_workspace_and_real_ipc COMMAND dbi_workspace_tests)
  set_tests_properties(owned_workspace_and_real_ipc PROPERTIES TIMEOUT 45)
  add_executable(dbi_workspace_share_tests tests/native/workspace_share_tests.cpp)
  target_link_libraries(dbi_workspace_share_tests PRIVATE dbi_core)
  add_test(NAME workspace_folder_sharing_policy COMMAND dbi_workspace_share_tests)
  set_tests_properties(workspace_folder_sharing_policy PROPERTIES TIMEOUT 30)
  add_executable(dbi_view_protocol_tests tests/native/view_protocol_tests.cpp)
  target_include_directories(dbi_view_protocol_tests PRIVATE src)
  target_compile_features(dbi_view_protocol_tests PRIVATE cxx_std_20)
  target_compile_definitions(dbi_view_protocol_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(dbi_view_protocol_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  add_test(NAME live_view_protocol_validation COMMAND dbi_view_protocol_tests)
  add_executable(dbi_egress_policy_tests tests/native/egress_policy_tests.cpp)
  target_include_directories(dbi_egress_policy_tests PRIVATE src)
  target_compile_features(dbi_egress_policy_tests PRIVATE cxx_std_20)
  target_compile_definitions(dbi_egress_policy_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(dbi_egress_policy_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  add_test(NAME egress_policy_rules COMMAND dbi_egress_policy_tests)
  add_executable(dbi_egress_proxy_tests tests/native/egress_proxy_tests.cpp)
  target_link_libraries(dbi_egress_proxy_tests PRIVATE dbi_core)
  add_test(NAME egress_proxy_loopback COMMAND dbi_egress_proxy_tests)
  add_executable(dbi_workspace_network_tests tests/native/workspace_network_tests.cpp)
  target_link_libraries(dbi_workspace_network_tests PRIVATE dbi_core)
  target_include_directories(dbi_workspace_network_tests PRIVATE src)
  add_test(NAME workspace_network_and_mounts COMMAND dbi_workspace_network_tests)
  set_tests_properties(workspace_network_and_mounts PROPERTIES TIMEOUT 60)
  # The guest agent's share-mount rules and link ownership check (header-only; links only under the build tree).
  add_executable(dbi_share_mount_tests tests/native/share_mount_tests.cpp)
  target_include_directories(dbi_share_mount_tests PRIVATE src/guest)
  target_include_directories(dbi_share_mount_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_share_mount_tests PRIVATE dbi_guest_common shell32 ole32)
  add_test(NAME guest_share_mount_rules COMMAND dbi_share_mount_tests)
  # 77: this shell cannot create symbolic links, so the link checks did not run (reported as skipped, not passed).
  set_tests_properties(guest_share_mount_rules PROPERTIES SKIP_RETURN_CODE 77)
  # The guest agent's program start (run): bounded reply, pending, one at a time, the last start (a fake start; header-only).
  add_executable(dbi_agent_run_start_tests tests/native/agent_run_start_tests.cpp)
  target_include_directories(dbi_agent_run_start_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_run_start_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_run_start_tests PRIVATE dbi_guest_common)
  add_test(NAME guest_run_start_rules COMMAND dbi_agent_run_start_tests)
  set_tests_properties(guest_run_start_rules PROPERTIES TIMEOUT 60)
  # The guest agent's jobs (exec with output and exit code, copy through a share): this PC's own cmd.exe and a folder
  # under %TEMP% (header-only).
  add_executable(dbi_agent_jobs_tests tests/native/agent_jobs_tests.cpp)
  target_include_directories(dbi_agent_jobs_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_jobs_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_jobs_tests PRIVATE dbi_guest_common)
  add_test(NAME guest_jobs_exec_and_copy COMMAND dbi_agent_jobs_tests)
  set_tests_properties(guest_jobs_exec_and_copy PROPERTIES TIMEOUT 120)
  # The guest agent's console_logoff decision (the desktop handed to another VM; header-only, end() never called).
  add_executable(dbi_agent_console_logoff_tests tests/native/agent_console_logoff_tests.cpp)
  target_include_directories(dbi_agent_console_logoff_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_console_logoff_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_console_logoff_tests PRIVATE dbi_guest_common wtsapi32 netapi32 advapi32)
  add_test(NAME guest_console_logoff_rules COMMAND dbi_agent_console_logoff_tests)
  # The guest agent's own console logon (D-20261105-03 (b)): the decisions only (log_on() changes HKLM, the LSA
  # secret and the account; never run on a host).
  add_executable(dbi_agent_console_logon_tests tests/native/agent_console_logon_tests.cpp)
  target_include_directories(dbi_agent_console_logon_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_console_logon_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_console_logon_tests PRIVATE dbi_guest_common wtsapi32 netapi32 advapi32)
  add_test(NAME guest_console_logon_rules COMMAND dbi_agent_console_logon_tests)
  # The guest agent's first-logon preparation: the family match only (prepare() changes HKLM; never run on a host).
  add_executable(dbi_agent_first_logon_tests tests/native/agent_first_logon_tests.cpp)
  target_include_directories(dbi_agent_first_logon_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_first_logon_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_first_logon_tests PRIVATE dbi_guest_common advapi32)
  add_test(NAME guest_first_logon_families COMMAND dbi_agent_first_logon_tests)
  # The guest agent's container restore signal: the decision, the order of the changes against fakes, the publish
  # arguments and the stamp read with fake ntdll calls, and registry reads on this host (release() changes HKLM and a
  # machine-wide WNF state; never run on a host).
  add_executable(dbi_agent_restore_signal_tests tests/native/agent_restore_signal_tests.cpp)
  target_include_directories(dbi_agent_restore_signal_tests PRIVATE src/guest)
  target_include_directories(dbi_agent_restore_signal_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_agent_restore_signal_tests PRIVATE dbi_guest_common advapi32)
  add_test(NAME guest_restore_signal_rules COMMAND dbi_agent_restore_signal_tests)
  # The launcher's offline checks: functions taken from scripts/dbi-workspace.ps1's AST, with the agent, dbictl and
  # the clock mocked (no VM). -ExecutionPolicy Bypass applies to that powershell process only. Their files go
  # under the build's test-output folder.
  foreach(launcher_test broker-launch-failure-offline-tests launcher-offline-tests launcher-network-offline-tests launcher-mount-offline-tests launcher-cli-offline-tests
                          launcher-run-offline-tests launcher-prepare-offline-tests
                          launcher-update-offline-tests uefn-offline-tests)
    add_test(NAME ${launcher_test} COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass
             -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher/${launcher_test}.ps1")
    set_tests_properties(${launcher_test} PROPERTIES TIMEOUT 180
                         ENVIRONMENT "DBI_TEST_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/test-output")
  endforeach()
  add_executable(dbi_view_stream_tests tests/native/view_stream_tests.cpp)
  target_include_directories(dbi_view_stream_tests PRIVATE src)
  target_include_directories(dbi_view_stream_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_view_stream_tests PRIVATE dbi_guest_common user32 gdi32 advapi32 ws2_32 dwmapi)
  add_test(NAME live_view_injector_release COMMAND dbi_view_stream_tests)
  # The MCP server (scripts/wintainer-mcp.ps1) with a stand-in for the command line: its protocol answers, the words
  # each tool hands on, and the rule that a path of this PC is used only inside an allowed folder (no VM).
  add_test(NAME launcher-mcp-offline-tests COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass
           -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher/launcher-mcp-offline-tests.ps1")
  set_tests_properties(launcher-mcp-offline-tests PROPERTIES TIMEOUT 180
                       ENVIRONMENT "PSModulePath=$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/Modules")
  add_executable(dbi_hub_model_tests tests/native/hub_model_tests.cpp)
  target_include_directories(dbi_hub_model_tests PRIVATE src)
  target_include_directories(dbi_hub_model_tests SYSTEM PRIVATE "${json_include}")
  target_compile_features(dbi_hub_model_tests PRIVATE cxx_std_20)
  target_compile_definitions(dbi_hub_model_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_compile_options(dbi_hub_model_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  add_test(NAME wintainer_overview_model COMMAND dbi_hub_model_tests)
  add_executable(dbi_display_mode_tests tests/native/display_mode_tests.cpp)
  target_include_directories(dbi_display_mode_tests PRIVATE src/guest/WintainerDisplay)
  target_compile_features(dbi_display_mode_tests PRIVATE cxx_std_20)
  target_compile_options(dbi_display_mode_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  add_test(NAME wintainer_display_modes COMMAND dbi_display_mode_tests)
  if(TARGET WintainerDisplayTool)
    add_executable(dbi_display_package_tests tests/native/display_package_tests.cpp "${CMAKE_BINARY_DIR}/generated/display_package.hpp")
    target_include_directories(dbi_display_package_tests PRIVATE "${CMAKE_BINARY_DIR}/generated")
    target_compile_features(dbi_display_package_tests PRIVATE cxx_std_20)
    target_compile_options(dbi_display_package_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
    add_test(NAME wintainer_display_package COMMAND dbi_display_package_tests "${dbi_display_inf}")
  endif()
  add_executable(dbi_workspace_view_tests tests/native/workspace_view_tests.cpp)
  target_link_libraries(dbi_workspace_view_tests PRIVATE dbi_core ws2_32)
  add_test(NAME workspace_browser_viewer_loopback COMMAND dbi_workspace_view_tests)
  set_tests_properties(workspace_browser_viewer_loopback PROPERTIES TIMEOUT 60)
  add_executable(dbi_cms_lifetime_tests tests/native/cms_lifetime_tests.cpp)
  target_link_libraries(dbi_cms_lifetime_tests PRIVATE dbi_core)
  add_test(NAME cms_owned_lifetime_failures COMMAND dbi_cms_lifetime_tests)

  add_executable(dbi_automation_assets_tests tests/native/automation_assets_tests.cpp)
  target_link_libraries(dbi_automation_assets_tests PRIVATE dbi_core)
  add_test(NAME automation_asset_provenance COMMAND dbi_automation_assets_tests)
  add_test(NAME workspace_agent_requires_explicit_mode COMMAND WorkspaceAgent)
  set_tests_properties(workspace_agent_requires_explicit_mode PROPERTIES WILL_FAIL TRUE)
  add_test(NAME workspace_session_rejects_interactive_mode COMMAND WorkspaceSession --invalid)
  add_executable(dbi_workspace_png_tests tests/native/workspace_png_tests.cpp)
  target_link_libraries(dbi_workspace_png_tests PRIVATE dbi_guest_common ole32 windowscodecs)
  add_test(NAME workspace_png_synthetic_roundtrip COMMAND dbi_workspace_png_tests)
  add_executable(dbi_workspace_diagnostics_tests tests/native/workspace_diagnostics_tests.cpp)
  target_include_directories(dbi_workspace_diagnostics_tests SYSTEM PRIVATE "${json_include}")
  target_link_libraries(dbi_workspace_diagnostics_tests PRIVATE dbi_guest_common user32 advapi32)
  add_test(NAME workspace_desktop_diagnostic_policy COMMAND dbi_workspace_diagnostics_tests)
  add_executable(dbi_workspace_owned_worker_tests tests/native/workspace_owned_worker_tests.cpp)
  target_link_libraries(dbi_workspace_owned_worker_tests PRIVATE dbi_guest_common)
  add_test(NAME workspace_owned_helper_deadlines COMMAND dbi_workspace_owned_worker_tests)
  set_tests_properties(workspace_owned_helper_deadlines PROPERTIES TIMEOUT 30)
  add_executable(dbi_inspection_worker_tests tests/native/inspection_worker_tests.cpp)
  target_link_libraries(dbi_inspection_worker_tests PRIVATE dbi_core)
  add_test(NAME bounded_read_only_query_worker COMMAND dbi_inspection_worker_tests)
  set_tests_properties(bounded_read_only_query_worker PROPERTIES TIMEOUT 30)
  set_tests_properties(workspace_session_rejects_interactive_mode PROPERTIES WILL_FAIL TRUE)
endif()
