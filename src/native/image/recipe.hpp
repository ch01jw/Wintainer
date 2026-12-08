#pragma once
#include "common/platform.hpp"

// The container recipe: the per-edition inputs the servicing stack uses when it builds a base image
// layer. Everything here comes from the host's own files, which is the point - the product reuses the
// installed OS rather than carrying an image of its own.
//
// Where it lives (observed, 26200.9457): a WinSxS component named
//   amd64_microsoft-windows-<edition>-config_31bf3856ad364e35_<version>_none_<hash>\
// holding four files, of which three matter here:
//   Professional.xml      624 B   <ContainerConfig><PackageList> - what to install
//   Metadata.json         926 B   the LayerMetadata document, BOM-less UTF-16LE
//   Adjustments.json   54,989 B   handed to CmsServicingAdjustLayer after the worker
//   unattend_container.xml        first-boot answer file (not used by the build itself)
//
// Do not confuse the recipe's Professional.xml with C:\Windows\Professional.xml: the latter is a
// 25 KB offline-servicing unattend for the edition and has no ContainerConfig in it.
namespace dbi::image {

struct RecipeLocation {
    fs::path directory;     // the component directory
    std::string component;  // its folder name, which carries the version
    std::string version;    // 10.0.26100.9457, parsed out of the folder name
    fs::path config;        // <edition>.xml
    fs::path metadata;      // Metadata.json
    fs::path adjustments;   // Adjustments.json
    fs::path unattend;      // unattend_container.xml, if present
};

struct Recipe {
    RecipeLocation where;
    // Package names exactly as the recipe lists them, in recipe order. The first is the edition token
    // (Microsoft-Windows-*Edition); containerworker substitutes the running edition for the '*'.
    std::vector<std::string> packages;
};

// Component folder names sort by version, not lexically: 10.0.26100.9457 must beat 10.0.26100.9168.
// Returns a sortable key, and a version that fails to parse sorts below every one that parses.
std::vector<unsigned> parse_version(std::string_view version);

// Picks the component folder with the highest version among those named for this edition. The caller
// passes the directory listing so this stays testable without a WinSxS to read.
//
// Throws Error("recipe_not_found") when no candidate matches, so a caller never silently builds with a
// recipe meant for another edition.
std::string newest_recipe_component(const std::vector<std::string>& folder_names, std::string_view edition_id);

// Locates the recipe on this host. windows_dir is normally C:\Windows; edition_id is the EditionID
// value from HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion ("Professional").
RecipeLocation find_recipe(const fs::path& windows_dir, std::string_view edition_id);

// The same location, from a directory named outright instead of searched for under WinSxS.
//
// A build has to be able to fail on purpose. The gate asks what happens when package installation
// fails, and with the recipe always read from the host's own WinSxS there was no way to ask for a
// package that cannot be installed - the alternative was swapping in a rigged containerworker.exe,
// which would only prove that our substitute fails. This also covers the ordinary case of building
// from a recipe that is not the running host's.
RecipeLocation recipe_at(const fs::path& directory, std::string_view edition_id);

// Reads <ContainerConfig><PackageList><Package name="..."/> out of the recipe's XML.
//
// This is a narrow reader for one known document, not an XML parser: it looks for the PackageList
// element and takes the name attribute of each Package inside it. Anything it cannot read is an error
// rather than an empty list, because an empty package list silently produces a layer with nothing in
// it and the failure would only show up four minutes later in CBS.
std::vector<std::string> read_package_list(std::string_view xml);

// Reads the whole recipe. Throws if any required file is missing or the package list is empty.
Recipe read_recipe(const RecipeLocation& where);

// The -packageList argument for containerworker: the names joined with ';'.
//
// The separator is not ours to choose - CCbsStringArray::LoadFromStringList splits on a literal L";"
// (code, H-35). A caller that puts this on a command line through a shell must quote it, or the shell
// eats the ';' and only the first package is installed.
std::string package_list_argument(const std::vector<std::string>& packages);
}
