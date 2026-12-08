// What `image verify` REPORTS, checked against trees we build on purpose.
//
// This suite exists because a native review pointed out that verify.cpp had no tests at all, and
// that the branches added for boot files - missing, size_differs, present_though_absent - had never
// executed anywhere: not in a test, and not in the lab either, because both layers we ran it
// against were healthy. A check that has only ever been seen passing is not yet a check.
//
// These build fake layer trees in a temp directory. No WCI placeholders are involved, so what is
// exercised is the reporting contract - which bucket a path lands in, whether a problem is raised
// once or twice, what happens when the host root is wrong - not the placeholder machinery itself.
#include "image/build_record.hpp"
#include "image/build_runner.hpp"
#include "image/operation_log.hpp"
#include "image/verify.hpp"

#include <algorithm>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace {
int failures = 0;
namespace fs = std::filesystem;

void check(bool condition, const std::string& what) {
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what.c_str());
    // Unbuffered on purpose: when stdout is redirected these lines are held until exit, and a test
    // that hangs then prints nothing at all - which is what happened the first time this ran.
    std::fflush(stdout);
    if (!condition) ++failures;
}

// The ten paths verify.cpp requires, mirrored here on purpose: if someone edits kBootFiles without
// thinking, these tests should start failing rather than quietly following along.
const wchar_t* kBoot[] = {
    L"EFI\\Microsoft\\Boot\\bootmgfw.efi", L"EFI\\Microsoft\\Boot\\BCD",
    L"EFI\\Microsoft\\Boot\\BCD.LOG",      L"EFI\\Boot\\bootx64.efi",
    L"Windows\\Boot\\EFI\\bootmgfw.efi",   L"Windows\\Boot\\EFI\\bootmgr.efi",
    L"Windows\\System32\\winload.efi",     L"Windows\\System32\\winresume.efi",
    L"Windows\\System32\\ntoskrnl.exe",    L"Windows\\System32\\config\\BCD-Template",
};

void write_file(const fs::path& path, size_t bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    // An MZ header so the sample-file signature check has something plausible to read.
    out.put('M').put('Z');
    for (size_t i = 2; i < bytes; ++i) out.put('\0');
}

fs::path temp_root() {
    static std::mt19937_64 rng{std::random_device{}()};
    const fs::path root = fs::temp_directory_path() / ("dbi-verify-" + std::to_string(rng()));
    fs::create_directories(root);
    return root;
}

// A tree complete enough that only what a test removes is wrong.
void build_tree(const fs::path& files) {
    for (const auto* relative : kBoot) write_file(files / relative, 4096);
    for (const auto* relative : {L"Windows\\System32\\ntoskrnl.exe", L"Windows\\System32\\kernel32.dll",
                                 L"Windows\\explorer.exe"}) {
        write_file(files / relative, 4096);
    }
    for (const auto* name : {L"SOFTWARE", L"SYSTEM", L"COMPONENTS", L"SAM", L"SECURITY", L"DEFAULT"}) {
        write_file(files / L"Windows\\System32\\config" / name, 64);
    }
    for (const auto* name : {L"Catalogs", L"InstallTemp", L"Manifests", L"SettingsManifests", L"Temp"}) {
        fs::create_directories(files / L"Windows\\WinSxS" / name);
    }
}

size_t count_containing(const dbi::Json& array, const std::string& needle) {
    size_t seen = 0;
    for (const auto& entry : array) {
        const std::string text = entry.is_string() ? entry.get<std::string>() : entry.dump();
        if (text.find(needle) != std::string::npos) ++seen;
    }
    return seen;
}

dbi::image::VerifyResult run(const fs::path& files, const fs::path& host_root) {
    dbi::image::VerifyOptions options;
    options.layer_files = files;
    options.host_root = host_root;
    options.measure_footprint = false;
    return dbi::image::verify_layer(options);
}

