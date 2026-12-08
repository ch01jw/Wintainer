#include "common/platform.hpp"
#include <bcrypt.h>
#include <array>
#include <iomanip>
#include <sstream>
#include <limits>

namespace dbi {
namespace {
void check_nt(NTSTATUS result) {
    if (result < 0) throw Error("hash_failed", "CNG SHA-256 failed: " + hex_code(static_cast<ULONG>(result)));
}
class Hasher {
public:
    Hasher() {
        check_nt(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
        try {
            DWORD length = 0, returned = 0;
            check_nt(BCryptGetProperty(algorithm_, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&length), sizeof(length), &returned, 0));
            object_.resize(length);
            check_nt(BCryptCreateHash(algorithm_, &hash_, object_.data(), length, nullptr, 0, 0));
        } catch (...) { BCryptCloseAlgorithmProvider(algorithm_, 0); throw; }
    }
    ~Hasher() { if (hash_) BCryptDestroyHash(hash_); if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0); }
    void add(const unsigned char* data, ULONG length) { check_nt(BCryptHashData(hash_, const_cast<PUCHAR>(data), length, 0)); }
    std::string finish() {
        std::array<unsigned char, 32> digest{};
        check_nt(BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0));
        std::ostringstream out;
        for (auto byte : digest) out << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
        return out.str();
    }
private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    std::vector<unsigned char> object_;
};

std::string file_version(const fs::path& path) {
    DWORD ignored = 0;
    const auto size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size) return {};
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || length < sizeof(*info)) return {};
    return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
        std::to_string(HIWORD(info->dwFileVersionLS)) + "." + std::to_string(LOWORD(info->dwFileVersionLS));
}
}

std::string utf8_prefix(std::string text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t cut = limit;
    // The byte after the cut is a continuation byte: the cut is inside a character, back to its first byte.
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
    return text;
}
std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    if (value.size() > INT_MAX) throw Error("text_too_large", "UTF-16 input too large");
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!length) throw Error("invalid_utf16", "Cannot convert UTF-16");
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
    return result;
}
std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    if (value.size() > INT_MAX) throw Error("text_too_large", "UTF-8 input too large");
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!length) throw Error("invalid_utf8", "Cannot convert UTF-8");
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length);
    return result;
}
std::string path_utf8(const fs::path& value) { return utf8(value.native()); }
std::string utc_now() {
    SYSTEMTIME time{}; GetSystemTime(&time);
    char output[40]{};
    sprintf_s(output, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
    return output;
}
std::string hex_code(unsigned long value) {
    std::ostringstream out; out << "0x" << std::hex << std::setw(8) << std::setfill('0') << value; return out.str();
}
Json win_error(std::string_view operation, DWORD code) {
    return {{"operation", operation}, {"win32", code}, {"code", hex_code(code)}};
}
std::string sha256(std::string_view bytes) {
    Hasher hash;
    size_t offset = 0;
    while (offset < bytes.size()) {
        auto length = static_cast<ULONG>((std::min)(bytes.size() - offset, size_t{1024 * 1024}));
        hash.add(reinterpret_cast<const unsigned char*>(bytes.data() + offset), length); offset += length;
    }
    return hash.finish();
}
Json file_identity(const fs::path& path) {
    Json result = {{"path", path_utf8(path)}, {"status", "unavailable"}};
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) { result["error"] = win_error("CreateFile/read", GetLastError()); return result; }
    BY_HANDLE_FILE_INFORMATION before{}, after{};
    if (!GetFileInformationByHandle(file.get(), &before)) { result["error"] = win_error("GetFileInformationByHandle", GetLastError()); return result; }
    const auto size = (static_cast<uint64_t>(before.nFileSizeHigh) << 32) | before.nFileSizeLow;
    if (size > 128ull * 1024 * 1024) { result["error"] = {{"code", "file_size_limit"}}; return result; }
    Hasher hash;
    std::array<unsigned char, 65536> buffer{};
    DWORD count = 0;
    uint64_t total = 0;
    do {
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) { result["error"] = win_error("ReadFile", GetLastError()); return result; }
        if (count) { hash.add(buffer.data(), count); total += count; }
        if (total > 128ull * 1024 * 1024) { result["error"] = {{"code", "file_size_limit"}}; return result; }
    } while (count);
    if (!GetFileInformationByHandle(file.get(), &after) || total != size ||
        before.nFileSizeHigh != after.nFileSizeHigh || before.nFileSizeLow != after.nFileSizeLow ||
        CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) != 0) {
        result["error"] = {{"code", "file_changed_during_read"}}; return result;
    }
    result["status"] = "ok"; result["bytes"] = size; result["sha256"] = hash.finish();
    result["file_version"] = file_version(path);
    return result;
}
Json parse_json(std::string_view bytes) {
    return Json::parse(bytes, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 64) throw Error("json_depth_limit", "JSON nesting exceeds 64");
        return true;
    });
}
Json read_json(const fs::path& path) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) throw Error("input_open_failed", "Cannot read " + path_utf8(path) + ": " + hex_code(GetLastError()));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < 0 || size.QuadPart > 16 * 1024 * 1024) throw Error("input_size_limit", "JSON input exceeds 16 MiB");
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) || count != bytes.size()) throw Error("input_read_failed", "Incomplete JSON read");
    return parse_json(bytes);
}
void write_new_json(const fs::path& path, const Json& value) {
    // CREATE_NEW prevents overwriting evidence, snapshots, or existing user files.
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) throw Error("output_create_failed", "Cannot create new output " + path_utf8(path) + ": " + hex_code(GetLastError()));
    const auto bytes = value.dump(2, ' ', true) + "\n";
    if (bytes.size() > MAXDWORD) throw Error("output_size_limit", "Output exceeds supported size");
    DWORD written = 0;
    if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size() || !FlushFileBuffers(file.get()))
        throw Error("output_write_failed", "Could not finish writing output");
}
fs::path executable_directory() {
    std::vector<wchar_t> path(32768);
    const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count >= path.size()) throw Error("executable_path_failed", "Cannot locate executable");
    return fs::path(std::wstring(path.data(), count)).parent_path();
}
}
