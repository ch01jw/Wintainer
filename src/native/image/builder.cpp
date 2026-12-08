#include "image/builder.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace dbi::image {
namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool looks_like_guid(std::string_view value) {
    if (value.size() != 36) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}
}

std::string_view build_step_name(BuildStep step) {
    switch (step) {
        case BuildStep::WriteMetadata: return "write_metadata";
        case BuildStep::CreateLayer: return "create_layer";
        case BuildStep::Nucleus: return "nucleus";
        case BuildStep::SetupView: return "setup_view";
        case BuildStep::InstallPackages: return "install_packages";
        case BuildStep::AdjustLayer: return "adjust_layer";
        case BuildStep::PersistLayer: return "persist_layer";
        case BuildStep::WaitForPlatformReady: return "wait_for_platform_ready";
    }
    return "unknown";
}

LayerMetadataOptions metadata_options_for(const BuildRequest& request) {
    if (!looks_like_guid(request.layer_id)) {
        throw Error("build_layer_id_not_a_guid", "layer_id is not a GUID: " + request.layer_id);
    }
    if (lower(request.layer_id) == lower(std::string(kRecipeWcifsLayerId))) {
        throw Error("build_layer_id_is_the_descriptor_id",
                    "layer_id must not be the shared wcifs descriptor id");
    }
    if (lower(request.wcifs_layer_id) != lower(std::string(kRecipeWcifsLayerId))) {
        // Observed: any other value and the servicing view projects one entry instead of 25,463, and
        // the install dies with 0x80070002 (H-55). Refusing here keeps the mistake from reaching the
        // service, which would otherwise register a layer that can never be filled.
        throw Error("build_wcifs_descriptor_not_the_recipe_s",
                    "the wcifs descriptor id must be " + std::string(kRecipeWcifsLayerId));
    }
    LayerMetadataOptions options;
    options.layer_id = request.layer_id;
    options.wcifs_layer_id = request.wcifs_layer_id;
    // The recipe's own Metadata.json has CreateZygote true, and that is what a build that reached
    // PersistLayer used. Tried on its own it changed nothing we could see, so it is kept to match the
    // recipe rather than because we measured a difference.
    options.create_zygote = true;
    // FirstBootActions is normally 2 (NoLogon wait -> proven persistent pre-logon snapshot). For the "capture a
    // logged-in snapshot" experiments it is overridable via DBI_FIRST_BOOT_ACTIONS (1=Experience/WithLogon wait,
    // 2=NoLogon), decoupled from the session-keys mode so any (keys, FBA) combo can be A/B'd without code changes.
    // (History 2026-10-10: FBA=1+autologon builds but saves POST-logoff/NIS=1 -> no session 1; FBA=1+full earlier
    // gave host wait_for_platform_ready ACCESS_DENIED. These experiments probe the save timing vs the logon.)
    {
        char fb[8] = {0};
        size_t fl = 0;
        if (getenv_s(&fl, fb, sizeof(fb), "DBI_FIRST_BOOT_ACTIONS") == 0 && fl > 1) {
            const int v = std::atoi(fb);
            if (v == 1 || v == 2) options.first_boot_actions = v;
        }
    }
    (void)request;
    return options;
}