void a_missing_boot_file_is_named_once() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    fs::remove(files / L"EFI\\Microsoft\\Boot\\BCD");

    const auto result = run(files, root / "host");
    const dbi::Json& boot = result.report.at("boot_files");
    check(!result.ok, "a layer missing a boot file does not pass");
    check(boot.at("missing").size() == 1, "exactly one path lands in missing");
    check(count_containing(boot.at("missing"), "EFI\\\\Microsoft\\\\Boot\\\\BCD") == 1 ||
              count_containing(boot.at("missing"), "BCD") >= 1,
          "the missing entry names the path that was removed");
    check(boot.at("missing")[0].contains("last_error"),
          "a missing entry carries the error code, so 'absent' and 'could not look' stay apart");
    check(count_containing(result.report.at("problems"), "boot file missing from the layer") == 1,
          "it raises exactly one problem, not one per section");
    check(boot.at("could_not_check").empty(), "a plain absence is not filed as could_not_check");
    fs::remove_all(root);
}

void a_boot_file_bigger_than_the_hosts_is_reported() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    const fs::path host = root / "host";
    build_tree(files);
    // Only a file carrying its own bytes can disagree with the host, and in a plain temp tree every
    // file carries its own bytes - so this is the "meaningful" case by construction.
    write_file(host / L"Windows\\System32\\winload.efi", 8192);

    const auto result = run(files, host);
    const dbi::Json& boot = result.report.at("boot_files");
    check(count_containing(boot.at("size_differs"), "winload.efi") == 1,
          "the file whose size differs is named");
    check(boot.at("size_differs").size() == 1, "and nothing else is");
    check(count_containing(result.report.at("problems"), "winload.efi") == 1,
          "one difference raises one problem");
    fs::remove_all(root);
}

void a_difference_the_sample_check_already_found_is_not_counted_twice() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    const fs::path host = root / "host";
    build_tree(files);
    // ntoskrnl.exe is in BOTH kSampleFiles and kBootFiles. One wrong file, one problem.
    write_file(host / L"Windows\\System32\\ntoskrnl.exe", 9000);

    const auto result = run(files, host);
    check(count_containing(result.report.at("problems"), "ntoskrnl.exe") == 1,
          "a path in both lists raises one problem, not two");
    check(count_containing(result.report.at("boot_files").at("size_differs"), "ntoskrnl.exe") == 1,
          "it is still recorded in the boot section");
    fs::remove_all(root);
}

void a_file_the_os_layer_lacks_is_reported_without_failing_the_layer() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    write_file(files / L"Windows\\System32\\PlatformManifest", 32);

    const auto result = run(files, root / "host");
    const dbi::Json& boot = result.report.at("boot_files");
    check(count_containing(boot.at("present_though_absent_in_the_os_layer"), "PlatformManifest") == 1,
          "a file the OS layer does not have is reported");
    check(count_containing(result.report.at("problems"), "PlatformManifest") == 0,
          "having more than the OS layer is not a problem");
    fs::remove_all(root);
}

void the_host_comparison_says_which_kind_it_was() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    const fs::path host = root / "host";
    build_tree(files);
    write_file(host / L"Windows\\System32\\winload.efi", 4096);

    const auto result = run(files, host);
    size_t no_counterpart = 0, meaningful = 0;
    for (const auto& entry : result.report.at("boot_files").at("present")) {
        const std::string kind = entry.value("host_comparison", std::string());
        if (kind == "no_host_counterpart") ++no_counterpart;
        if (kind == "meaningful") ++meaningful;
    }
    check(meaningful == 1, "the one file with a host counterpart is marked meaningful");
    check(no_counterpart == 9, "the other nine say there was nothing to compare against");
    check(result.report.at("boot_files").contains("host_root"),
          "the report says which host root it used, so a silently-skipped comparison is visible");
    fs::remove_all(root);
}

void an_empty_host_root_does_not_look_like_a_clean_comparison() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);

    const auto result = run(files, fs::path());
    size_t compared = 0;
    for (const auto& entry : result.report.at("boot_files").at("present")) {
        if (entry.value("host_comparison", std::string()) == "meaningful") ++compared;
    }
    check(compared == 0, "with no host root nothing is compared");
    check(result.report.at("boot_files").at("host_root").get<std::string>().empty(),
          "and the report shows the host root was empty rather than implying a comparison happened");
    fs::remove_all(root);
}

void a_layer_directory_that_is_not_there_fails_before_anything_else() {
    const auto result = run(temp_root() / "no-such-Files", fs::path());
    check(!result.ok, "a missing Files directory does not pass");
    check(result.problems.size() == 1, "and it says so once instead of reporting every check");
}
}

