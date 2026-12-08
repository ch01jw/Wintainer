// Invariants for the container recipe reader and the image build record.
//
// Both exist to stop a class of failure we paid for in the lab: a package list that silently lost its
// entries, and a build whose resources nobody could later tell apart from the machine's own.
#include "image/build_record.hpp"
#include "image/builder.hpp"
#include "image/operation_log.hpp"
#include "image/recipe.hpp"

#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
namespace fs = std::filesystem;
int failures = 0;

void check(bool condition, const std::string& what) {
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what.c_str());
    if (!condition) ++failures;
}

template <typename F>
void refuses(F&& action, const std::string& what) {
    bool threw = false;
    try {
        action();
    } catch (const dbi::Error&) {
        threw = true;
    }
    check(threw, what);
}

// The recipe as the host stores it: four packages, the first being the edition token.
const char* kRecipeXml = R"(<?xml version="1.0" encoding="utf-8"?>
<ContainerConfig xmlns="urn:x">
    <PackageList>
        <Package name="Microsoft-Windows-*Edition" />
        <Package name="Microsoft-OneCore-Containers-Client-Manager-Guest-Package" />
        <Package name="Containers-Client-Guest-Package" />
        <Package name="HyperV-Guest-KernelInt-Package" />
        <Package name="Microsoft-Windows-Client-LanguagePack-Package" />
    </PackageList>
    <ModifyFeature />
    <Adjustments path="adjustments.json" />
    <Metadata path="metadata.json" />
</ContainerConfig>
)";

void the_package_list_is_read_in_recipe_order() {
    const auto packages = dbi::image::read_package_list(kRecipeXml);
    check(packages.size() == 5, "all five packages are read");
    check(packages.front() == "Microsoft-Windows-*Edition", "the edition token comes first");
    check(packages[2] == "Containers-Client-Guest-Package", "order is the recipe's order");
    check(packages.back() == "Microsoft-Windows-Client-LanguagePack-Package", "the language pack is kept");
}

void a_list_that_lost_its_entries_is_an_error_not_an_empty_list() {
    refuses([] { dbi::image::read_package_list("<ContainerConfig></ContainerConfig>"); },
            "a recipe with no PackageList is refused");
    refuses([] { dbi::image::read_package_list("<PackageList><Package /></PackageList>"); },
            "a Package without a name is refused");
    refuses([] { dbi::image::read_package_list("<PackageList></PackageList>"); },
            "an empty PackageList is refused rather than returning nothing");
    refuses([] { dbi::image::read_package_list("<PackageList><Package name=\"a\" />"); },
            "an unterminated PackageList is refused");
}

void the_argument_joins_with_the_separator_the_service_uses() {
    const std::string argument = dbi::image::package_list_argument({"A", "B", "C"});
    check(argument == "A;B;C", "names are joined with ';', which is what LoadFromStringList splits on");
    refuses([] { return dbi::image::package_list_argument({}); }, "an empty list is refused");
    refuses([] { return dbi::image::package_list_argument({"A;B"}); },
            "a name containing the separator is refused rather than silently becoming two entries");
}

