#pragma once
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string_view>

namespace dbi::guest_control {
// Rebuild from allowed fields rather than masking the original payload. Whitespace,
// escaped keys and additional credential fields can never leak through this report.
inline nlohmann::json prep_summary(std::string_view line) {
    const auto report = nlohmann::json::parse(line);
    if (!report.is_object() || !report.contains("dbi_prep") || report.at("dbi_prep") != true)
        throw std::runtime_error("invalid prep report");
    nlohmann::json safe{{"dbi_prep", true}, {"credential_discarded", true}};
    for (const char* key : {"set_result", "logon_ok", "logon_err"}) {
        if (report.contains(key) && report.at(key).is_number_integer()) safe[key] = report.at(key);
    }
    return safe;
}
}
