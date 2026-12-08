#pragma once
#include "common/platform.hpp"
#include "image/recipe.hpp"

// The work log and the ownership record for one image build.
//
// Why it exists: a build creates resources in the machine's container store - a layer, a persisted
// storage, a child storage, a snapshot - and the service's own registry does not say which of them
// came from us. Without a record of our own, cleaning up means guessing, and guessing wrong means
// deleting something the machine needs (AGENTS.md rule 3). So every resource the build learns about is
// written down as we learn it, before the step that might fail.
//
// Observed shape of what a build produces (26200.9457): layer -> persisted storage (ParentType 2) ->
// child storage (ParentType 1) -> snapshot. Our records mirror that.
namespace dbi::image {

enum class ResourceKind { Layer, Storage, Snapshot, Directory, File };

std::string_view resource_kind_name(ResourceKind kind);

struct OwnedResource {
    ResourceKind kind = ResourceKind::Layer;
    std::string id;     // the GUID the service assigned, lowercase
    std::string path;   // where it lives, when it has a place on disk
    std::string noted_at;
};

// One attempted step. `result` is the HRESULT as 0x........, empty while the step is still running:
// an entry is written before the call so a build that takes the process down still names the step.
struct OperationEntry {
    std::string step;
    std::string started_at;
    std::string finished_at;
    std::string result;
    Json detail = Json::object();
};

struct ImageRecord {
    std::string image_id;        // ours, not the service's: it names this build
    std::string layer_id;        // what the service assigned, once we know it
    std::string storage_id;
    std::string host_build;      // 26200.9457
    std::string host_edition;    // Professional
    std::string recipe_component;
    std::string recipe_version;
    std::vector<std::string> packages;
    std::string started_at;
    std::string finished_at;
    std::string outcome = "incomplete";
    // The host as it was when the build started and when it finished. A build is only as good as the
    // host it copied from, so a host that changed under it - an update landing mid-build, a different
    // servicing stack - is something the record has to be able to show.
    Json host_before = Json::object();
    Json host_after = Json::object();
    std::vector<OwnedResource> owns;
    std::vector<OperationEntry> log;
};

// The few things about the host a build depends on: the OS identity, and the identity of every file
// the build reads from the recipe and the servicing stack. Cheap enough to take twice.
Json host_fingerprint(const fs::path& recipe_directory, const fs::path& servicing_stack,
                      std::string_view build, std::string_view edition);

// What differs between two fingerprints, empty when nothing does.
std::vector<std::string> fingerprint_differences(const Json& before, const Json& after);

// Records a resource once. Recording the same id twice is a caller mistake worth catching: it means
// two steps believe they created the same thing.
void note_owned(std::vector<OwnedResource>& owns, ResourceKind kind, std::string id, std::string path);
void note_owned(ImageRecord& record, ResourceKind kind, std::string id, std::string path);

// Claims a resource unless it is already claimed; returns true when it was added.
//
// The same storage is now learned twice on a successful build - once from the registry right after
// CmsServicingCreateLayer, and again when the post-persist sweep reads the registry properly. The
// strict note_owned threw on the second, which turned a finished build into a failure at the very
// last step. Recording the same id twice is still a bug everywhere else, so this is a separate,
// explicitly-named call rather than making note_owned lenient.
bool note_owned_once(ImageRecord& record, ResourceKind kind, std::string id, std::string path);

// Opens a step (written before the call) and closes it (written after). The index returned by begin
// is what end takes, so an interleaved pair cannot silently attach a result to the wrong step.
size_t begin_step(std::vector<OperationEntry>& log, std::string step, Json detail = Json::object());
void end_step(std::vector<OperationEntry>& log, size_t index, std::string_view result, Json detail = Json::object());
size_t begin_step(ImageRecord& record, std::string step, Json detail = Json::object());
void end_step(ImageRecord& record, size_t index, std::string_view result, Json detail = Json::object());

// The same two lists, as JSON and back. The runtime's instance record keeps its own work log in the
// same shape, so the reader of either file learns one format rather than two.
Json owns_to_json(const std::vector<OwnedResource>& owns);
Json log_to_json(const std::vector<OperationEntry>& log);
std::vector<OwnedResource> owns_from_json(const Json& document);
std::vector<OperationEntry> log_from_json(const Json& document);

Json to_json(const ImageRecord& record);
ImageRecord from_json(const Json& document);

// Writes the record to a new file. An existing file is never overwritten - a build that would clobber
// an earlier record is a build whose image id collided, and that is worth failing on.
void write_image_record(const fs::path& path, const ImageRecord& record);

// Rewrites an existing record in one step. Use this for the repeated saves a build makes:
// write_image_record refuses to overwrite, and remove-then-write loses the record if the
// process dies in between - and the record is what names the resources we own.
void replace_image_record(const fs::path& path, const ImageRecord& record);

// The resources a record claims that a later reconciliation must account for. A resource we own but
// cannot find, or find but do not own, is the NeedsReconcile case rather than something to delete.
std::vector<OwnedResource> resources_to_reconcile(const ImageRecord& record);
}