void the_newest_recipe_component_wins_by_version_not_by_name() {
    const std::vector<std::string> folders{
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9168_none_96841f3726f76ed2",
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9445_none_9661f33727114314",
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9457_none_9662c5f127108fad",
        "amd64_microsoft-windows-enterprise-config_31bf3856ad364e35_10.0.26100.9999_none_deadbeefdeadbeef",
        "wow64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9999_none_cafecafecafecafe",
        "amd64_something-else_31bf3856ad364e35_10.0.26100.1_none_0000000000000000"};
    const std::string picked = dbi::image::newest_recipe_component(folders, "Professional");
    check(picked.find("10.0.26100.9457") != std::string::npos, "9457 beats 9445 and 9168");
    check(picked.rfind("amd64_", 0) == 0, "the amd64 component is chosen, not the wow64 sibling");
    check(picked.find("professional") != std::string::npos, "another edition's recipe is not chosen");
    refuses([&] { return dbi::image::newest_recipe_component(folders, "Home"); },
            "an edition with no recipe is an error, not a fallback to someone else's");
    // 9457 vs 9168: a lexical compare would also get this right, but 10.0.26100.10000 vs 10.0.26100.9999
    // would not, and that is the case a later build will actually hit.
    const std::vector<std::string> rollover{
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9999_none_a",
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.10000_none_b"};
    check(dbi::image::newest_recipe_component(rollover, "Professional").find("10000") != std::string::npos,
          "10000 beats 9999, which a lexical compare would get wrong");
}

void a_version_that_does_not_parse_never_wins() {
    check(dbi::image::parse_version("10.0.26100.9457").size() == 4, "a four-field version parses");
    check(dbi::image::parse_version("10.0.26100.").empty(), "a trailing dot does not parse");
    check(dbi::image::parse_version("10.0.x.1").empty(), "a non-numeric field does not parse");
    const std::vector<std::string> folders{
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_bogus_none_a",
        "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.1_none_b"};
    check(dbi::image::newest_recipe_component(folders, "Professional").find("10.0.26100.1") != std::string::npos,
          "a component whose version does not parse is skipped");
}

void the_record_names_every_resource_once() {
    dbi::image::ImageRecord record;
    record.image_id = "image-1";
    dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, "CE3EC536-0000-0000-0000-000000000000", "C:\\x");
    check(record.owns.size() == 1, "a resource is recorded");
    check(record.owns.front().id == "ce3ec536-0000-0000-0000-000000000000",
          "ids are lowercased so two spellings are one resource");
    refuses([&] { dbi::image::note_owned(record, dbi::image::ResourceKind::Storage,
                                         "ce3ec536-0000-0000-0000-000000000000", "C:\\y"); },
            "the same id twice is refused: two steps cannot both have created it");
    refuses([&] { dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "", "C:\\y"); },
            "a resource without an id is refused");
}

void a_step_is_written_before_the_call_and_closed_after() {
    dbi::image::ImageRecord record;
    record.image_id = "image-1";
    const size_t step = dbi::image::begin_step(record, "create_layer", dbi::Json{{"client_id", 31}});
    check(record.log.size() == 1, "the step is in the log before the call returns");
    check(!record.log[0].started_at.empty() && record.log[0].finished_at.empty(),
          "an open step has a start and no finish, so an abort names it");
    dbi::image::end_step(record, step, "0x00000000", dbi::Json{{"layer_id", "ce3ec536"}});
    check(record.log[0].result == "0x00000000", "the result is recorded");
    check(record.log[0].detail["client_id"] == 31 && record.log[0].detail["layer_id"] == "ce3ec536",
          "detail from both ends is kept");
    refuses([&] { dbi::image::end_step(record, step, "0x00000000"); }, "closing a step twice is refused");
    refuses([&] { dbi::image::end_step(record, 99, "0x00000000"); }, "closing a step that does not exist is refused");
    refuses([&] { return dbi::image::begin_step(record, ""); }, "a step without a name is refused");
}

