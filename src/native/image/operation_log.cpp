#include "image/operation_log.hpp"

#include <fstream>

namespace dbi::image {

Json to_json(const OperationRecord& record) {
    return Json{{"kind", "dbi.operation"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"operation_id", record.operation_id},
                {"operation", record.kind},
                {"phase", record.phase},
                {"started_at", record.started_at},
                {"finished_at", record.finished_at},
                {"image_id", record.image_id},
                {"layer_id", record.layer_id},
                {"result", record.result},
                {"failed_step", record.failed_step},
                {"outcome", record.outcome},
                {"created", owns_to_json(record.created)},
                {"before", record.before},
                {"after", record.after}};
}

OperationRecord operation_from_json(const Json& document) {
    if (!document.is_object() || document.value("kind", std::string()) != "dbi.operation") {
        throw Error("operation_record_wrong_kind", "not a dbi.operation document");
    }
    OperationRecord record;
    record.operation_id = document.value("operation_id", std::string());
    record.kind = document.value("operation", std::string());
    record.phase = document.value("phase", std::string());
    record.started_at = document.value("started_at", std::string());
    record.finished_at = document.value("finished_at", std::string());
    record.image_id = document.value("image_id", std::string());
    record.layer_id = document.value("layer_id", std::string());
    record.result = document.value("result", std::string());
    record.failed_step = document.value("failed_step", std::string());
    record.outcome = document.value("outcome", std::string());
    if (document.contains("created")) record.created = owns_from_json(document.at("created"));
    // Objects only. A line with "before": null parses fine and then throws type_error.306 at the
    // first .value() - in reconcile that happens outside the try that guards parsing, so one odd
    // line would end the whole survey.
    if (document.contains("before") && document.at("before").is_object()) record.before = document.at("before");
    if (document.contains("after") && document.at("after").is_object()) record.after = document.at("after");
    return record;
}

void append_operation(const fs::path& journal, const OperationRecord& record) {
    if (journal.empty()) return;
    if (record.operation_id.empty()) {
        throw Error("operation_record_without_id", "an operation record needs an operation_id");
    }
    if (record.phase != "intent" && record.phase != "outcome") {
        throw Error("operation_record_phase", "phase must be \"intent\" or \"outcome\"");
    }
    std::error_code ec;
    if (journal.has_parent_path()) fs::create_directories(journal.parent_path(), ec);
    // One line, no pretty printing: a half-written line must be the LAST thing in the file, and a
    // multi-line entry would make a partial write look like several damaged ones.
    std::string line = to_json(record).dump();
    line += "\n";
    // FILE_APPEND_DATA, not seek-then-write: the OS positions the write at the end, so a second
    // writer cannot land on top of a line this one already placed. std::ios::app does not give
    // that on MSVC - it seeks - which a review caught under a comment claiming it did.
    Handle file(CreateFileW(journal.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        throw Error("operation_journal_unwritable",
                    "cannot open " + path_utf8(journal) + ": " + hex_code(GetLastError()));
    }
    DWORD written = 0;
    if (!WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr) ||
        written != line.size()) {
        throw Error("operation_journal_write_failed",
                    "could not append to " + path_utf8(journal) + ": " + hex_code(GetLastError()));
    }
    // The point of the journal is surviving a process that stops existing, so push it to the
    // volume rather than leaving it in a cache the dying process owns.
    if (!FlushFileBuffers(file.get())) {
        throw Error("operation_journal_flush_failed",
                    "could not flush " + path_utf8(journal) + ": " + hex_code(GetLastError()));
    }
}

JournalRead read_operations(const fs::path& journal) {
    JournalRead result;
    std::error_code ec;
    if (!fs::is_regular_file(journal, ec)) return result;
    // The same ceiling read_json uses. A file with no newlines would otherwise be pulled into one
    // string by getline.
    const auto size = fs::file_size(journal, ec);
    if (!ec && size > 16ull * 1024 * 1024) {
        throw Error("operation_journal_too_large",
                    path_utf8(journal) + " is larger than 16 MiB");
    }
    std::ifstream in(journal, std::ios::binary);
    if (!in) throw Error("operation_journal_unreadable", "cannot open " + path_utf8(journal));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        try {
            result.entries.push_back(operation_from_json(Json::parse(line)));
        } catch (const std::exception&) {
            // A torn final line is the expected damage, and an earlier line we cannot read is still
            // worth counting rather than hiding. Either way the rest of the journal survives.
            ++result.skipped;
        }
    }
    // A read error partway through would otherwise look like a clean, shorter journal.
    result.truncated = in.bad();
    return result;
}
}
