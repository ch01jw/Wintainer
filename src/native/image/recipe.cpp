#include "image/recipe.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace dbi::image {
namespace {

std::string lower(std::string_view value) {
    std::string out(value);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// The component folder name is
//   amd64_microsoft-windows-<edition>-config_<token>_<version>_none_<hash>
// so the version is the field between the public key token and "none".
std::string version_from_component(std::string_view component) {
    std::vector<std::string_view> fields;
    size_t start = 0;
    while (start <= component.size()) {
        const size_t cut = component.find('_', start);
        fields.push_back(component.substr(start, cut == std::string_view::npos ? std::string_view::npos : cut - start));
        if (cut == std::string_view::npos) break;
        start = cut + 1;
    }
    for (size_t i = 0; i + 1 < fields.size(); ++i) {
        if (fields[i + 1] == "none" && !fields[i].empty() && std::isdigit(static_cast<unsigned char>(fields[i][0]))) {
            return std::string(fields[i]);
        }
    }
    return {};
}

std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw Error("recipe_file_unreadable", "cannot open " + path_utf8(path));
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Returns the value of attribute `name` on the element that starts at `element_start`, or empty.
std::string attribute(std::string_view xml, size_t element_start, std::string_view name) {
    const size_t element_end = xml.find('>', element_start);
    if (element_end == std::string_view::npos) return {};
    const std::string_view element = xml.substr(element_start, element_end - element_start);
    const std::string needle = std::string(name) + "=\"";
    const size_t at = element.find(needle);
    if (at == std::string_view::npos) return {};
    const size_t value_start = at + needle.size();
    const size_t value_end = element.find('"', value_start);
    if (value_end == std::string_view::npos) return {};
    return std::string(element.substr(value_start, value_end - value_start));
}
}

std::vector<unsigned> parse_version(std::string_view version) {
    std::vector<unsigned> parts;
    size_t start = 0;
    while (start <= version.size()) {
        const size_t cut = version.find('.', start);
        const std::string_view field =
            version.substr(start, cut == std::string_view::npos ? std::string_view::npos : cut - start);
        unsigned value = 0;
        bool any = false;
        for (const char c : field) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return {};
            value = value * 10 + static_cast<unsigned>(c - '0');
            any = true;
        }
        if (!any) return {};
        parts.push_back(value);
        if (cut == std::string_view::npos) break;
        start = cut + 1;
    }
    return parts;
}

std::string newest_recipe_component(const std::vector<std::string>& folder_names, std::string_view edition_id) {
    // amd64 only: the recipe that builds an amd64 base image is the amd64 component. A wow64 or x86
    // sibling would parse the same way and silently produce the wrong input.
    const std::string prefix = "amd64_microsoft-windows-" + lower(edition_id) + "-config_";
    std::string best;
    std::vector<unsigned> best_version;
    for (const auto& name : folder_names) {
        const std::string lowered = lower(name);
        if (lowered.rfind(prefix, 0) != 0) continue;
        const std::vector<unsigned> version = parse_version(version_from_component(lowered));
        if (version.empty()) continue;
        if (best.empty() || version > best_version) {
            best = name;
            best_version = version;
        }
    }
    if (best.empty()) {
        throw Error("recipe_not_found",
                    "no amd64 " + std::string(edition_id) + "-config component with a readable version");
    }
    return best;
}

RecipeLocation find_recipe(const fs::path& windows_dir, std::string_view edition_id) {
    const fs::path winsxs = windows_dir / "WinSxS";
    std::error_code ec;
    if (!fs::is_directory(winsxs, ec)) {
        throw Error("recipe_store_missing", path_utf8(winsxs) + " is not a directory");
    }
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(winsxs, fs::directory_options::skip_permission_denied, ec)) {
        if (entry.is_directory(ec)) names.push_back(entry.path().filename().string());
    }
    RecipeLocation where;
    where.component = newest_recipe_component(names, edition_id);
    where.directory = winsxs / where.component;
    where.version = version_from_component(lower(where.component));
    where.config = where.directory / (std::string(edition_id) + ".xml");
    where.metadata = where.directory / "Metadata.json";
    where.adjustments = where.directory / "Adjustments.json";
    where.unattend = where.directory / "unattend_container.xml";
    return where;
}

RecipeLocation recipe_at(const fs::path& directory, std::string_view edition_id) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) {
        throw Error("recipe_directory_missing", path_utf8(directory) + " is not a directory");
    }
    RecipeLocation where;
    where.component = directory.filename().string();
    where.directory = directory;
    // A directory the caller named need not follow the WinSxS naming, so the version may not be
    // there to parse. Leaving it empty is honest; inventing one would end up in an ImageRecord.
    where.version = version_from_component(lower(where.component));
    where.config = directory / (std::string(edition_id) + ".xml");
    where.metadata = directory / "Metadata.json";
    where.adjustments = directory / "Adjustments.json";
    where.unattend = directory / "unattend_container.xml";
    return where;
}

std::vector<std::string> read_package_list(std::string_view xml) {
    const size_t list_start = xml.find("<PackageList");
    if (list_start == std::string_view::npos) {
        throw Error("recipe_no_package_list", "the recipe has no <PackageList> element");
    }
    const size_t list_end = xml.find("</PackageList>", list_start);
    if (list_end == std::string_view::npos) {
        throw Error("recipe_package_list_unterminated", "<PackageList> is not closed");
    }
    std::vector<std::string> packages;
    size_t at = list_start;
    while (true) {
        at = xml.find("<Package", at);
        if (at == std::string_view::npos || at > list_end) break;
        // "<PackageList" also starts with "<Package"; skip it rather than reading its attributes.
        const char next = at + 8 < xml.size() ? xml[at + 8] : '\0';
        if (next != ' ' && next != '\t' && next != '\r' && next != '\n' && next != '/' && next != '>') {
            at += 8;
            continue;
        }
        std::string name = attribute(xml, at, "name");
        if (name.empty()) {
            throw Error("recipe_package_without_name", "a <Package> element has no name attribute");
        }
        packages.push_back(std::move(name));
        at += 8;
    }
    if (packages.empty()) {
        // An empty list is never what the caller meant: containerworker would refuse it outright, and
        // a list that silently lost its entries is the failure this whole reader exists to prevent.
        throw Error("recipe_package_list_empty", "<PackageList> names no packages");
    }
    return packages;
}

Recipe read_recipe(const RecipeLocation& where) {
    std::error_code ec;
    for (const auto& [what, path] : {std::pair{"config", where.config},
                                     std::pair{"metadata", where.metadata},
                                     std::pair{"adjustments", where.adjustments}}) {
        if (!fs::is_regular_file(path, ec)) {
            throw Error("recipe_file_missing", std::string(what) + " is missing: " + path_utf8(path));
        }
    }
    Recipe recipe;
    recipe.where = where;
    recipe.packages = read_package_list(read_text(where.config));
    return recipe;
}

std::string package_list_argument(const std::vector<std::string>& packages) {
    if (packages.empty()) {
        throw Error("package_list_empty", "containerworker refuses an empty -packageList");
    }
    std::string out;
    for (const auto& name : packages) {
        if (name.find(';') != std::string::npos) {
            // A name containing the separator would split into two entries the service then cannot
            // find, and the build would fail minutes later for a reason nothing records.
            throw Error("package_name_has_separator", "package name contains ';': " + name);
        }
        if (!out.empty()) out.push_back(';');
        out += name;
    }
    return out;
}
}