void the_record_round_trips() {
    dbi::image::ImageRecord record;
    record.image_id = "image-1";
    record.layer_id = "ce3ec536";
    record.host_build = "26200.9457";
    record.host_edition = "Professional";
    record.recipe_version = "10.0.26100.9457";
    record.packages = {"Microsoft-Windows-*Edition", "Containers-Client-Guest-Package"};
    dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, "ce3ec536", "C:\\x");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Snapshot, "014e6481", "");
    // The metadata document is a file. An audit read the record back and found it filed as a
    // directory, so the kind now exists and has to survive the round trip like the others.
    dbi::image::note_owned(record, dbi::image::ResourceKind::File, "ce3ec536-metadata",
                           R"(C:\x\LayerMetadata.json)");
    const size_t step = dbi::image::begin_step(record, "persist_layer");
    dbi::image::end_step(record, step, "0x00000000");
    record.outcome = "persisted";

    const dbi::image::ImageRecord back = dbi::image::from_json(dbi::image::to_json(record));
    check(back.image_id == record.image_id && back.layer_id == record.layer_id, "ids survive");
    check(back.packages == record.packages, "the package list survives in order");
    check(back.owns.size() == 3 && back.owns[1].kind == dbi::image::ResourceKind::Snapshot,
          "resource kinds survive");
    check(back.owns[2].kind == dbi::image::ResourceKind::File &&
              dbi::image::resource_kind_name(back.owns[2].kind) == "file",
          "a file is recorded as a file, not as a directory");
    check(back.log.size() == 1 && back.log[0].result == "0x00000000", "the log survives");
    check(back.outcome == "persisted", "the outcome survives");
    refuses([] { return dbi::image::from_json(dbi::Json{{"kind", "something-else"}}); },
            "a document that is not an image record is refused");
    refuses([] {
        dbi::image::ImageRecord empty;
        dbi::image::write_image_record(dbi::fs::temp_directory_path() / "never-written.json", empty);
    }, "a record without an image id is not written");
}

dbi::image::BuildRequest sample_request() {
    dbi::image::BuildRequest request;
    request.recipe.packages = {"Microsoft-Windows-*Edition", "Containers-Client-Guest-Package"};
    request.recipe.where.component = "amd64_microsoft-windows-professional-config_x_10.0.26100.9457_none_y";
    request.recipe.where.version = "10.0.26100.9457";
    request.layer_id = "4aeeeedd-1eb6-402f-84e6-b0813bf55259";
    request.host_build = "26200.9457";
    request.host_edition = "Professional";
    return request;
}

void the_plan_is_the_order_the_orchestrator_uses() {
    const auto plan = dbi::image::plan_build(sample_request());
    check(plan.steps.size() == 8, "there are eight steps");
    check(plan.steps[0].step == dbi::image::BuildStep::WriteMetadata, "metadata is written first");
    check(plan.steps[1].step == dbi::image::BuildStep::CreateLayer, "then the layer is created");
    check(plan.steps[2].step == dbi::image::BuildStep::Nucleus, "then the nucleus");
    check(plan.steps[3].step == dbi::image::BuildStep::SetupView, "then the view");
    check(plan.steps[4].step == dbi::image::BuildStep::InstallPackages, "then the worker");
    check(plan.steps[5].step == dbi::image::BuildStep::AdjustLayer, "adjust comes after the worker");
    check(plan.steps[6].step == dbi::image::BuildStep::PersistLayer, "and before persist");
    check(plan.steps[7].step == dbi::image::BuildStep::WaitForPlatformReady, "ready comes last");
}

