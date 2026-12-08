#pragma once
#include "common/platform.hpp"

#include <nlohmann/json.hpp>

// The LayerMetadata document is the only input CmService takes when it creates a layer: the RPC argument
// is an 8-byte descriptor holding nothing but a path to this file, and the service reads the real
// properties out of it (observed, P3-01).
namespace dbi::image {

// Key order is preserved. The service answers 0x8007000D for anything it cannot read and says no more,
// so the document we send stays as close to the one a live layer stores as we can make it; a std::map
// based json would reorder the keys alphabetically and we could not tell that apart from an encoding
// mistake if it ever mattered.
using LayerJson = nlohmann::ordered_json;

// Keys the service's own serializer round-trips, in the order the live layer stores them. Anything else
// is dropped silently, so a typo would otherwise cost a whole lab run to find.
std::vector<std::string_view> layer_metadata_keys();

// The wcifs descriptor id the servicing recipe uses. It is NOT a per-layer value.
//
// It is necessary, and that was measured rather than inferred (H-55, 2026-10-02): starting from the
// metadata a successful product build wrote, changing this GUID alone - and nothing else - takes the
// servicing view's projection from 25,463 entries to 1 and kills the install in under a second with
// 0x80070002, even under the TrustedInstaller token. The same metadata with this value intact
// completes the install as plain SYSTEM. That is one isolation run on one host at 26200.9457; it
// shows this field is needed, not that it is the only field that matters.
//
// An earlier version of this comment said the cause was INFERRED and that the worker's identity might
// be responsible. That reading came from a run that changed both at once; the isolation experiment
// settled it the other way.
//
// Captured from this host's Professional recipe (research/raw/2026-09-23-wsb-dbi-215612,
// professional-config/Metadata.json), build 26200.9457. It has not been checked on another host or
// another build, so re-read it from the recipe rather than trusting this constant when either changes.
inline constexpr std::string_view kRecipeWcifsLayerId = "6af57529-d6d7-4402-a31c-0828ede9e6f7";

struct LayerMetadataOptions {
    // Identity of the layer's content, not of the registry key: the service assigns the key GUID itself.
    // It must be a GUID this machine has not persisted before - reusing the recipe's own value makes
    // CmsServicingPersistLayer answer 0x800700B7 (ERROR_ALREADY_EXISTS) at the very end of a build that
    // otherwise succeeded (observed, H-47).
    std::string layer_id;
    // Identity of the wcifs descriptor that layers our files over the host's %SYSTEMDRIVE%. Unlike
    // layer_id this is a fixed, shared value; see kRecipeWcifsLayerId.
    std::string wcifs_layer_id{kRecipeWcifsLayerId};
    bool create_zygote = false;
    bool map_edge = true;
    bool encrypted_file_system_support = true;
    int snapshot_actions = 1;
    // FirstBootActions lands at LayerMetadata+0x0C = Layer+0x84, which CmService tests ONLY two ways on the
    // firstboot path: `& 1` picks the first-boot wait (bit0=1 -> WaitForFirstBootExperience, which blocks on
    // the guest CmAgent reporting an interactive logon; bit0=0 -> WaitForFirstBootNoLogon, a pre-logon
    // milestone), and `!= 0` is the firstboot gate. A live Sandbox layer ships 1 (Experience) because its
    // manager drives WDAGUtilityAccount's logon so CmAgent reports complete; we cannot complete that logon
    // reliably (autologon races Winlogon ~1/5), so the Experience wait times out and materialize aborts
    // BEFORE SaveZygote -> no template vmrs (observed: FirstBoot VM runs ~9.5 min then powers off, no event
    // 2018, no vmrs). We use 2 instead: bit0=0 routes to the NoLogon wait (completes without a logon) while
    // staying non-zero so the firstboot gate still fires -> FirstBoot runs, NoLogon completes, SaveZygote
    // produces a savable (persistent) template we can warm-restore (props+0x78 = this metadata's LayerId).
    // Only bit0 and !=0 are read on the firstboot path (CmService.dll DBC15FEF: OnComputeSystemStarted
    // 0x1800E72FD, FirstBootOperation::Initialize 0x1800E6472, ExecuteFirstBootOperationsIfNeeded 0x180057D18),
    // so bit1 carries no documented firstboot side effect; login is handled post-restore by autologon.
    int first_boot_actions = 2;  // NoLogon wait (bit0=0): materialize saves a persistent template (408MB vmrs)
                                 // -> restore = persistent VM. (Experience/FBA=1 was tested: its materialize does
                                 // not save a logged-in template - it times out / ACCESS_DENIED because the
                                 // FirstBoot session defers to the enhanced-session and the logon never completes.
                                 // So 2 is the proven persistence value; the logged-in-session piece is unsolved,
                                 // see progress.md 176-181 + briefing 2026-10-09.)
    int sysprep_actions = 1;
    int specialization_flags = 31;
};

// Builds the document in the same shape the live Sandbox layer stores. A `false` boolean is kept here;
// the service drops it on its own when it re-serialises (observed).
LayerJson layer_metadata(const LayerMetadataOptions& options);

// Names present in the document that the service does not know. Empty means every key is understood.
std::vector<std::string> unknown_layer_metadata_keys(const LayerJson& document);

// Known keys the document does not have. The service would silently use its own defaults for these.
std::vector<std::string> missing_layer_metadata_keys(const LayerJson& document);

// Encodes the document the way CmService reads it: UTF-16LE with NO byte order mark.
//
// This is not a stylistic choice. In the lab the same document was offered as UTF-8, UTF-8 with a BOM,
// UTF-16LE with a BOM and UTF-16LE without one; only the last was accepted, the other three all returned
// 0x8007000D (ERROR_INVALID_DATA) with nothing else to go on. The service reads the file as wide
// characters and a BOM lands in its parser as the first character.
std::vector<unsigned char> encode_layer_metadata(const LayerJson& document);

// Writes the encoded document to a new file (an existing file is never overwritten) and returns its
// path. A document that is not an object, or that carries a key the service does not read, is refused
// before anything is created; a write that stops half way deletes the file rather than leaving a
// truncated one that would come back as the same 0x8007000D.
fs::path write_layer_metadata(const fs::path& path, const LayerJson& document);
}