BuildPlan plan_build(const BuildRequest& request) {
    BuildPlan plan;
    std::vector<std::string> blockers;

    const auto require = [&](bool ok, std::string reason) -> std::string {
        if (ok) return {};
        blockers.push_back(reason);
        return reason;
    };

    std::error_code ec;
    const bool has_packages = !request.recipe.packages.empty();
    const bool has_layer_id = looks_like_guid(request.layer_id);
    const bool layer_id_is_distinct =
        has_layer_id && lower(request.layer_id) != lower(std::string(kRecipeWcifsLayerId));
    const bool has_work_dir = !request.work_directory.empty() && fs::is_directory(request.work_directory, ec);
    const bool has_stack = !request.servicing_stack.empty() &&
                           fs::is_regular_file(request.servicing_stack / "turbostack.dll", ec) &&
                           fs::is_regular_file(request.servicing_stack / "containerworker.exe", ec);
    const bool has_adjustments = fs::is_regular_file(request.recipe.where.adjustments, ec);
    const bool descriptor_is_the_recipe_s =
        lower(request.wcifs_layer_id) == lower(std::string(kRecipeWcifsLayerId));

    const std::string no_layer_id =
        // Says what it checks: that this is a GUID. Whether the machine has already persisted it is
        // the service's answer, not ours - PersistLayer returns 0x800700B7 for a layer id it knows,
        // and the earlier wording claimed a check this function does not make.
        require(has_layer_id, "layer_id must be a GUID");
    const std::string same_as_descriptor =
        require(layer_id_is_distinct, "layer_id must differ from the shared wcifs descriptor id");
    const std::string no_work_dir = require(has_work_dir, "work_directory does not exist");
    const std::string no_stack =
        require(has_stack, "servicing_stack must hold turbostack.dll and containerworker.exe");
    const std::string no_packages = require(has_packages, "the recipe names no packages");
    const std::string no_adjustments =
        require(has_adjustments, "the recipe's Adjustments.json is missing");
    // Experimental (H-147): if a scaffold directory was named, it must exist, or the injection between
    // adjust and persist silently does nothing and the run reads as a clean build that it is not.
    const bool scaffold_ok =
        request.generalize_scaffold.empty() || fs::is_directory(request.generalize_scaffold, ec);
    const std::string bad_scaffold =
        require(scaffold_ok, "generalize_scaffold is set but is not a directory");
    const std::string mixed_preparation = require(!request.automation || request.generalize_scaffold.empty(),
        "automation cannot use a historical generalize_scaffold");
    const std::string orphan_viewer = require(request.automation || !request.automation_viewer_listener,
        "the viewer listener is part of the automation image and needs --automation");
    // Not a file-system fact but a refusal on purpose: with any other descriptor id the servicing view
    // projects nothing, the worker dies in under a second, and a half-built layer is left behind. This
    // one was isolated - a fresh descriptor id fails even under the TrustedInstaller token, and the
    // recipe's descriptor id succeeds without it (H-55).
    const std::string wrong_descriptor =
        require(descriptor_is_the_recipe_s,
                "the wcifs descriptor id must be the recipe's " + std::string(kRecipeWcifsLayerId));

    const auto first = [](std::initializer_list<std::string> reasons) -> std::string {
        for (const auto& r : reasons) if (!r.empty()) return r;
        return {};
    };

    plan.steps = {
        {BuildStep::WriteMetadata, "write LayerMetadata (BOM-less UTF-16LE)",
         first({no_layer_id, same_as_descriptor, wrong_descriptor, no_work_dir})},
        {BuildStep::CreateLayer, "CmsServicingCreateLayer",
         first({no_layer_id, same_as_descriptor, wrong_descriptor, no_work_dir})},
        {BuildStep::Nucleus, "turbostack!InitializeContainerBaseImage", first({no_stack})},
        {BuildStep::SetupView, "CmsServicingSetupViewOfLayer", first({wrong_descriptor})},
        {BuildStep::InstallPackages, "containerworker -packageList",
         first({no_stack, no_packages, wrong_descriptor})},
        {BuildStep::AdjustLayer, "CmsServicingAdjustLayer", first({no_adjustments})},
        {BuildStep::PersistLayer, "CmsServicingPersistLayer", first({bad_scaffold, mixed_preparation, orphan_viewer})},
        {BuildStep::WaitForPlatformReady, "CmsServicingWaitForPlatformReady", {}},
    };
    plan.blockers = blockers;
    plan.can_execute = blockers.empty();
    return plan;
}

ImageRecord start_record(const BuildRequest& request, std::string image_id) {
    if (image_id.empty()) {
        throw Error("build_image_id_required", "a build needs an image id before it starts");
    }
    ImageRecord record;
    record.image_id = std::move(image_id);
    record.host_build = request.host_build;
    record.host_edition = request.host_edition;
    record.recipe_component = request.recipe.where.component;
    record.recipe_version = request.recipe.where.version;
    record.packages = request.recipe.packages;
    record.started_at = utc_now();
    return record;
}

Json to_json(const BuildPlan& plan) {
    Json steps = Json::array();
    for (const auto& s : plan.steps) {
        steps.push_back(Json{{"step", build_step_name(s.step)}, {"calls", s.calls}, {"blocked_by", s.blocked_by}});
    }
    return Json{{"kind", "dbi.build_plan"},
                {"schema_version", 1},
                {"tool_version", tool_version},
                {"can_execute", plan.can_execute},
                {"blockers", plan.blockers},
                {"steps", steps}};
}
}