void a_plan_that_cannot_run_says_so_by_name() {
    // The sample has no work directory and no servicing stack on disk, so it must be blocked - and the
    // blockers must name what is missing rather than leaving the caller to find out four minutes in.
    const auto plan = dbi::image::plan_build(sample_request());
    check(!plan.can_execute, "a request missing its directories cannot execute");
    check(!plan.blockers.empty(), "the blockers are listed");
    check(plan.steps[0].blocked_by.find("work_directory") != std::string::npos,
          "the first step names the missing work directory");
    check(plan.steps[4].blocked_by.find("servicing_stack") != std::string::npos,
          "the worker step names the missing servicing stack");

    // The descriptor id is the precondition that was isolated by experiment (H-55): with any other
    // value the install dies in under a second, under either identity. So the plan must refuse it
    // before the service registers a layer that can never be filled.
    dbi::image::BuildRequest wrong = sample_request();
    wrong.wcifs_layer_id = "0f63e149-7597-45da-9365-9f051ef08cba";
    const auto refused = dbi::image::plan_build(wrong);
    check(!refused.can_execute, "a foreign wcifs descriptor id is refused before anything is created");
    bool named = false;
    for (const auto& b : refused.blockers) {
        if (b.find(std::string(dbi::image::kRecipeWcifsLayerId)) != std::string::npos) named = true;
    }
    check(named, "the refusal names the descriptor id the recipe requires");
    // The view step is where the descriptor id is the only thing that can be wrong, so that is where
    // the reason has to show through. The worker step has a missing servicing stack in front of it in
    // this sample, and the first reason is the one a reader should act on.
    check(refused.steps[3].blocked_by.find("descriptor") != std::string::npos,
          "the view step carries the descriptor reason");

    // The worker's identity is a preference, not a precondition: the install completes as plain
    // SYSTEM. A plan that refused it would be refusing something the lab showed to work.
    dbi::image::BuildRequest as_system = sample_request();
    as_system.worker_as_trustedinstaller = false;
    bool identity_blocked = false;
    for (const auto& b : dbi::image::plan_build(as_system).blockers) {
        if (b.find("TrustedInstaller") != std::string::npos) identity_blocked = true;
    }
    check(!identity_blocked, "running the worker as SYSTEM is not refused: it is observed to work");
}

void the_generalize_scaffold_is_validated_and_never_adds_a_step() {
    // Experimental option (H-147). Empty is the default and must change nothing: still eight steps, and
    // no scaffold reason anywhere - the injection happens inside persist, it is not a plan step of its own.
    const auto base = dbi::image::plan_build(sample_request());
    check(base.steps.size() == 8, "the scaffold option does not add a plan step");
    bool base_mentions_scaffold = false;
    for (const auto& b : base.blockers) if (b.find("generalize_scaffold") != std::string::npos) base_mentions_scaffold = true;
    check(!base_mentions_scaffold, "an unset scaffold is not a blocker");

    // A named scaffold that is not a directory must be refused before persist, where the injection runs,
    // so a mistyped path cannot pass as a clean build that silently injected nothing.
    dbi::image::BuildRequest bogus = sample_request();
    bogus.generalize_scaffold = "Z:\\no\\such\\scaffold\\dir";
    const auto refused = dbi::image::plan_build(bogus);
    check(refused.steps.size() == 8, "a bad scaffold still does not add a step");
    bool named = false;
    for (const auto& b : refused.blockers) if (b.find("generalize_scaffold") != std::string::npos) named = true;
    check(named, "a non-directory scaffold is named as a blocker");
    check(refused.steps[6].step == dbi::image::BuildStep::PersistLayer &&
              refused.steps[6].blocked_by.find("generalize_scaffold") != std::string::npos,
          "the persist step carries the scaffold reason, because that is where the injection precedes it");
}

void a_host_that_changed_during_the_build_is_reported() {
    // The fingerprint is what P3-02's second criterion asks for: the same host at both ends. These
    // checks are on the comparison, not on the file system, so they run anywhere.
    const dbi::Json before{{"taken_at", "a"}, {"os_build", "26200.9457"}, {"os_edition", "Professional"},
                           {"files", {{"recipe/Adjustments.json", {{"sha256", "aaa"}}}}}};
    check(dbi::image::fingerprint_differences(before, before).empty(),
          "a host that did not change produces no differences");

    dbi::Json after = before;
    after["os_build"] = "26200.9458";
    check(dbi::image::fingerprint_differences(before, after).size() == 1,
          "an OS build that moved during the build is reported");

    after = before;
    after["files"]["recipe/Adjustments.json"]["sha256"] = "bbb";
    check(dbi::image::fingerprint_differences(before, after).size() == 1,
          "a recipe file that changed during the build is reported");

    after = before;
    after["files"].erase("recipe/Adjustments.json");
    check(dbi::image::fingerprint_differences(before, after).size() == 1,
          "a recipe file that disappeared is reported");

    after = before;
    after["files"]["recipe/new.json"] = dbi::Json{{"sha256", "ccc"}};
    check(dbi::image::fingerprint_differences(before, after).size() == 1,
          "a file that appeared is reported");

    // A fingerprint nobody took must not read as "unchanged": that is the whole point of taking two.
    check(!dbi::image::fingerprint_differences(dbi::Json::object(), before).empty(),
          "a missing fingerprint is a difference, not a pass");
}