// H-83: containerworker returns 0x00000000 for a package name it cannot resolve, so a typo in the
// recipe yields a layer without that package and every other check still passes. The layer does
// record what went in - Windows\servicing\Packages holds <Name>~<key>~<arch>~~<version>.mum/.cat -
// so this is checkable, and these are the cases that matter.
void a_package_the_layer_has_no_record_of_is_reported() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    const fs::path packages = files / L"Windows\\servicing\\Packages";
    fs::create_directories(packages);
    write_file(packages / L"Containers-Client-Guest-Package~31bf3856ad364e35~amd64~~10.0.26100.9457.mum", 64);
    write_file(packages / L"Containers-Client-Guest-Package~31bf3856ad364e35~amd64~~10.0.26100.9457.cat", 64);

    dbi::image::VerifyOptions options;
    options.layer_files = files;
    options.measure_footprint = false;
    options.expected_packages = {"Containers-Client-Guest-Package", "Not-A-Real-Package"};
    const auto result = dbi::image::verify_layer(options);
    const dbi::Json& packages_report = result.report.at("packages");

    check(count_containing(packages_report.at("found"), "Containers-Client-Guest-Package") == 1,
          "a package with a .mum in the layer is found");
    check(count_containing(packages_report.at("missing"), "Not-A-Real-Package") == 1,
          "a package the layer has no record of is reported missing");
    check(count_containing(result.report.at("problems"), "Not-A-Real-Package") == 1,
          "and that raises a problem - this is the H-83 hole");
    check(!result.ok, "a layer missing a requested package does not pass");
    fs::remove_all(root);
}

void the_edition_wildcard_is_not_counted_as_present() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    fs::create_directories(files / L"Windows\\servicing\\Packages");

    dbi::image::VerifyOptions options;
    options.layer_files = files;
    options.measure_footprint = false;
    // The recipe's first entry; the worker substitutes the running edition for the '*'.
    options.expected_packages = {"Microsoft-Windows-*Edition"};
    const auto result = dbi::image::verify_layer(options);
    const dbi::Json& packages_report = result.report.at("packages");

    check(packages_report.at("found").empty(), "a wildcard is not silently counted as found");
    check(packages_report.at("missing").empty(), "nor is it reported as missing");
    check(packages_report.at("not_checked").size() == 1, "it is reported as not checked, with a reason");
    check(count_containing(result.report.at("problems"), "Microsoft-Windows-*Edition") == 0,
          "and it does not fail the layer");
    fs::remove_all(root);
}

void asking_for_no_packages_skips_the_section() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    const auto result = run(files, fs::path());
    // It used to be omitted entirely. A review pointed out that made one schema_version describe
    // two shapes, so it is always present and says which case it is.
    check(result.report.contains("packages"), "the section is always present");
    check(result.report.at("packages").at("checked") == false,
          "and says it was not checked, rather than being absent and looking like a pass");
    check(result.report.at("packages").contains("why"), "with the reason");
    fs::remove_all(root);
}

void a_layer_with_no_servicing_packages_directory_is_reported() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);

    dbi::image::VerifyOptions options;
    options.layer_files = files;
    options.measure_footprint = false;
    options.expected_packages = {"Containers-Client-Guest-Package"};
    const auto result = dbi::image::verify_layer(options);
    check(result.report.at("packages").at("directory_present") == false,
          "the missing directory is stated");
    check(count_containing(result.report.at("problems"), "servicing") >= 1,
          "and it is a problem: we cannot tell which packages went in");
    fs::remove_all(root);
}

// The OS's own recipe names Microsoft-Windows-Client-LanguagePack-Package and the OS's own layer
// has no record of it (measured). Treating that as a failure would make verify reject a layer
// Windows itself produced - the mistake this verifier already made once with migration.xml.
void a_package_the_os_layer_also_lacks_does_not_fail_the_layer() {
    const fs::path root = temp_root();
    const fs::path files = root / "Files";
    build_tree(files);
    fs::create_directories(files / L"Windows\\servicing\\Packages");

    dbi::image::VerifyOptions options;
    options.layer_files = files;
    options.measure_footprint = false;
    options.expected_packages = {"Microsoft-Windows-Client-LanguagePack-Package", "Not-A-Real-Package"};
    const auto result = dbi::image::verify_layer(options);
    const dbi::Json& packages = result.report.at("packages");

    check(count_containing(packages.at("absent_from_the_os_layer_too"), "LanguagePack") == 1,
          "the one the OS layer also lacks goes in its own bucket");
    check(count_containing(packages.at("missing"), "LanguagePack") == 0,
          "and not into missing");
    check(count_containing(result.report.at("problems"), "LanguagePack") == 0,
          "so it does not fail a layer the OS itself would also fail");
    check(count_containing(packages.at("missing"), "Not-A-Real-Package") == 1,
          "while a genuinely bogus name still fails - the H-83 hole stays closed");
    fs::remove_all(root);
}

