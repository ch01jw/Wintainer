#pragma once
#include "runtime/image_retire.hpp"
#include <set>

// How many container base layers this PC holds, and whose (2026-11-15, I-180, I-181).
//
// Observed on the user's PC: Windows Update's cumulative-update installer services the container base
// images and gives up when it finds more than one layer ("Only one layer is supported", 0x8000FFFF, five
// times on 2026-11-12..13; it installed once no layer was left). Every image Wintainer prepares sits next to
// the Windows Sandbox base, so it keeps such an update from installing. And a work folder owns its images:
// a caller that used a new work folder for every run prepared 15 layers for one Windows build in ten
// hours, each with its resident CmService template (13.6 GB of memory).
//
// The census is what the launcher shows and what a new preparation is checked against. Read-only: the
// CmService registry, the root's own image records and the host recipe's Metadata.json; it starts no
// servicing (user PC 2026-11-15: no TiWorker 6 s after `dbictl image layers`).
namespace dbi::workspace {
// Layers of this Windows update level that are neither the Sandbox base nor this root's own (another work
// folder's images, or another program's layers). It counts layers, not work folders: with this many
// present, preparing one more image needs the request's allow_extra_image.
constexpr unsigned kOtherImageLimit = 2;

struct LayerCensusOptions {
    std::string host_build;            // "26300.9974" (CurrentBuild.UBR)
    std::string base_descriptor;       // the host recipe's LayerMetadata.LayerId (the Sandbox base); "" when unknown
    std::set<std::string> own_layers;  // service layer ids this root's image records claim
};
// Pure. One row per layer {id, client, os_version, build, current_build, state, descriptor,
// first_boot_actions, role} and the counts of the rows with current_build true:
// this_build {total, sandbox_base, this_root, other}; other_builds counts the rest.
// role: this_root (claimed by this root's records), sandbox_base (its LayerMetadata.LayerId is the recipe's
// own), other. current_build compares the update revision alone (the last part of OSVersion with the
// host's UBR): what an enablement package calls the build may differ between the registry values, the
// revision is what the layer's files were made from. A layer whose OSVersion cannot be read counts as
// current: an unknown layer is never assumed harmless.
Json layer_census(const ServiceState& state, const LayerCensusOptions& options);

// Service layer ids the image records under root\images claim (layer_id and owned layers). A folder or
// record that cannot be read is skipped: this only decides which layers count as this root's own, and a
// layer not recognized counts as "other", which refuses sooner. A record is held open only while it is
// read; a build that replaces it in that moment tries again (replace_image_record).
std::set<std::string> root_image_layers(const fs::path& root);
// The LayerId of a recipe's Metadata.json (BOM-less UTF-16LE, or UTF-8), lowercase; "" when unreadable.
std::string recipe_base_descriptor(const fs::path& metadata_json);

// The Sandbox base's descriptor on this host (the host recipe's LayerId); "" when it cannot be read.
std::string host_base_descriptor();

// The census of this host. root may be empty (no layer is then this_root).
Json host_layer_census(const fs::path& root, const fs::path& windows_directory, const std::string& edition,
                       const std::string& host_build);
// The same with the Windows directory, edition and build read from this host.
Json host_layer_census(const fs::path& root);

// Pure. Throws image_limit_reached when the census counts kOtherImageLimit or more "other" layers of this
// build and allow_extra_image is false.
void require_image_room(const Json& census, bool allow_extra_image);
}
