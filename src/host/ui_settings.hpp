#pragma once
// The settings of Wintainer's windows (Wintainer.exe, DbiView.exe): language (Korean or English) and theme (light
// or dark). No window, file or registry access here; unit-tested in tests/native/hub_model_tests.cpp.
//
// Each one, first match wins:
//   1. The environment: WINTAINER_LANG=ko|en, WINTAINER_THEME=light|dark. One shell's choice; the overview also
//      sets them for the programs it starts (dbictl -> DbiView, the launcher), so a VM window looks and
//      speaks like the overview.
//   2. <root>.launcher\settings.json: {"language": "ko"|"en"|"auto", "theme": "light"|"dark"|"auto"}, written
//      by `wintainer config language` and the overview's 설정 menu. "auto", another value or no file: next.
//   3. Windows: the display language (Korean -> ko, anything else -> en) and the app mode (light or dark).
#include <nlohmann/json.hpp>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace dbi::ui {
enum class Language { ko, en };

// The form every value is compared in, here and in the launcher: surrounding spaces and tabs off, ASCII lower case
// (" EN " -> "en").
inline std::string lowercase_ascii(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    std::string lower;
    for (const char c : text) lower += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    return lower;
}
// "ko"/"en" in any letter case; anything else (including "auto" and "") means no choice.
inline std::optional<Language> parse_language(std::string_view text) {
    const auto lower = lowercase_ascii(text);
    if (lower == "ko") return Language::ko;
    if (lower == "en") return Language::en;
    return std::nullopt;
}
inline std::optional<Language> parse_language(std::wstring_view text) {
    std::string ascii;
    for (const wchar_t c : text) {
        if (c > 0x7F) return std::nullopt;
        ascii += static_cast<char>(c);
    }
    return parse_language(std::string_view(ascii));
}
inline const char* language_code(Language language) { return language == Language::en ? "en" : "ko"; }
// "light"/"dark" in any letter case -> dark or not; anything else means no choice.
inline std::optional<bool> parse_dark(std::string_view text) {
    const auto lower = lowercase_ascii(text);
    if (lower == "dark") return true;
    if (lower == "light") return false;
    return std::nullopt;
}

// One choice in settings.json: the value of `key` in lower case when it is one of `allowed`, else "auto" (also for
// a missing, unreadable or odd file).
inline std::string read_choice(const std::string& text, const char* key, std::initializer_list<std::string_view> allowed) {
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object() || !json.contains(key) || !json[key].is_string()) return "auto";
    const auto value = lowercase_ascii(json[key].get<std::string>());
    for (const auto option : allowed)
        if (value == option) return value;
    return "auto";
}
// settings.json with `key` set to `value` ("auto" when it is not one of `allowed`); every other field of the
// existing text is kept. Empty when the existing text is not a JSON object (it is then left alone).
inline std::string with_choice(const std::string& existing, const char* key, const std::string& value,
                               std::initializer_list<std::string_view> allowed) {
    auto json = existing.empty() ? nlohmann::json::object() : nlohmann::json::parse(existing, nullptr, false);
    if (!json.is_object()) return {};
    std::string chosen = "auto";
    const auto lower = lowercase_ascii(value);
    for (const auto option : allowed)
        if (lower == option) chosen = lower;
    json[key] = chosen;
    return json.dump(2) + "\n";
}
inline std::string language_setting(const std::string& text) { return read_choice(text, "language", {"ko", "en"}); }
inline std::string theme_setting(const std::string& text) { return read_choice(text, "theme", {"light", "dark"}); }
inline std::string with_language(const std::string& existing, const std::string& value) {
    return with_choice(existing, "language", value, {"ko", "en"});
}
inline std::string with_theme(const std::string& existing, const std::string& value) {
    return with_choice(existing, "theme", value, {"light", "dark"});
}

inline Language resolve_language(std::optional<Language> environment, const std::string& setting, bool windows_korean) {
    if (environment) return *environment;
    if (const auto chosen = parse_language(setting)) return *chosen;
    return windows_korean ? Language::ko : Language::en;
}
inline bool resolve_dark(std::optional<bool> environment, const std::string& setting, bool windows_dark) {
    if (environment) return *environment;
    if (const auto chosen = parse_dark(setting)) return *chosen;
    return windows_dark;
}

// The text in the current language. Both are written next to each other where the text is used.
template <class Text> Text pick(Language language, Text ko, Text en) { return language == Language::en ? en : ko; }
}  // namespace dbi::ui