// `image reconcile`: what our records claim against what the machine has. The image-side answer to
// the question `instance list` answers for the runtime, and the one a crash leaves behind.
//
// It must not call the machine's own layers orphans - that overreach is the whole reason it reports
// instead of deleting.
namespace {
void write_record(const fs::path& path, const std::string& image_id, const std::string& layer_id,
                  const std::string& outcome) {
    dbi::image::ImageRecord record;
    record.image_id = image_id;
    record.layer_id = layer_id;
    record.outcome = outcome;
    if (!layer_id.empty()) {
        dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, layer_id, "");
    }
    dbi::image::write_image_record(path, record);
}
}

void reconcile_finds_a_claimed_layer_that_is_gone() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "aaaaaaaa-0000-0000-0000-000000000001");
    write_record(records / "a.imagerecord.json", "img-a", "aaaaaaaa-0000-0000-0000-000000000001", "persisted");
    write_record(records / "b.imagerecord.json", "img-b", "bbbbbbbb-0000-0000-0000-000000000002", "persisted");

    const dbi::Json out = dbi::image::reconcile_images(records, store);
    check(out.at("records_read") == 2, "both records are read");
    check(out.at("claimed_layers_missing") == 1, "the one whose layer is gone is counted");
    check(out.at("verdict") == "needs_reconcile", "and that is not a consistent machine");
    check(count_containing(out.at("problems"), "img-b") == 1, "the problem names the record");
    fs::remove_all(root);
}

void reconcile_does_not_call_the_machines_own_layers_orphans() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "cccccccc-0000-0000-0000-000000000003");  // ours
    fs::create_directories(store / "dddddddd-0000-0000-0000-000000000004");  // not ours
    write_record(records / "c.imagerecord.json", "img-c", "cccccccc-0000-0000-0000-000000000003", "persisted");

    const dbi::Json out = dbi::image::reconcile_images(records, store);
    check(out.at("layers_on_disk") == 2, "both layers on disk are seen");
    check(out.at("layers_we_do_not_claim").size() == 1, "the unclaimed one is listed");
    check(count_containing(out.at("layers_we_do_not_claim"), "dddddddd") == 1, "and it is the right one");
    check(out.at("problems").empty(), "but a layer we did not make is not a problem");
    check(out.at("verdict") == "consistent" || out.at("verdict") == "consistent_as_far_as_checked",
          "so a clean machine is not reported as needing reconciliation");
    check(out.contains("note"), "and the report says why that list is not a list of orphans");
    fs::remove_all(root);
}

void an_unfinished_build_is_what_needs_reconciling() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "eeeeeeee-0000-0000-0000-000000000005");
    // The record a killed dbictl leaves: its layer is right there, but nothing ever wrote a
    // terminal outcome, so only the machine can settle what happened.
    write_record(records / "e.imagerecord.json", "img-e", "eeeeeeee-0000-0000-0000-000000000005", "incomplete");

    const dbi::Json out = dbi::image::reconcile_images(records, store);
    check(out.at("unfinished_builds") == 1, "the unfinished build is counted");
    check(out.at("claimed_layers_missing") == 0, "its layer is present, so nothing is missing");
    check(out.at("verdict") == "needs_reconcile",
          "a build that never said how it ended still needs a person");
    fs::remove_all(root);
}

void reconcile_reports_an_unreadable_record_instead_of_throwing() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    fs::create_directories(records);
    { std::ofstream(records / "bad.imagerecord.json") << "{ not json"; }

    const dbi::Json out = dbi::image::reconcile_images(records, root / "store");
    check(out.at("records_read") == 1, "the file is still counted");
    check(out.at("records")[0].at("readable") == false, "and marked unreadable");
    check(out.at("verdict") == "needs_reconcile", "which is a reason to look, not to crash");
    fs::remove_all(root);
}

