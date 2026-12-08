#pragma once
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dbi {
using Json = nlohmann::json;
namespace fs = std::filesystem;
inline constexpr const char* tool_version = "0.2.0";

class Error : public std::runtime_error {
public:
    Error(std::string code, std::string message) : std::runtime_error(std::move(message)), code_(std::move(code)) {}
    const std::string& code() const { return code_; }
private:
    std::string code_;
};

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    // Movable, because a handle is often produced by a helper and chosen between: without this a
    // caller has to hold the raw HANDLE across the choice, which is where leaks come from.
    Handle(Handle&& other) noexcept : value_(other.value_) { other.value_ = nullptr; }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
            value_ = other.value_;
            other.value_ = nullptr;
        }
        return *this;
    }
    HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE value_;
};

std::string utf8(std::wstring_view value);
// At most `limit` bytes of UTF-8 text, cut at a character boundary: text cut inside a character does not
// serialize, and the record that carries it could then not be written.
std::string utf8_prefix(std::string text, size_t limit);
std::wstring wide(std::string_view value);
std::string path_utf8(const fs::path& value);
std::string utc_now();
std::string hex_code(unsigned long value);
Json win_error(std::string_view operation, DWORD code);
std::string sha256(std::string_view bytes);
Json file_identity(const fs::path& path);
Json parse_json(std::string_view bytes);
Json read_json(const fs::path& path);
void write_new_json(const fs::path& path, const Json& value);
fs::path executable_directory();
}