void the_two_ids_cannot_be_the_same_in_a_request() {
    dbi::image::BuildRequest request = sample_request();
    check(dbi::image::metadata_options_for(request).wcifs_layer_id == dbi::image::kRecipeWcifsLayerId,
          "the descriptor id comes from the recipe constant, not from the caller");
    check(dbi::image::metadata_options_for(request).layer_id == request.layer_id,
          "the layer id is the caller's fresh GUID");
    check(dbi::image::metadata_options_for(request).create_zygote,
          "CreateZygote matches the recipe");
    request.layer_id = std::string(dbi::image::kRecipeWcifsLayerId);
    refuses([&] { return dbi::image::metadata_options_for(request); },
            "using the descriptor id as the layer id is refused (PersistLayer would answer 0x800700B7)");
    request.layer_id = "not-a-guid";
    refuses([&] { return dbi::image::metadata_options_for(request); }, "a layer id that is not a GUID is refused");

    dbi::image::BuildRequest foreign = sample_request();
    foreign.wcifs_layer_id = "0f63e149-7597-45da-9365-9f051ef08cba";
    refuses([&] { return dbi::image::metadata_options_for(foreign); },
            "a foreign wcifs descriptor id never reaches the metadata document");
}

void the_record_starts_before_the_first_step() {
    const auto request = sample_request();
    const auto record = dbi::image::start_record(request, "image-1");
    check(record.image_id == "image-1" && !record.started_at.empty(), "the record is open");
    check(record.recipe_version == "10.0.26100.9457" && record.host_build == "26200.9457",
          "the record carries the build it was made on");
    check(record.packages == request.recipe.packages, "and the packages it was told to install");
    check(record.layer_id.empty(), "the layer id is empty until the service assigns one");
    refuses([&] { return dbi::image::start_record(request, ""); }, "a build without an image id is refused");
}

void everything_recorded_stays_on_the_reconcile_list() {
    dbi::image::ImageRecord record;
    record.image_id = "image-1";
    dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, "a", "");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "b", "");
    dbi::image::begin_step(record, "persist_layer");  // left open on purpose: the build died here
    const auto pending = dbi::image::resources_to_reconcile(record);
    check(pending.size() == 2, "a build that died mid-step still accounts for both resources");
}
}

