#pragma once
#include "image/build_record.hpp"
#include <optional>

namespace dbi::workspace {
// Offline retirement must hold the same broker.lock and create/flush this marker
// before calling a destructive API. Any marker, including a torn one, prevents
// cache reuse and new construction after the broker restarts. No implicit reset.
void require_image_not_retiring(const fs::path& directory);
// Whether the directory holds a ready image without a retirement marker. Lookups that fail for any
// reason other than absence throw image_cache_unreadable.
bool image_ready(const fs::path& directory);
// A retirement that completed (marker outcome "deleted") leaves only its record behind: the directory
// is moved aside to <key>.retired-<tick> so the key can be prepared again. False when there is no
// marker; image_retirement_unresolved when the marker is not a completed deletion.
bool set_aside_retired_image(const fs::path& directory);
// Read-only cache admission, shared with the L1 failure/restart acceptance probe.
// A missing/empty directory has no image; any nonempty unfinished cache refuses.
// This does not grant host execution permission or create/adopt a layer.
std::optional<image::ImageRecord> read_image_cache(const fs::path& directory, const std::string& image_key);

bool valid_image_key(std::string_view key);
// Whether a servicing worker that acts on a layer (containerworker, cmimageworker) runs on this PC now. Throws
// process_query_failed when the process list cannot be read. A failed build is retired only when none does.
bool image_worker_running();
// Diagnostic only: never opens a service resource, deletes, or grants permission.
// The broker supplies its private root and authenticated in-memory workspace snapshot.
// Caller excludes new preparation for the duration; existing preparation refuses before I/O.
Json plan_image_cleanup(const fs::path& root, std::string_view image_key, const Json& workspace_snapshot);
Json cleanup_workspace_references(std::string_view image_key, const Json& records, const Json& workspaces);
}
