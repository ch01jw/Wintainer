#pragma once
#include "common/platform.hpp"
#include "image/build_record.hpp"

// The append-only operation journal.
//
// architecture.md asks for two records with different jobs: an ImageRecord, which is the current
// truth about one image and is rewritten as a build proceeds, and an OperationRecord, which is a
// line in a journal that is never rewritten. They fail differently on purpose.
//
// The ImageRecord is replaced atomically (replace_image_record), so a reader sees the previous
// version or the new one. But it is one document: everything it says about a build is lost together
// if the build dies before it is first written at all. That is not hypothetical - the metadata step
// is the first thing that writes one, and a process killed before that leaves nothing behind.
//
// The journal closes that window. architecture.md: "자원을 만들기 전에 의도와 예정 ID를 기록하고, 만든
// 직후 실제 반환값을 기록한다." An intent line goes down BEFORE anything is created, so a crash at
// any later point still leaves a claim on the machine.
//
// Appending keeps an earlier line safe from a later failure - at worst the last line is short, and
// reading tolerates that - but that holds for ONE writer. architecture.md puts the whole product
// behind a single recording broker, and the journal lives at <work>\operations.jsonl, so two builds
// sharing a --work directory would be two writers. We open with FILE_APPEND_DATA so the OS does the
// positioning rather than a seek-then-write that a second writer could race.
namespace dbi::image {

struct OperationRecord {
    std::string operation_id;        // ours, a fresh GUID per operation
    std::string kind;                // "image_build" for now
    std::string phase;               // "intent" before anything is created, "outcome" after
    std::string started_at;
    std::string finished_at;         // empty on the intent line
    std::string image_id;            // what the operation is about; the planned id on the intent line
    std::string layer_id;            // empty on the intent line - the service has not assigned it yet
    std::string result;              // HRESULT text, empty on the intent line
    std::string failed_step;         // empty when nothing failed
    std::string outcome;             // the ImageRecord outcome, empty on the intent line
    std::vector<OwnedResource> created;
    Json before = Json::object();    // state we observed before acting
    Json after = Json::object();
};

Json to_json(const OperationRecord& record);
OperationRecord operation_from_json(const Json& document);

// Appends one line and flushes it to the volume (FlushFileBuffers) before returning, so the line
// is durable before the caller does the thing the line is about.
//
// The first version called std::ofstream::flush(), which only pushes the CRT buffer into the OS -
// a review pointed out that this made the journal LESS durable than the ImageRecord it exists to
// backstop, since that one is replaced with MOVEFILE_WRITE_THROUGH.
void append_operation(const fs::path& journal, const OperationRecord& record);

// Every line that parses. A short or unparseable final line is reported in `skipped` rather than
// throwing: a journal is read precisely when something went wrong, and the lines before the damage
// are the ones worth having.
struct JournalRead {
    std::vector<OperationRecord> entries;
    unsigned skipped = 0;
    // The read stopped on an I/O error rather than at the end. Without this a damaged journal
    // reads as a clean, shorter one.
    bool truncated = false;
};
JournalRead read_operations(const fs::path& journal);
}
