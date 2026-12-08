#pragma once
#include <Windows.h>
#include <string>
#include <stdexcept>

namespace dbi::guest::workspace {
class Handle {
    HANDLE value_{};
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
};
inline bool enabled_image() {
    DWORD version{}, bytes = sizeof(version);
    return RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\DBI\WorkspaceRuntime)", L"ProtocolVersion",
                        RRF_RT_REG_DWORD, nullptr, &version, &bytes) == ERROR_SUCCESS && version == 1;
}
inline std::wstring sibling(const wchar_t* name) {
    wchar_t executable[32768]{};
    const DWORD count = GetModuleFileNameW(nullptr, executable, 32768);
    if (!count || count == 32768) throw std::runtime_error("executable_path");
    std::wstring path(executable, count);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) throw std::runtime_error("executable_directory");
    return path.substr(0, slash + 1) + name;
}
inline std::wstring wide(const std::string& text) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
    if (!count && !text.empty()) throw std::runtime_error("invalid_utf8");
    std::wstring result(static_cast<size_t>(count), L'\0');
    if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                   static_cast<int>(text.size()), result.data(), count);
    return result;
}
inline std::string utf8(const std::wstring& text) {
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!count && !text.empty()) throw std::runtime_error("invalid_utf16");
    std::string result(static_cast<size_t>(count), '\0');
    if (count) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                  static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
    return result;
}
}
