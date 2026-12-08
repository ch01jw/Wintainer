#pragma once
// One-time viewer account for the WindowsSandboxClient viewer (I-45). The guest
// owns this account: WorkspaceAgent creates it on demand, gives it a fresh random
// password for every viewer_credential request and hands that password to the host
// over the control channel; nothing is written to disk on either side. Pure parts
// (name, password alphabet, shaping) live here so they can be tested on the host.
#include <cstddef>
#include <string>

namespace dbi::guest::workspace::viewer_credential {
// Local account name. Fixed so the host can refer to it; its password is not.
constexpr const wchar_t* account = L"DbiViewer";
// The console account the image's answer file creates, as in Windows Sandbox. A viewer
// that signs in with it gets its own logged-on session (the instance's console session
// has no user, I-96); WorkspaceSession then moves the automation agent into that session,
// so window and AI share one desktop (D-20261029-01). The agent re-keys it like DbiViewer
// but never creates it.
constexpr const wchar_t* console_account = L"WDAGUtilityAccount";
// Marker WorkspaceAgent sets before it re-keys the console account for a viewer; from then
// on WorkspaceSession's one-time rotation leaves that password to the viewer steps.
constexpr const wchar_t* console_issued_key = LR"(SOFTWARE\DBI\WorkspaceRuntime\ThisBoot)";
constexpr const wchar_t* console_issued_value = L"ConsoleViewerIssued";
constexpr const wchar_t* logon_group = L"Remote Desktop Users";  // SeRemoteInteractiveLogonRight (I-45: without it 0xC000015B)
// Random part length in characters, from the alphabet below (one byte each).
constexpr size_t random_length = 24;
// 64 symbols, none of them XML-special (the password travels inside the viewer's
// XML fragment) or shell-special, and no visually ambiguous pairs are excluded on
// purpose: the password is machine-handled only.
constexpr const wchar_t* alphabet = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._";
// Fixed suffix satisfies the default complexity classes regardless of the random part.
constexpr const wchar_t* suffix = L"!Aa1";

// Maps `random_length` random bytes to a password. Each byte selects one alphabet
// symbol (64 entries: an even mapping with no modulo bias).
inline std::wstring shape(const unsigned char* bytes, size_t count) {
    std::wstring password;
    if (!bytes || count < random_length) return password;
    password.reserve(random_length + 4);
    for (size_t i = 0; i < random_length; ++i) password += alphabet[bytes[i] & 63];
    password += suffix;
    return password;
}

// True for a password this header produced: right length, alphabet plus suffix.
inline bool well_formed(const std::wstring& password) {
    const std::wstring tail = suffix;
    if (password.size() != random_length + tail.size()) return false;
    if (password.compare(random_length, tail.size(), tail) != 0) return false;
    const std::wstring symbols = alphabet;
    for (size_t i = 0; i < random_length; ++i)
        if (symbols.find(password[i]) == std::wstring::npos) return false;
    return true;
}
}
