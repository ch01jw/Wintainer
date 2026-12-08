#include "image/verify.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cwchar>
#include <fstream>

namespace dbi::image {
namespace {

// The files the OS layer and ours both carry, chosen because they are large, always present, and from
// three different parts of the image: the kernel, a core DLL and a shell binary.
constexpr std::array<const wchar_t*, 3> kSampleFiles{
    L"Windows\\System32\\ntoskrnl.exe",
    L"Windows\\System32\\kernel32.dll",
    L"Windows\\explorer.exe",
};

// The hives a finished layer has. COMPONENTS is called out separately: the install writes the whole
// component store into it, so a layer whose install died leaves it at a few kilobytes.
constexpr std::array<const wchar_t*, 6> kHives{
    L"SOFTWARE", L"SYSTEM", L"COMPONENTS", L"SAM", L"SECURITY", L"DEFAULT",
};

// The boot files a finished layer holds. Measured, not guessed: a probe of our layer 9a103af1 and
// the OS's 4ca86141 found these ten present in both, at identical byte sizes (H-77).
//
// They are NOT all real files. Five hold their own bytes in the layer - the four under EFI\ and
// BCD-Template - and five are placeholders like the rest of the OS tree: both bootmgfw copies under
// Windows\, bootmgr.efi, winload.efi, winresume.efi and ntoskrnl.exe. WHO writes the EFI copies is
// unknown; an earlier version of this comment credited AdjustLayer, which no observation supports
// (H-27 ties boot mirroring to CmService's SpecializationLayer, not to AdjustLayer).
constexpr std::array<const wchar_t*, 10> kBootFiles{
    L"EFI\\Microsoft\\Boot\\bootmgfw.efi", L"EFI\\Microsoft\\Boot\\BCD",
    L"EFI\\Microsoft\\Boot\\BCD.LOG",      L"EFI\\Boot\\bootx64.efi",
    L"Windows\\Boot\\EFI\\bootmgfw.efi",   L"Windows\\Boot\\EFI\\bootmgr.efi",
    L"Windows\\System32\\winload.efi",     L"Windows\\System32\\winresume.efi",
    L"Windows\\System32\\ntoskrnl.exe",    L"Windows\\System32\\config\\BCD-Template",
};

// Absent from our layer AND from the OS's. Requiring them would call a good layer broken; not
// recording them would leave the next reader to rediscover that their absence is expected.
//
// Two different sources, and the difference matters. The four marked (H-71) are paths the firmware
// was observed asking for and being refused with 80070002 while the platform booted anyway. The
// other two came out of our own probe: they are simply absent from both layers, and nothing says
// the firmware looks for them at all. H-71 lists four more refused paths that are NOT here
// (EFI\Microsoft\Boot\Policies, SkuSiPolicy.p7b, ATPSiPolicy.p7b, VbsSiPolicy.p7b) because the probe
// did not cover them - this array is the probe's result, not H-71's list.
constexpr std::array<const wchar_t*, 6> kBootFilesAbsentInBoth{
    L"bootmgr",                                   // probe only
    L"Boot\\BCD",                                 // probe only
    L"EFI\\Microsoft\\Recovery\\BCD",             // H-71
    L"EFI\\Microsoft\\Boot\\SecureBootPolicy.p7b",// H-71
    L"EFI\\Microsoft\\Boot\\SiPolicy.p7b",        // H-71
    L"Windows\\System32\\PlatformManifest",       // H-71
};

// Packages the recipe names that NO layer records - not ours and not the OS's own.
//
// Measured 2026-10-02 (L1, 26200.9457): the recipe's unmodified PackageList asks for
// Microsoft-Windows-Client-LanguagePack-Package, and Windows\servicing\Packages inside the OS's own
// layer 4ca86141 has zero files matching "LanguagePack" - as does ours. The host, by contrast, has
// Microsoft-Windows-Client-LanguagePack-Package-Wrapper~...~ko-KR~..., so the name exists but is
// recorded differently and the container build does not carry it.
//
// This is the same shape as migration.xml in kWinSxSNames: requiring it would fail a layer the OS
// itself produced. Reporting it in its own bucket keeps the H-83 hole closed - a name that is
// genuinely bogus still fails - without calling a good layer broken.
//
// Unknown: whether CBS resolves this name to the -Wrapper package and skips it for a container, or
// never resolves it at all. Nobody read the CBS log.
constexpr std::array<const wchar_t*, 1> kPackagesAbsentFromTheOsLayerToo{
    L"Microsoft-Windows-Client-LanguagePack-Package",
};

// What WinSxS still holds besides the component directories once a build has settled.
//
// migration.xml and pending.xml are deliberately NOT here: they exist while the install is running and
// are gone afterwards. The layer the OS built does not have them either, so requiring them would call
// a good layer broken - which is exactly what the first run of this verifier did.
constexpr std::array<const wchar_t*, 5> kWinSxSNames{
    L"Catalogs", L"InstallTemp", L"Manifests", L"SettingsManifests", L"Temp",
};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool is_placeholder(DWORD attributes) {
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// The Windows Container Isolation filter's own tag. A file carrying it names the host file it stands
// for instead of holding bytes; that is the mechanism the whole product rests on, so the verifier
// looks for it by number rather than inferring it from an attribute bit.
constexpr unsigned long kReparseTagWci = 0x80000018;  // IO_REPARSE_TAG_WCI
constexpr unsigned long kReparseTagWci1 = 0x90001018; // IO_REPARSE_TAG_WCI_1

std::string reparse_tag_name(unsigned long tag) {
    switch (tag) {
        case kReparseTagWci: return "WCI";
        case kReparseTagWci1: return "WCI_1";
        case 0xA000001Cul: return "SYMLINK";
        case 0xA0000003ul: return "MOUNT_POINT";
        case 0: return "";
        default: return "other";
    }
}

// What the file costs this volume. A file whose bytes live on the host occupies no clusters here, so
// this is the number that separates "the layer references the host" from "the layer copied Windows".
Json allocated_bytes(const fs::path& path) {
    DWORD high = 0;
    const DWORD low = GetCompressedFileSizeW(path.c_str(), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return Json(nullptr);
    return Json((static_cast<unsigned long long>(high) << 32) | low);
}

// The attributes a directory enumeration reports, which is not what GetFileAttributesExW reports.
//
// This matters and cost us a wrong fact: GetFileAttributesExW passes through the container filter and
// hands back the attributes of the file the placeholder stands for, so a WCI placeholder looks like an
// ordinary Archive file (0x2020). The enumeration shows what is actually on this volume - 0x3620,
// Sparse + ReparsePoint + Offline. The placeholder question has to be answered from this one.
struct FindFacts {
    bool found = false;
    unsigned long attributes = 0;
    unsigned long reparse_tag = 0;
};

FindFacts find_facts(const fs::path& path) {
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileW(path.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return {};
    FindClose(search);
    FindFacts facts;
    facts.found = true;
    facts.attributes = found.dwFileAttributes;
    if ((found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) facts.reparse_tag = found.dwReserved0;
    return facts;
}

unsigned long reparse_tag_of(const fs::path& path) { return find_facts(path).reparse_tag; }

Json file_facts(const fs::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return Json{{"present", false}, {"last_error", GetLastError()}};
    }
    const unsigned long long size =
        (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    const FindFacts listed = find_facts(path);
    // The enumeration's attributes decide, not the query's: see find_facts.
    const unsigned long raw = listed.found ? listed.attributes : data.dwFileAttributes;
    Json facts{{"present", true},
               {"size", size},
               {"allocated", allocated_bytes(path)},
               {"attributes", static_cast<uint32_t>(raw)},
               {"attributes_through_filter", static_cast<uint32_t>(data.dwFileAttributes)},
               {"placeholder", is_placeholder(raw)},
               {"sparse", (raw & FILE_ATTRIBUTE_SPARSE_FILE) != 0},
               {"offline", (raw & FILE_ATTRIBUTE_OFFLINE) != 0}};
    if (listed.reparse_tag != 0) {
        facts["reparse_tag"] = hex_code(listed.reparse_tag);
        facts["reparse_tag_name"] = reparse_tag_name(listed.reparse_tag);
    }
    // Held on the host when the file claims bytes but occupies no clusters here. This is true of a WCI
    // placeholder and of a file the filter has otherwise left behind, and it is what we actually want
    // to know - the tag is how, this is whether.
    if (facts["allocated"].is_number()) {
        facts["bytes_on_this_volume"] = facts["allocated"].get<unsigned long long>() != 0;
    }
    return facts;
}

// Reads the first bytes without hydrating a placeholder: FILE_FLAG_OPEN_NO_RECALL asks the filter to
// leave it where it is. A read that cannot be served that way fails, and that is the answer we want.
Json read_signature(const fs::path& path, bool allow_hydration) {
    const DWORD flags = allow_hydration ? 0u : FILE_FLAG_OPEN_NO_RECALL;
    const Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, flags, nullptr));
    if (!file) return Json{{"read", false}, {"last_error", GetLastError()}};
    unsigned char head[2]{};
    DWORD got = 0;
    if (!ReadFile(file.get(), head, sizeof(head), &got, nullptr) || got < 2) {
        return Json{{"read", false}, {"last_error", GetLastError()}};
    }
    return Json{{"read", true}, {"mz", head[0] == 'M' && head[1] == 'Z'}};
}

Json hive_facts(const fs::path& path) {
    Json out = file_facts(path);
    if (!out.value("present", false)) return out;
    std::ifstream file(path, std::ios::binary);
    char magic[4]{};
    if (file && file.read(magic, 4)) {
        out["regf"] = magic[0] == 'r' && magic[1] == 'e' && magic[2] == 'g' && magic[3] == 'f';
    } else {
        out["regf"] = false;
        out["unreadable"] = true;
    }
    return out;
}
}

VerifyResult verify_layer(const VerifyOptions& options) {
    VerifyResult result;
    std::vector<std::string> problems;
    const auto problem = [&](std::string text) { problems.push_back(std::move(text)); };

    std::error_code ec;
    Json report{{"kind", "dbi.layer_verification"},
                // Sealed evidence is compared across months, so a report that simply lacks a
                // section has to be distinguishable from one whose section was empty. 2 added
                // boot_files; 3 adds packages. A review caught this rule being broken by the very
                // change that added packages.
                {"schema_version", 3},
                {"tool_version", tool_version},
                {"layer_files", path_utf8(options.layer_files)},
                {"checked_at", utc_now()},
                {"read_samples", options.read_samples}};

    if (!fs::is_directory(options.layer_files, ec)) {
        problem("the layer's Files directory does not exist");
        report["problems"] = problems;
        result.report = report;
        result.problems = problems;
        return result;
    }

    // 1 - the OS files are placeholders that carry the host's size.
    Json samples = Json::array();
    for (const auto* relative : kSampleFiles) {
        Json entry{{"path", utf8(relative)}};
        entry["layer"] = file_facts(options.layer_files / relative);
        entry["host"] = file_facts(options.host_root / relative);
        if (!entry["layer"].value("present", false)) {
            problem(std::string("missing in the layer: ") + utf8(relative));
        } else {
            if (!entry["layer"].value("placeholder", false)) {
                // Not fatal, and worth saying plainly: a finished layer's OS files are placeholders,
                // but a few are real - the EFI boot copies that AdjustLayer writes, for instance. An
                // earlier version of this check read the attributes through the filter and called
                // every placeholder "materialised", which produced a fact that had to be withdrawn.
                entry["note"] = "not a placeholder: this file holds its own bytes in the layer";
            }
            if (entry["host"].value("present", false) &&
                entry["layer"].value("size", 0ull) != entry["host"].value("size", 0ull)) {
                problem(std::string("size differs from the host's: ") + utf8(relative));
            }
        }
        if (options.read_samples && entry["layer"].value("present", false)) {
            entry["signature"] = read_signature(options.layer_files / relative, true);
            if (!entry["signature"].value("mz", false)) {
                problem(std::string("not a PE image when read: ") + utf8(relative));
            }
        }
        samples.push_back(std::move(entry));
    }
    report["sample_files"] = samples;

    // 2 - the guest hives.
    Json hives = Json::object();
    const fs::path config = options.layer_files / L"Windows\\System32\\config";
    for (const auto* name : kHives) {
        Json facts = hive_facts(config / name);
        if (!facts.value("present", false)) {
            problem(std::string("hive missing: ") + utf8(name));
        } else if (!facts.value("regf", false)) {
            problem(std::string("hive is not a registry file: ") + utf8(name));
        }
        hives[utf8(name)] = std::move(facts);
    }
    // A COMPONENTS hive still at nucleus size means the install never committed the component store.
    const unsigned long long components = hives.contains("COMPONENTS")
                                              ? hives["COMPONENTS"].value("size", 0ull)
                                              : 0ull;
    report["hives"] = hives;
    report["components_hive_bytes"] = components;
    if (components < 1024ull * 1024ull) {
        problem("the COMPONENTS hive is under 1 MB: the install did not commit the component store");
    }

    // 3 - WinSxS: the component directories plus the five names the view and the install leave.
    const fs::path winsxs = options.layer_files / L"Windows\\WinSxS";
    Json sxs{{"present", fs::is_directory(winsxs, ec)}};
    if (!sxs.value("present", false)) {
        problem("Windows\\WinSxS is missing");
    } else {
        unsigned components_seen = 0;
        unsigned placeholders = 0;
        unsigned sampled = 0;
        std::vector<std::string> missing_names;
        for (const auto& entry : fs::directory_iterator(winsxs, fs::directory_options::skip_permission_denied, ec)) {
            const std::wstring name = entry.path().filename().wstring();
            const bool is_component = name.rfind(L"amd64_", 0) == 0 || name.rfind(L"wow64_", 0) == 0 ||
                                      name.rfind(L"x86_", 0) == 0 || name.rfind(L"msil_", 0) == 0;
            if (!is_component) continue;
            ++components_seen;
            if (sampled < options.sample_components) {
                ++sampled;
                WIN32_FILE_ATTRIBUTE_DATA data{};
                if (GetFileAttributesExW(entry.path().c_str(), GetFileExInfoStandard, &data) &&
                    is_placeholder(data.dwFileAttributes)) {
                    ++placeholders;
                }
            }
        }
        for (const auto* name : kWinSxSNames) {
            if (!fs::exists(winsxs / name, ec)) missing_names.emplace_back(utf8(name));
        }
        sxs["component_directories"] = components_seen;
        sxs["sampled"] = sampled;
        sxs["sampled_placeholders"] = placeholders;
        sxs["missing_expected_names"] = missing_names;
        if (components_seen < 1000) {
            problem("WinSxS holds fewer than 1000 component directories: the install did not finish");
        }
        if (!missing_names.empty()) {
            problem("WinSxS is missing names a finished layer has: " +
                    [&] { std::string s; for (const auto& n : missing_names) { if (!s.empty()) s += ", "; s += n; } return s; }());
        }
    }
    report["winsxs"] = sxs;

    // 4 - the boot files. The firmware reads bootmgfw.efi and the BCD out of the layer before the
    // guest OS exists (H-71), so a layer missing them cannot boot however healthy the rest looks.
    Json boot{{"present", Json::array()},
              {"missing", Json::array()},
              {"could_not_check", Json::array()},
              {"size_differs", Json::array()},
              {"host_root", path_utf8(options.host_root)}};
    for (const auto* relative : kBootFiles) {
        Json facts = file_facts(options.layer_files / relative);
        facts["path"] = utf8(relative);
        if (!facts.value("present", false)) {
            // "We could not look" is not "it is not there". file_facts reports ACCESS_DENIED the same
            // way it reports a missing file, and the layer tree is TrustedInstaller's (H-14), so a
            // verifier run without the right token would otherwise report ten missing boot files.
            const unsigned long error = facts.value("last_error", 0ul);
            const bool really_absent = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
            problem(std::string(really_absent ? "boot file missing from the layer: "
                                              : "boot file could not be checked: ") +
                    utf8(relative) + (really_absent ? "" : " (error " + std::to_string(error) + ")"));
            boot[really_absent ? "missing" : "could_not_check"].push_back(std::move(facts));
            continue;
        }
        // Say which comparison this is, because one of the three cannot fail.
        //
        // Measured (2026-10-02, L1): for a placeholder, FindFirstFileW and GetFileAttributesExW
        // report the SAME size, and it is the host file's size - ntoskrnl.exe reads 13,104,632 from
        // both APIs in the layer and 13,104,632 on the host. That is the point of a placeholder, so
        // holding a placeholder's size against the host's compares the host's number with itself.
        // Only a file that carries its own bytes can disagree.
        const Json host = file_facts(options.host_root / relative);
        const bool has_counterpart = host.value("present", false);
        const bool placeholder = facts.value("placeholder", false);
        facts["host_comparison"] = !has_counterpart ? "no_host_counterpart"
                                   : placeholder    ? "tautological_the_placeholder_carries_the_host_size"
                                                    : "meaningful";
        if (has_counterpart && !placeholder && host.value("size", 0ull) != facts.value("size", 0ull)) {
            // Section 1 already holds the sample files against the host; don't count one difference
            // twice just because a path is in both lists.
            const bool already_sampled =
                std::any_of(kSampleFiles.begin(), kSampleFiles.end(),
                            [&](const wchar_t* s) { return std::wcscmp(s, relative) == 0; });
            if (!already_sampled) {
                problem(std::string("boot file differs in size from the host's: ") + utf8(relative));
            }
            boot["size_differs"].push_back(utf8(relative));
        }
        boot["present"].push_back(std::move(facts));
    }
    Json unexpected = Json::array();
    Json unexpected_unknown = Json::array();
    for (const auto* relative : kBootFilesAbsentInBoth) {
        const Json facts = file_facts(options.layer_files / relative);
        if (facts.value("present", false)) {
            unexpected.push_back(utf8(relative));
        } else {
            const unsigned long error = facts.value("last_error", 0ul);
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                // Same trap as above, quieter: without this, access denied reads as "absent as
                // expected" and the report looks identical to a healthy one.
                unexpected_unknown.push_back(Json{{"path", utf8(relative)}, {"last_error", error}});
            }
        }
    }
    // Not a problem: finding one would mean this layer has MORE than the OS's, which is worth
    // reporting but is not a reason to call it broken.
    boot["present_though_absent_in_the_os_layer"] = unexpected;
    boot["absence_could_not_be_confirmed"] = unexpected_unknown;
    report["boot_files"] = boot;

    // 5 - the packages the recipe asked for.
    //
    // Measured before it was written (2026-10-02, L1): a finished layer carries
    // Windows\servicing\Packages with ~2,006 files named <PackageName>~<key>~<arch>~~<version>.mum
    // and .cat. Each of the recipe's real packages has entries there; the deliberately bogus name
    // from the H-83 run has none, in our layer and in the OS's alike.
    //
    // That is the whole check, and it is worth having because containerworker returns 0x00000000
    // for a name it cannot resolve (H-83). Without this, a typo in the recipe produces a layer
    // missing that package and every other check here still passes.
    if (options.expected_packages.empty()) {
        report["packages"] = Json{{"checked", false}, {"why", "no recipe was given (--recipe-dir)"}};
    }
    if (!options.expected_packages.empty()) {
        const fs::path packages_dir = options.layer_files / L"Windows\\servicing\\Packages";
        Json packages{{"directory", path_utf8(packages_dir)},
                      {"found", Json::array()},
                      {"missing", Json::array()},
                      {"could_not_check", Json::array()},
                      {"not_checked", Json::array()},
                      {"absent_from_the_os_layer_too", Json::array()}};
        std::vector<std::string> names;
        std::error_code pkg_ec;
        // Section 4 above already learned this and section 5 un-learned it: the layer tree belongs
        // to TrustedInstaller (H-14), so a verify run with a weaker token gets ACCESS_DENIED and
        // would otherwise report every package the recipe names as missing from the layer - a
        // false statement in sealed evidence. Listing failure is not absence.
        const bool dir_present = fs::is_directory(packages_dir, pkg_ec);
        const bool dir_unreadable = static_cast<bool>(pkg_ec) && pkg_ec != std::errc::no_such_file_or_directory;
        std::error_code walk_pkg_ec;
        if (dir_present) {
            auto it = fs::directory_iterator(packages_dir, fs::directory_options::skip_permission_denied,
                                             walk_pkg_ec);
            for (; !walk_pkg_ec && it != fs::directory_iterator(); it.increment(walk_pkg_ec)) {
                names.push_back(lower(path_utf8(it->path().filename())));
            }
        }
        const bool listed = dir_present && !walk_pkg_ec;
        packages["directory_present"] = dir_present;
        packages["listed"] = listed;
        if (!dir_present && dir_unreadable) {
            packages["why"] = "the directory could not be opened";
            problem("Windows\\servicing\\Packages could not be read: which packages went in is unknown");
        } else if (!dir_present) {
            problem("Windows\\servicing\\Packages is missing: cannot tell which packages went in");
        } else if (!listed) {
            packages["why"] = "the directory could not be listed";
            problem("Windows\\servicing\\Packages could not be listed: which packages went in is unknown");
        }
        {
            packages["files"] = names.size();
            for (const auto& wanted : options.expected_packages) {
                // The edition token is a wildcard the worker expands at install time, so we do not
                // know what to look for. Saying so beats quietly counting it as present.
                if (wanted.find('*') != std::string::npos) {
                    packages["not_checked"].push_back(
                        Json{{"package", wanted}, {"why", "the recipe leaves a wildcard for the worker to expand"}});
                    continue;
                }
                const std::string needle = lower(wanted) + "~";
                const bool present = std::any_of(names.begin(), names.end(), [&](const std::string& n) {
                    return n.rfind(needle, 0) == 0;
                });
                if (!listed) {
                    // We never got a list to look in. Saying nothing about this package is the
                    // only honest answer.
                    packages["could_not_check"].push_back(wanted);
                    continue;
                }
                if (present) {
                    packages["found"].push_back(wanted);
                    continue;
                }
                const bool known_absent =
                    std::any_of(kPackagesAbsentFromTheOsLayerToo.begin(),
                                kPackagesAbsentFromTheOsLayerToo.end(),
                                [&](const wchar_t* k) { return lower(utf8(k)) == lower(wanted); });
                if (known_absent) {
                    // The OS's own layer does not have it either, so its absence says nothing about
                    // this build. Reported, not counted against the layer.
                    packages["absent_from_the_os_layer_too"].push_back(wanted);
                    continue;
                }
                packages["missing"].push_back(wanted);
                problem("the recipe asked for a package the layer has no record of: " + wanted);
            }
        }
        packages["checked"] = true;
        report["packages"] = packages;
    }

    // 6 - the footprint. The product's claim is that a layer reuses the host's OS files instead of
    // copying them, and that claim is one subtraction: what the files say they weigh against what
    // they occupy on this volume. A layer that copied Windows would show the two numbers equal.
    if (options.measure_footprint) {
        unsigned long long logical = 0, allocated = 0, files = 0, host_backed = 0, wci_tagged = 0;
        std::error_code walk_ec;
        auto it = fs::recursive_directory_iterator(
            options.layer_files, fs::directory_options::skip_permission_denied, walk_ec);
        for (; it != fs::recursive_directory_iterator(); it.increment(walk_ec)) {
            if (walk_ec) { walk_ec.clear(); continue; }
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) continue;
            ++files;
            const auto size = it->file_size(entry_ec);
            if (!entry_ec) logical += size;
            DWORD high = 0;
            const DWORD low = GetCompressedFileSizeW(it->path().c_str(), &high);
            if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) continue;
            const unsigned long long on_disk = (static_cast<unsigned long long>(high) << 32) | low;
            allocated += on_disk;
            if (on_disk == 0 && size != 0) ++host_backed;
            const unsigned long tag = reparse_tag_of(it->path());
            if (tag == kReparseTagWci || tag == kReparseTagWci1) ++wci_tagged;
        }
        Json footprint{{"files", files},
                       {"logical_bytes", logical},
                       {"allocated_bytes", allocated},
                       {"files_with_no_bytes_here", host_backed},
                       {"files_with_wci_tag", wci_tagged}};
        if (logical > 0) {
            footprint["allocated_share"] =
                static_cast<double>(allocated) / static_cast<double>(logical);
        }
        report["footprint"] = footprint;
        if (files > 0 && allocated >= logical && logical > 1024ull * 1024 * 1024) {
            problem("the layer occupies as much as it claims: these are copies, not host references");
        }
    }

    report["problems"] = problems;
    result.report = report;
    result.problems = problems;
    result.ok = problems.empty();
    report["ok"] = result.ok;
    result.report = report;
    return result;
}
}