void a_missing_record_directory_is_an_answer_not_a_crash() {
    const fs::path root = temp_root();
    const dbi::Json out = dbi::image::reconcile_images(root / "nope", root / "store-nope");
    check(out.at("verdict") == "needs_reconcile", "a missing record directory needs reconciling");
    check(!out.at("problems").empty(), "and says so");
    fs::remove_all(root);
}

// The case the journal was built for, now wired into reconcile: a build that died before its
// ImageRecord was ever written. Comparing records against the machine can never mention it,
// because there is no record to compare - but the intent line is on disk.
void reconcile_finds_an_operation_that_left_no_record() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store);

    dbi::image::OperationRecord intent;
    intent.operation_id = "op-ghost";
    intent.kind = "image_build";
    intent.phase = "intent";
    intent.image_id = "img-ghost";
    intent.before = dbi::Json{{"planned_layer_id", "layer-planned-ghost"}};
    dbi::image::append_operation(records / "operations.jsonl", intent);

    const dbi::Json out = dbi::image::reconcile_images(records, store);
    const dbi::Json& ops = out.at("operations");
    check(ops.at("journal_present") == true, "the journal is found beside the records");
    check(ops.at("entries") == 1, "its one line is read");
    check(ops.at("without_a_record").size() == 1,
          "an operation with no image record is reported - the whole point of the journal");
    check(count_containing(ops.at("without_a_record"), "layer-planned-ghost") == 1,
          "and it carries the layer id the dead build meant to use");
    check(ops.at("started_but_never_finished").size() == 1,
          "it is also an operation that never wrote an outcome line");
    check(count_containing(out.at("problems"), "img-ghost") == 1, "which is a problem to look at");
    check(out.at("verdict") == "needs_reconcile", "so the machine needs reconciling");
    fs::remove_all(root);
}

void a_finished_operation_with_its_record_is_quiet() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "ffffffff-0000-0000-0000-000000000009");
    write_record(records / "f.imagerecord.json", "img-f", "ffffffff-0000-0000-0000-000000000009", "persisted");

    dbi::image::OperationRecord intent;
    intent.operation_id = "op-f";
    intent.kind = "image_build";
    intent.phase = "intent";
    intent.image_id = "img-f";
    dbi::image::append_operation(records / "operations.jsonl", intent);
    dbi::image::OperationRecord done = intent;
    done.phase = "outcome";
    done.outcome = "persisted";
    dbi::image::append_operation(records / "operations.jsonl", done);

    const dbi::Json out = dbi::image::reconcile_images(records, store);
    const dbi::Json& ops = out.at("operations");
    check(ops.at("entries") == 2, "both journal lines are read");
    check(ops.at("without_a_record").empty(), "an operation whose record exists is not reported");
    check(ops.at("started_but_never_finished").empty(), "nor is one that wrote its outcome");
    check(out.at("problems").empty(), "and nothing is a problem");
    check(out.at("verdict") == "consistent" || out.at("verdict") == "consistent_as_far_as_checked",
          "so a tidy machine is not reported as needing reconciliation");
    fs::remove_all(root);
}

void a_damaged_journal_line_is_reported_not_ignored() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    fs::create_directories(records);
    { std::ofstream(records / "operations.jsonl", std::ios::binary | std::ios::app) << "{\"kind\":\"dbi.op"; }

    const dbi::Json out = dbi::image::reconcile_images(records, root / "store");
    check(out.at("operations").at("skipped_lines") == 1, "the torn line is counted");
    check(count_containing(out.at("problems"), "could not be read") == 1,
          "and said out loud rather than silently dropped");
    fs::remove_all(root);
}

