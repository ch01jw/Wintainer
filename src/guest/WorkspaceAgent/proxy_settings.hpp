#pragma once
// Points this VM's programs at the guest-local relay (network mode "proxy", D-20261103-05). Machine-wide, because
// programs here run as SYSTEM (started by `run`) as well as the logged-on user. Every step is reported on its
// own; a failed step leaves that kind of program without network (they cannot go anywhere else: no NIC).
//   environment  HTTPS_PROXY / HTTP_PROXY / NO_PROXY in the machine environment and in this agent's own
//                environment, which `run` passes on (curl, git, Python, Node and most CLI tools)
//   winhttp      the WinHTTP default proxy (services and WinHTTP clients)
//   wininet      SYSTEM's own settings through the WinINET API, copied machine-wide (policy ProxySettingsPerUser 0):
//                .NET Framework / Windows PowerShell, WinINET clients
//   edge         the Edge policy ProxySettings (fixed_servers)
#include <Windows.h>
#include <wininet.h>  // winhttp.h cannot be included with it: WinHTTP's one call is loaded below

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace dbi::agent::proxy {

inline LSTATUS set_string(HKEY root, const wchar_t* key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(root, key, name, REG_SZ, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}
inline LSTATUS set_dword(HKEY root, const wchar_t* key, const wchar_t* name, DWORD value) {
    return RegSetKeyValueW(root, key, name, REG_DWORD, &value, sizeof(value));
}

// The proxy address is ASCII ("127.0.0.1:<port>").
inline std::string ascii(const std::wstring& text) {
    std::string out;
    out.reserve(text.size());
    for (wchar_t c : text) out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return out;
}

inline nlohmann::json apply(std::uint16_t port) {
    const std::wstring server = L"127.0.0.1:" + std::to_wstring(port);
    const std::wstring url = L"http://" + server;
    nlohmann::json result;

    // environment
    {
        constexpr wchar_t key[] = LR"(SYSTEM\CurrentControlSet\Control\Session Manager\Environment)";
        LSTATUS status = set_string(HKEY_LOCAL_MACHINE, key, L"HTTPS_PROXY", url);
        if (!status) status = set_string(HKEY_LOCAL_MACHINE, key, L"HTTP_PROXY", url);
        if (!status) status = set_string(HKEY_LOCAL_MACHINE, key, L"NO_PROXY", L"localhost,127.0.0.1");
        const bool own = SetEnvironmentVariableW(L"HTTPS_PROXY", url.c_str()) && SetEnvironmentVariableW(L"HTTP_PROXY", url.c_str()) &&
                         SetEnvironmentVariableW(L"NO_PROXY", L"localhost,127.0.0.1");
        result["environment"] = {{"machine_win32", status}, {"agent_process", own}};
        // Running programs that listen (explorer) reload the environment; never wait on a hung window here.
        try {
            std::thread([] {
                DWORD_PTR ignored = 0;
                SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
                                    SMTO_ABORTIFHUNG, 2000, &ignored);
            }).detach();
        } catch (...) {}
    }
    // winhttp: WinHttpSetDefaultProxyConfiguration with WINHTTP_PROXY_INFO {DWORD access type, LPWSTR proxy,
    // LPWSTR bypass} and WINHTTP_ACCESS_TYPE_NAMED_PROXY (3), as winhttp.h declares them.
    {
        struct ProxyInfo { DWORD access_type; LPWSTR proxy; LPWSTR bypass; };
        using SetDefault = BOOL(WINAPI*)(ProxyInfo*);
        DWORD error = ERROR_PROC_NOT_FOUND;
        if (HMODULE winhttp = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            if (auto set = reinterpret_cast<SetDefault>(GetProcAddress(winhttp, "WinHttpSetDefaultProxyConfiguration"))) {
                std::wstring proxy = server, bypass = L"<local>";
                ProxyInfo info{3, proxy.data(), bypass.data()};
                error = set(&info) ? 0UL : GetLastError();
            }
        } else {
            error = GetLastError();
        }
        result["winhttp"] = {{"win32", error}};
    }
    // wininet: the plain registry values alone were not read by .NET Framework (L1 2026-11-03: Invoke-WebRequest
    // without -Proxy resolved the name itself). The per-connection settings go through the WinINET API, which
    // stores them the way WinINET reads them (this process is SYSTEM: its settings), then the same binary
    // settings are copied to the machine-wide place the per-machine policy points every user at.
    {
        constexpr wchar_t policy[] = LR"(SOFTWARE\Policies\Microsoft\Windows\CurrentVersion\Internet Settings)";
        constexpr wchar_t settings[] = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\Internet Settings)";
        LSTATUS machine = set_dword(HKEY_LOCAL_MACHINE, policy, L"ProxySettingsPerUser", 0);
        if (!machine) machine = set_dword(HKEY_LOCAL_MACHINE, settings, L"ProxyEnable", 1);
        if (!machine) machine = set_string(HKEY_LOCAL_MACHINE, settings, L"ProxyServer", server);
        if (!machine) machine = set_string(HKEY_LOCAL_MACHINE, settings, L"ProxyOverride", L"<local>");
        std::wstring proxy = server, bypass = L"<local>";
        INTERNET_PER_CONN_OPTIONW options[3]{};
        options[0].dwOption = INTERNET_PER_CONN_FLAGS;
        options[0].Value.dwValue = PROXY_TYPE_DIRECT | PROXY_TYPE_PROXY;
        options[1].dwOption = INTERNET_PER_CONN_PROXY_SERVER;
        options[1].Value.pszValue = proxy.data();
        options[2].dwOption = INTERNET_PER_CONN_PROXY_BYPASS;
        options[2].Value.pszValue = bypass.data();
        INTERNET_PER_CONN_OPTION_LISTW list{};
        list.dwSize = sizeof(list);
        list.pszConnection = nullptr;  // the LAN settings
        list.dwOptionCount = 3;
        list.pOptions = options;
        const DWORD api = InternetSetOptionW(nullptr, INTERNET_OPTION_PER_CONNECTION_OPTION, &list, sizeof(list)) ? 0UL : GetLastError();
        InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
        InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
        // What WinINET now applies (read back, not inferred from the return values).
        std::string applied_server;
        DWORD applied_flags = 0;
        {
            INTERNET_PER_CONN_OPTIONW query[2]{};
            query[0].dwOption = INTERNET_PER_CONN_FLAGS;
            query[1].dwOption = INTERNET_PER_CONN_PROXY_SERVER;
            INTERNET_PER_CONN_OPTION_LISTW asked{};
            asked.dwSize = sizeof(asked);
            asked.dwOptionCount = 2;
            asked.pOptions = query;
            DWORD size = sizeof(asked);
            if (InternetQueryOptionW(nullptr, INTERNET_OPTION_PER_CONNECTION_OPTION, &asked, &size)) {
                applied_flags = query[0].Value.dwValue;
                if (query[1].Value.pszValue) {
                    for (const wchar_t* c = query[1].Value.pszValue; *c && applied_server.size() < 256; ++c)
                        applied_server.push_back(*c < 0x80 ? static_cast<char>(*c) : '?');
                    GlobalFree(query[1].Value.pszValue);
                }
            }
        }
        // The binary settings, machine-wide (and so for the person's apps too): copied from SYSTEM's own only when
        // those name this proxy, so a stale value never overwrites a fresh one; then checked where they landed.
        constexpr wchar_t connections[] = LR"(Software\Microsoft\Windows\CurrentVersion\Internet Settings\Connections)";
        const std::string needle = ascii(server);  // "127.0.0.1:<port>"
        auto read_blob = [&](HKEY root, std::vector<BYTE>& blob) {
            blob.assign(4096, 0);
            DWORD size = static_cast<DWORD>(blob.size());
            if (RegGetValueW(root, connections, L"DefaultConnectionSettings", RRF_RT_REG_BINARY, nullptr, blob.data(), &size) != ERROR_SUCCESS) {
                blob.clear();
                return false;
            }
            blob.resize(size);
            return true;
        };
        auto names_proxy = [&](const std::vector<BYTE>& blob) {
            return std::search(blob.begin(), blob.end(), needle.begin(), needle.end()) != blob.end();
        };
        std::vector<BYTE> user_blob, machine_blob;
        const bool user_has = read_blob(HKEY_CURRENT_USER, user_blob) && names_proxy(user_blob);
        LSTATUS copied = ERROR_SUCCESS;
        if (user_has)
            copied = RegSetKeyValueW(HKEY_LOCAL_MACHINE, connections, L"DefaultConnectionSettings", REG_BINARY, user_blob.data(),
                                     static_cast<DWORD>(user_blob.size()));
        const bool machine_has = read_blob(HKEY_LOCAL_MACHINE, machine_blob) && names_proxy(machine_blob);
        result["wininet"] = {{"machine_win32", machine}, {"api_win32", api}, {"applied_server", applied_server}, {"applied_flags", applied_flags},
                             {"system_settings_name_proxy", user_has}, {"machine_copy_win32", copied}, {"machine_settings_name_proxy", machine_has}};
    }
    // edge
    {
        const std::wstring value = L"{\"ProxyMode\":\"fixed_servers\",\"ProxyServer\":\"" + server + L"\",\"ProxyBypassList\":\"<local>\"}";
        result["edge"] = {{"win32", set_string(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Policies\Microsoft\Edge)", L"ProxySettings", value)}};
    }
    // Which kinds of programs are left without the proxy (a step that failed).
    nlohmann::json failed = nlohmann::json::array();
    if (result["environment"]["machine_win32"] != 0 || result["environment"]["agent_process"] != true) failed.push_back("environment");
    if (result["winhttp"]["win32"] != 0) failed.push_back("winhttp");
    if (result["wininet"]["machine_win32"] != 0 || result["wininet"]["api_win32"] != 0 ||
        result["wininet"]["applied_server"] != ascii(server))
        failed.push_back("wininet");
    if (result["wininet"]["machine_settings_name_proxy"] != true) failed.push_back("wininet_machine");
    if (result["edge"]["win32"] != 0) failed.push_back("edge");
    result["failed"] = failed;
    result["complete"] = failed.empty();
    return result;
}

}  // namespace dbi::agent::proxy
