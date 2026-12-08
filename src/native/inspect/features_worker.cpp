#include "inspect/query_worker.hpp"
#include <wbemidl.h>
#include <wrl/client.h>

namespace dbi::inspection {
namespace {
struct Bstr {
    explicit Bstr(const wchar_t* text) : value(SysAllocString(text)) { if (!value) throw std::bad_alloc(); }
    ~Bstr() { SysFreeString(value); }
    Bstr(const Bstr&) = delete;
    BSTR value;
};
struct Variant {
    VARIANT value{};
    Variant() { VariantInit(&value); }
    ~Variant() { VariantClear(&value); }
};
Json query_direct() {
    using Microsoft::WRL::ComPtr;
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) throw Error("com_init_failed", hex_code(initialized));
    struct Cleanup { ~Cleanup() { CoUninitialize(); } } cleanup;
    auto status = CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
        RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    if (FAILED(status) && status != RPC_E_TOO_LATE) throw Error("com_security_failed", hex_code(status));
    ComPtr<IWbemLocator> locator;
    status = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(locator.GetAddressOf()));
    if (FAILED(status)) throw Error("wmi_locator_failed", hex_code(status));
    ComPtr<IWbemServices> services;
    Bstr ns(L"ROOT\\CIMV2");
    status = locator->ConnectServer(ns.value, nullptr, nullptr, nullptr, WBEM_FLAG_CONNECT_USE_MAX_WAIT,
        nullptr, nullptr, &services);
    if (FAILED(status)) throw Error("wmi_connect_failed", hex_code(status));
    status = CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
        RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    if (FAILED(status)) throw Error("wmi_proxy_failed", hex_code(status));
    Bstr language(L"WQL"), query(L"SELECT Name, InstallState FROM Win32_OptionalFeature WHERE "
        L"Name='Containers-DisposableClientVM' OR Name='Containers' OR "
        L"Name='Microsoft-Hyper-V-Hypervisor' OR Name='VirtualMachinePlatform'");
    ComPtr<IEnumWbemClassObject> rows;
    status = services->ExecQuery(language.value, query.value, WBEM_FLAG_FORWARD_ONLY |
        WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &rows);
    if (FAILED(status)) throw Error("wmi_query_failed", hex_code(status));
    Json records = Json::array();
    for (unsigned i = 0; i < 5; ++i) {
        ComPtr<IWbemClassObject> row;
        ULONG returned{};
        status = rows->Next(10000, 1, &row, &returned);
        if (status == WBEM_S_FALSE && returned == 0)
            return {{"status", "ok"}, {"records", records}};
        if ((status != WBEM_S_NO_ERROR && status != WBEM_S_FALSE) ||
            returned != 1 || !row || i == 4)
            throw Error("wmi_next_failed_or_timeout", hex_code(status));
        Variant name, state;
        const auto name_status = row->Get(L"Name", 0, &name.value, nullptr, nullptr);
        const auto state_status = row->Get(L"InstallState", 0, &state.value, nullptr, nullptr);
        if (FAILED(name_status)) throw Error("wmi_property_name_failed", hex_code(name_status));
        if (FAILED(state_status)) throw Error("wmi_property_state_failed", hex_code(state_status));
        if (name.value.vt != VT_BSTR || !name.value.bstrVal ||
            SysStringLen(name.value.bstrVal) > 128 ||
            (state.value.vt != VT_I4 && state.value.vt != VT_UI4))
            throw Error("wmi_property_failed", "Unexpected feature property type or length");
        const auto feature_name = std::wstring_view(name.value.bstrVal, SysStringLen(name.value.bstrVal));
        if (feature_name.find(L'\0') != std::wstring_view::npos)
            throw Error("wmi_property_failed", "Embedded NUL in feature name");
        records.push_back({{"name", utf8(feature_name)},
            {"install_state", state.value.vt == VT_UI4 ? state.value.ulVal : static_cast<DWORD>(state.value.lVal)}});
    }
    throw Error("wmi_enumeration_incomplete", "Feature enumeration did not terminate");
}
}
int feature_worker_main() noexcept {
    try {
        Json value;
        try { value = query_direct(); }
        catch (const Error& error) {
            value = {{"status", "error"}, {"error", {{"code", error.code()}, {"message", error.what()}}}};
        } catch (...) {
            value = {{"status", "error"}, {"error", {{"code", "wmi_worker_exception"},
                {"message", "Feature query failed"}}}};
        }
        const auto text = value.dump(-1, ' ', true) + "\n";
        if (text.size() > query_output_limit) return 2;
        DWORD written{};
        return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), static_cast<DWORD>(text.size()),
                         &written, nullptr) && written == text.size() ? 0 : 1;
    } catch (...) { return 1; }
}
}