// Records claim storages and snapshots as well as layers, and until now reconcile looked only at
// layer directories: the service could have forgotten a storage while its layer sat there on disk
// and nothing would have said so. The registry is injected here so this is checkable without a
// CmService to talk to.
void reconcile_notices_a_storage_the_service_forgot() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "11111111-0000-0000-0000-00000000000a");

    dbi::image::ImageRecord record;
    record.image_id = "img-s";
    record.layer_id = "11111111-0000-0000-0000-00000000000a";
    record.outcome = "persisted";
    dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, record.layer_id, "");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "STORAGE-KEPT", "");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "storage-forgotten", "");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Snapshot, "snap-kept", "");
    dbi::image::write_image_record(records / "s.imagerecord.json", record);

    const dbi::Json service{{"read", true},
                            {"storages", {"storage-kept"}},
                            {"snapshots", {"snap-kept"}}};
    const dbi::Json out = dbi::image::reconcile_images(records, store, &service);
    const dbi::Json& row = out.at("records")[0];

    check(row.at("service_resources_present").size() == 2,
          "the storage and snapshot the service still has are present");
    check(row.at("service_resources_gone").size() == 1, "and the forgotten one is reported");
    check(count_containing(row.at("service_resources_gone"), "storage-forgotten") == 1,
          "by name - and matching is case-insensitive, since the record kept STORAGE-KEPT");
    check(count_containing(out.at("problems"), "img-s") == 1, "which is a problem on that record");
    check(out.at("verdict") == "needs_reconcile", "so the machine needs reconciling");
    check(out.at("service").at("read") == true, "and the report says the service was readable");
    fs::remove_all(root);
}

void an_unreadable_service_is_stated_rather_than_guessed() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "22222222-0000-0000-0000-00000000000b");

    dbi::image::ImageRecord record;
    record.image_id = "img-u";
    record.layer_id = "22222222-0000-0000-0000-00000000000b";
    record.outcome = "persisted";
    dbi::image::note_owned(record, dbi::image::ResourceKind::Layer, record.layer_id, "");
    dbi::image::note_owned(record, dbi::image::ResourceKind::Storage, "storage-unknown", "");
    dbi::image::write_image_record(records / "u.imagerecord.json", record);

    // A host where CmService could not be read: the storage is neither present nor proven gone.
    const dbi::Json service{{"read", false}, {"storages", dbi::Json::array()}, {"snapshots", dbi::Json::array()}};
    const dbi::Json out = dbi::image::reconcile_images(records, store, &service);

    check(out.at("service").at("read") == false, "the report says the service was not readable");
    check(out.at("service").contains("note"), "and explains what was therefore not compared");
    check(count_containing(out.at("problems"), "img-u") == 0,
          "a storage we could not look up is not called missing");
    // A review found that the unreadable case still put the storage in `gone` - and `gone` is the
    // field a cleanup would read. It needs its own bucket, not just a quiet verdict.
    check(out.at("records")[0].at("service_resources_gone").empty(),
          "and it does not land in `gone`, which is what a cleanup would act on");
    check(count_containing(out.at("records")[0].at("service_resources_unknown"), "storage-unknown") == 1,
          "it lands in `unknown` instead");
    check(out.at("verdict") == "consistent_as_far_as_checked",
          "not knowing is not 'wrong', but it is not plain 'consistent' either");
    check(out.at("comparison_complete") == false,
          "and the report says the comparison was incomplete");
    fs::remove_all(root);
}

// The guard the service buckets had and the layer comparison did not: if the store cannot be
// listed, every claimed layer would be reported gone. H-49 saw a restart take 15 experiment
// layers down to 2, so this is the field a cleanup would read on exactly the worst day.
void a_layer_store_that_cannot_be_read_does_not_condemn_every_layer() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    fs::create_directories(records);
    write_record(records / "g.imagerecord.json", "img-g", "99999999-0000-0000-0000-00000000000c", "persisted");

    const dbi::Json service{{"read", true}, {"storages_read", true}, {"snapshots_read", true},
                            {"storages", dbi::Json::array()}, {"snapshots", dbi::Json::array()}};
    // A store path that is not a directory at all.
    const dbi::Json out = dbi::image::reconcile_images(records, root / "no-such-store", &service);

    check(out.at("layer_store_read") == false, "the report says the store could not be listed");
    check(out.at("records")[0].at("layers_gone").empty(),
          "and no claimed layer is called gone on that basis");
    check(count_containing(out.at("records")[0].at("layers_unknown"), "99999999") == 1,
          "the claim is recorded as unknown instead");
    check(out.at("claimed_layers_missing") == 0, "so the missing count is not inflated");
    check(out.at("comparison_complete") == false, "and the comparison is marked incomplete");
    fs::remove_all(root);
}