// --recipe-dir exists so a build can be made to fail on purpose (P3-03 asks what happens when
// package installation fails). What matters is that naming a directory outright gives the same
// shape as searching WinSxS, and that a directory that is not there is refused rather than
// silently producing an empty recipe.
void a_recipe_directory_can_be_named_outright() {
    const fs::path root = fs::temp_directory_path() / ("dbi-recipe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path dir = root / "amd64_microsoft-windows-professional-config_31bf3856ad364e35_10.0.26100.9457_none_x";
    fs::create_directories(dir);
    { std::ofstream(dir / "Metadata.json") << "{}"; }
    { std::ofstream(dir / "Adjustments.json") << "{}"; }
    { std::ofstream(dir / "Professional.xml") << "<x/>"; }

    const auto where = dbi::image::recipe_at(dir, "Professional");
    check(where.directory == dir, "the directory is the one that was named");
    check(where.metadata == dir / "Metadata.json", "Metadata.json sits beside it");
    check(where.adjustments == dir / "Adjustments.json", "so does Adjustments.json");
    check(where.config == dir / "Professional.xml", "the edition config is named after the edition");
    check(where.version == "10.0.26100.9457",
          "a WinSxS-shaped folder name still yields its version");

    const auto plain = dbi::image::recipe_at(dir.parent_path(), "Professional");
    check(plain.version.empty(),
          "a folder name with no version in it leaves the version empty rather than inventing one");

    refuses([&] { return dbi::image::recipe_at(root / "not-here", "Professional"); },
            "a directory that does not exist is refused");
    fs::remove_all(root);
}

// The image record is rewritten after every build step and is the only thing naming the resources
// a build owns. It used to be saved by removing the file and writing a new one, which leaves two
// windows where a killed process loses it outright - and the resources would still be on the
// machine with nothing left to claim them. P3-04 criterion 1 asks for atomic recording.
void an_image_record_is_replaced_in_one_step() {
    const fs::path dir = fs::temp_directory_path() /
                         ("dbi-rec-" + std::to_string(std::chrono::steady_clock::now()
                                                          .time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path path = dir / "imagerecord.json";

    dbi::image::ImageRecord first;
    first.image_id = "image-1";
    first.layer_id = "layer-1";
    dbi::image::write_image_record(path, first);
    check(fs::exists(path), "the first write lands");

    dbi::image::ImageRecord second;
    second.image_id = "image-1";
    second.layer_id = "layer-2";
    dbi::image::note_owned(second, dbi::image::ResourceKind::Layer, "layer-2", "C:\\x");
    dbi::image::replace_image_record(path, second);

    check(fs::exists(path), "the file still exists after a replace");
    const auto back = dbi::image::from_json(dbi::read_json(path));
    check(back.layer_id == "layer-2", "and it holds the new content");
    check(back.owns.size() == 1, "including what the new record owns");
    // The temp file is the mechanism; leaving one behind would litter every build directory.
    fs::path partial = path;
    partial += ".partial";
    check(!fs::exists(partial), "no .partial file is left behind");

    // write_image_record still refuses to overwrite - that is why replace_ exists separately.
    refuses([&] { dbi::image::write_image_record(path, second); },
            "the non-replacing write still refuses an existing path");
    refuses([&] { dbi::image::replace_image_record(path, dbi::image::ImageRecord{}); },
            "a record with no image id is refused before anything is written");
    const auto unchanged = dbi::image::from_json(dbi::read_json(path));
    check(unchanged.layer_id == "layer-2", "and that refusal left the existing record intact");

    fs::remove_all(dir);
}

// A regression that only appeared on the SUCCESS path. Claiming the layer's storage early (so a
// build killed before persist still owns it) meant the post-persist sweep met the same id again,
// and the strict note_owned turned a finished build into a failure at the last step. Every failure
// injection before that had died before persist, so nothing caught it until a build ran through.
void a_resource_learned_twice_is_claimed_once() {
    dbi::image::ImageRecord record;
    record.image_id = "image-1";

    check(dbi::image::note_owned_once(record, dbi::image::ResourceKind::Storage, "STORAGE-1", "early"),
          "the first claim is made");
    check(!dbi::image::note_owned_once(record, dbi::image::ResourceKind::Storage, "storage-1", "later"),
          "the second is declined, and case does not make it a different resource");
    check(record.owns.size() == 1, "and the record still holds one entry");
    check(record.owns[0].path == "early", "the first claim's path is kept, not overwritten");

    check(dbi::image::note_owned_once(record, dbi::image::ResourceKind::Snapshot, "snap-1", ""),
          "a genuinely new resource is still added");
    check(record.owns.size() == 2, "so the record grows for new ids only");

    // The strict form must stay strict: double-recording is a real bug everywhere else.
    refuses([&] { dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "storage-1", "x"); },
            "the strict note_owned still refuses a duplicate");
    refuses([&] { dbi::image::note_owned_once(record, dbi::image::ResourceKind::Storage, "", "x"); },
            "an empty id is refused by both");
}

// The operation journal. It exists because the ImageRecord, however atomically it is replaced, is
// one document that does not exist at all until the build writes it - so a process killed before
// that leaves no claim on anything it had already started. The journal's intent line is written
// first, and appending means a later failure cannot damage an earlier line.
void the_operation_journal_appends_and_survives_a_torn_line() {
    const fs::path dir = fs::temp_directory_path() /
                         ("dbi-journal-" + std::to_string(std::chrono::steady_clock::now()
                                                              .time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path journal = dir / "operations.jsonl";

    dbi::image::OperationRecord intent;
    intent.operation_id = "op-1";
    intent.kind = "image_build";
    intent.phase = "intent";
    intent.image_id = "img-1";
    intent.before = dbi::Json{{"planned_layer_id", "layer-planned"}};
    dbi::image::append_operation(journal, intent);

    dbi::image::OperationRecord done = intent;
    done.phase = "outcome";
    done.layer_id = "layer-actual";
    done.outcome = "persisted";
    done.result = "0x00000000";
    dbi::image::note_owned(done.created, dbi::image::ResourceKind::Layer, "layer-actual", "");
    dbi::image::append_operation(journal, done);

    auto read = dbi::image::read_operations(journal);
    check(read.entries.size() == 2, "both lines are read back");
    check(read.skipped == 0, "and nothing was skipped");
    check(read.entries[0].phase == "intent", "the intent line is first");
    check(read.entries[0].layer_id.empty(),
          "and it carries no layer id - the service had not assigned one yet");
    check(read.entries[0].before.value("planned_layer_id", std::string()) == "layer-planned",
          "but it does carry the id we intended to use");
    check(read.entries[1].phase == "outcome" && read.entries[1].layer_id == "layer-actual",
          "the outcome line carries what was actually created");
    check(read.entries[1].created.size() == 1, "including the resources");

    // A process killed mid-append leaves a short final line. Earlier lines must survive it.
    { std::ofstream(journal, std::ios::binary | std::ios::app) << "{\"kind\":\"dbi.oper"; }
    read = dbi::image::read_operations(journal);
    check(read.entries.size() == 2, "a torn last line does not cost us the earlier ones");
    check(read.skipped == 1, "and it is counted rather than hidden");

    check(dbi::image::read_operations(dir / "no-such-journal").entries.empty(),
          "a journal that does not exist reads as empty, not as an error");
    refuses([&] { dbi::image::OperationRecord bad; bad.phase = "intent";
                  dbi::image::append_operation(journal, bad); },
            "an entry without an operation id is refused");
    refuses([&] { dbi::image::OperationRecord bad; bad.operation_id = "op-2"; bad.phase = "middle";
                  dbi::image::append_operation(journal, bad); },
            "a phase that is neither intent nor outcome is refused");

    fs::remove_all(dir);
}

int main() {
    the_operation_journal_appends_and_survives_a_torn_line();
    a_resource_learned_twice_is_claimed_once();
    an_image_record_is_replaced_in_one_step();
    a_recipe_directory_can_be_named_outright();
    the_package_list_is_read_in_recipe_order();
    a_list_that_lost_its_entries_is_an_error_not_an_empty_list();
    the_argument_joins_with_the_separator_the_service_uses();
    the_newest_recipe_component_wins_by_version_not_by_name();
    a_version_that_does_not_parse_never_wins();
    the_record_names_every_resource_once();
    a_step_is_written_before_the_call_and_closed_after();
    the_record_round_trips();
    everything_recorded_stays_on_the_reconcile_list();
    the_plan_is_the_order_the_orchestrator_uses();
    a_plan_that_cannot_run_says_so_by_name();
    the_generalize_scaffold_is_validated_and_never_adds_a_step();
    the_two_ids_cannot_be_the_same_in_a_request();
    a_host_that_changed_during_the_build_is_reported();
    the_record_starts_before_the_first_step();
    std::printf("%s (%d failed)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