// "incomplete" and "failed_unexpectedly" are different events and the record now says which.
//
// They used to be one value. An audit found two records in this repository both reading
// "incomplete" - one from a killed process, one from an exception thrown after the last save -
// and a later summary called them both kills. Anyone reading "incomplete" as "it died, wait and
// restart" was wrong half the time. Both are still unfinished; only the cause differs.
void an_exception_and_a_kill_are_not_the_same_outcome() {
    const fs::path root = temp_root();
    const fs::path records = root / "records";
    const fs::path store = root / "store";
    fs::create_directories(records);
    fs::create_directories(store / "aaaa1111-0000-0000-0000-00000000000d");
    fs::create_directories(store / "bbbb2222-0000-0000-0000-00000000000e");
    write_record(records / "killed.imagerecord.json", "img-killed",
                 "aaaa1111-0000-0000-0000-00000000000d", "incomplete");
    write_record(records / "threw.imagerecord.json", "img-threw",
                 "bbbb2222-0000-0000-0000-00000000000e", "failed_unexpectedly");

    const dbi::Json service{{"read", true}, {"storages_read", true}, {"snapshots_read", true},
                            {"storages", dbi::Json::array()}, {"snapshots", dbi::Json::array()}};
    const dbi::Json out = dbi::image::reconcile_images(records, store, &service);

    check(out.at("unfinished_builds") == 2, "both count as unfinished");
    check(out.at("finished_builds") == 0, "and neither as finished");
    std::vector<std::string> outcomes;
    for (const auto& row : out.at("records")) outcomes.push_back(row.value("outcome", std::string()));
    check(std::find(outcomes.begin(), outcomes.end(), "incomplete") != outcomes.end(),
          "the killed one still reads incomplete");
    check(std::find(outcomes.begin(), outcomes.end(), "failed_unexpectedly") != outcomes.end(),
          "and the one that threw says so, instead of hiding behind the same word");
    check(out.at("verdict") == "needs_reconcile", "either way a person has to look");
    fs::remove_all(root);
}

void ready_is_complete_but_does_not_hide_missing_resources() {
    const fs::path root = temp_root();
    const fs::path records = root / "records", store = root / "store";
    fs::create_directories(records); fs::create_directories(store);
    write_record(records / "ready.imagerecord.json", "img-ready", "aaaaaaaa-0000-0000-0000-000000000009", "ready");
    const dbi::Json service{{"read", true}, {"storages_read", true}, {"snapshots_read", true},
        {"storages", dbi::Json::array()}, {"snapshots", dbi::Json::array()}};
    const auto out = dbi::image::reconcile_images(records, store, &service);
    check(out.at("finished_builds") == 1 && out.at("unfinished_builds") == 0, "ready is a completed build");
    check(out.at("claimed_layers_missing") == 1 && out.at("verdict") == "needs_reconcile",
        "completed ready still reports its missing layer");
    fs::remove_all(root);
}

int main() {
    ready_is_complete_but_does_not_hide_missing_resources();
    an_exception_and_a_kill_are_not_the_same_outcome();
    a_layer_store_that_cannot_be_read_does_not_condemn_every_layer();
    reconcile_notices_a_storage_the_service_forgot();
    an_unreadable_service_is_stated_rather_than_guessed();
    reconcile_finds_an_operation_that_left_no_record();
    a_finished_operation_with_its_record_is_quiet();
    a_damaged_journal_line_is_reported_not_ignored();
    reconcile_finds_a_claimed_layer_that_is_gone();
    reconcile_does_not_call_the_machines_own_layers_orphans();
    an_unfinished_build_is_what_needs_reconciling();
    reconcile_reports_an_unreadable_record_instead_of_throwing();
    a_missing_record_directory_is_an_answer_not_a_crash();
    a_package_the_os_layer_also_lacks_does_not_fail_the_layer();
    a_package_the_layer_has_no_record_of_is_reported();
    the_edition_wildcard_is_not_counted_as_present();
    asking_for_no_packages_skips_the_section();
    a_layer_with_no_servicing_packages_directory_is_reported();
    a_missing_boot_file_is_named_once();
    a_boot_file_bigger_than_the_hosts_is_reported();
    a_difference_the_sample_check_already_found_is_not_counted_twice();
    a_file_the_os_layer_lacks_is_reported_without_failing_the_layer();
    the_host_comparison_says_which_kind_it_was();
    an_empty_host_root_does_not_look_like_a_clean_comparison();
    a_layer_directory_that_is_not_there_fails_before_anything_else();
    std::printf(failures == 0 ? "\nall verify checks passed\n" : "\n%d verify checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
