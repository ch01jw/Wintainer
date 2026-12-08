// LayerMetadata invariants. The encoding rule here cost a lab run to find and is invisible at the call
// site: CmService answers 0x8007000D for every encoding but UTF-16LE without a BOM, with no further
// detail, so the tests state the rule in bytes.
#include "image/layer_metadata.hpp"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

dbi::image::LayerMetadataOptions sample() {
    dbi::image::LayerMetadataOptions options;
    options.layer_id = "7a10d65e-ae2e-4537-bf68-2fd1c6b44da7";
    options.wcifs_layer_id = "b44a4529-d3d3-4896-828c-6997cf98bbf0";
    return options;
}

bool contains(const std::vector<unsigned char>& bytes, const std::vector<unsigned char>& needle) {
    if (needle.size() > bytes.size()) return false;
    for (size_t i = 0; i + needle.size() <= bytes.size(); ++i) {
        if (std::equal(needle.begin(), needle.end(), bytes.begin() + static_cast<ptrdiff_t>(i))) return true;
    }
    return false;
}

std::string decode_utf16le(const std::vector<unsigned char>& bytes) {
    std::wstring wide;
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        wide.push_back(static_cast<wchar_t>(bytes[i] | (bytes[i + 1] << 8)));
    }
    return dbi::utf8(wide);
}

dbi::fs::path scratch_dir() {
    wchar_t buffer[MAX_PATH]{};
    GetTempPathW(MAX_PATH, buffer);
    return dbi::fs::path(buffer) / L"dbi-layer-tests";
}

void encoding_is_utf16le_without_a_bom() {
    const dbi::image::LayerJson document = dbi::image::LayerJson{{"Version", 1}};
    const std::vector<unsigned char> bytes = dbi::image::encode_layer_metadata(document);
    check(!bytes.empty(), "encoded document is not empty");
    check(bytes.size() >= 2 && bytes[0] == '{' && bytes[1] == 0, "starts with '{' as UTF-16LE, no BOM");
    check(bytes.size() % 2 == 0, "byte count is even");
    // A BOM anywhere, not just at the front: the service reads the whole file as wide characters.
    bool bom = false;
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        if (bytes[i] == 0xFF && bytes[i + 1] == 0xFE) bom = true;
    }
    check(!bom, "no U+FEFF anywhere in the encoded document");
    check(!(bytes.size() >= 2 && bytes[bytes.size() - 2] == 0 && bytes[bytes.size() - 1] == 0),
          "no trailing NUL unit");
    const std::string text = document.dump();
    check(bytes.size() == text.size() * 2, "two bytes per ASCII character");
}

void non_bmp_becomes_a_surrogate_pair() {
    // U+1F600. Nothing we send should contain one, but if a caller ever puts a name in the document the
    // encoder must not silently truncate it.
    const dbi::image::LayerJson document = dbi::image::LayerJson{{"LayerId", "\xF0\x9F\x98\x80"}};
    const std::vector<unsigned char> bytes = dbi::image::encode_layer_metadata(document);
    check(contains(bytes, {0x3D, 0xD8, 0x00, 0xDE}), "non-BMP becomes a little-endian surrogate pair");
}

void encoding_round_trips() {
    const dbi::image::LayerJson document = dbi::image::layer_metadata(sample());
    const std::vector<unsigned char> bytes = dbi::image::encode_layer_metadata(document);
    const dbi::image::LayerJson back = dbi::image::LayerJson::parse(decode_utf16le(bytes));
    check(back == document, "the encoded bytes parse back to the same document");
}

void key_order_is_what_we_wrote() {
    // nlohmann::json would sort these alphabetically; ordered_json does not. The service's own stored
    // value starts with Version, and we have no way to tell a reordering apart from an encoding mistake
    // if it ever matters, so the order is pinned here.
    const std::string text = dbi::image::layer_metadata(sample()).dump();
    check(text.rfind("{\"Version\":1,\"EncryptedFileSystemSupport\":", 0) == 0,
          "keys come out in the order we declared them");
}

void document_has_the_keys_the_service_knows() {
    const dbi::image::LayerJson document = dbi::image::layer_metadata(sample());
    check(dbi::image::unknown_layer_metadata_keys(document).empty(), "generated document has no unknown key");
    check(dbi::image::missing_layer_metadata_keys(document).empty(), "generated document has every known key");
    check(document.size() == dbi::image::layer_metadata_keys().size(), "every known key is present");
    check(document["LayeringMode"] == "Wcifs", "layering mode is Wcifs");
    check(document["WcifsConfiguration"]["LayerDescriptors"][0]["Path"] == "%SYSTEMDRIVE%",
          "the wcifs descriptor layers over the host system drive");
    check(document["WcifsConfiguration"]["LayerDescriptors"][0]["LayerId"] == sample().wcifs_layer_id,
          "the wcifs descriptor keeps its own id");
    check(document["LayerId"] == sample().layer_id, "content id is ours");
    check(document["OverlayDirectories"].size() == 2, "both overlay directories are listed");
    check(document["OverlayDirectories"][0]["RelativePath"] == "Windows\\Servicing\\Packages",
          "servicing packages is an overlay directory");
}

void unknown_and_missing_keys_are_reported() {
    dbi::image::LayerJson document = dbi::image::layer_metadata(sample());
    document["OverlayDirectory"] = "Windows";  // the singular spelling is not what the service reads
    const std::vector<std::string> unknown = dbi::image::unknown_layer_metadata_keys(document);
    check(unknown.size() == 1 && unknown.front() == "OverlayDirectory", "a near-miss key name is reported");
    // Values the service stores next to the layer, but not in this document.
    for (const char* name : {"OSVersion", "State", "StorageId", "ClientId", "Flags"}) {
        dbi::image::LayerJson other = dbi::image::layer_metadata(sample());
        other[name] = 1;
        check(dbi::image::unknown_layer_metadata_keys(other).size() == 1,
              std::string(name) + " is a registry value, not a metadata key");
    }
    dbi::image::LayerJson short_doc = dbi::image::layer_metadata(sample());
    short_doc.erase("LayerId");
    const std::vector<std::string> missing = dbi::image::missing_layer_metadata_keys(short_doc);
    check(missing.size() == 1 && missing.front() == "LayerId", "a dropped key is reported as missing");
}

void ids_are_required_and_must_be_guids() {
    const auto refused = [](dbi::image::LayerMetadataOptions options, const std::string& what) {
        bool threw = false;
        try {
            (void)dbi::image::layer_metadata(options);
        } catch (const dbi::Error&) {
            threw = true;
        }
        check(threw, what);
    };
    dbi::image::LayerMetadataOptions no_layer = sample();
    no_layer.layer_id.clear();
    refused(no_layer, "a missing layer id is refused rather than written as an empty string");
    dbi::image::LayerMetadataOptions bad = sample();
    bad.layer_id = "not-a-guid";
    refused(bad, "a malformed layer id is refused (the service would only answer 0x8007000D)");
    dbi::image::LayerMetadataOptions bad_wcifs = sample();
    bad_wcifs.wcifs_layer_id = "7a10d65e-ae2e-4537-bf68-2fd1c6b44da";  // one character short
    refused(bad_wcifs, "a short wcifs id is refused");
    dbi::image::LayerMetadataOptions same = sample();
    same.wcifs_layer_id = same.layer_id;
    refused(same, "the same GUID for both ids is refused: they have opposite requirements");
}

// The two ids are not interchangeable, and a reader of the document cannot tell which is which by
// shape. Pin the default and the roles here so a later edit has to argue with a test rather than with a
// four-minute lab run.
void the_wcifs_descriptor_id_defaults_to_the_recipe_value() {
    const dbi::image::LayerMetadataOptions fresh;
    check(fresh.wcifs_layer_id == dbi::image::kRecipeWcifsLayerId,
          "wcifs_layer_id defaults to the recipe's shared descriptor id");
    check(dbi::image::kRecipeWcifsLayerId == "6af57529-d6d7-4402-a31c-0828ede9e6f7",
          "the recipe descriptor id is the value observed on 26200.9457");
    check(fresh.layer_id.empty(), "layer_id has no default: it must be a GUID this machine has not persisted");

    dbi::image::LayerMetadataOptions options = sample();
    options.wcifs_layer_id = std::string(dbi::image::kRecipeWcifsLayerId);
    const dbi::image::LayerJson document = dbi::image::layer_metadata(options);
    check(document["LayerId"] == options.layer_id, "LayerId carries the per-layer id");
    check(document["WcifsConfiguration"]["LayerDescriptors"][0]["LayerId"] ==
              std::string(dbi::image::kRecipeWcifsLayerId),
          "the descriptor carries the shared recipe id, not the per-layer one");
}

void a_false_boolean_is_still_written() {
    // The service drops false booleans when it re-serialises, but we send what we meant: if CreateZygote
    // were missing from our document we could not tell "off" from "forgot".
    const dbi::image::LayerJson document = dbi::image::layer_metadata(sample());
    check(document.contains("CreateZygote") && document["CreateZygote"] == false,
          "CreateZygote false is present in what we send");
}

void writing_refuses_bad_documents_and_never_overwrites() {
    const dbi::fs::path dir = scratch_dir();
    std::error_code ignored;
    dbi::fs::remove_all(dir, ignored);
    dbi::fs::create_directories(dir, ignored);

    const dbi::image::LayerJson good = dbi::image::layer_metadata(sample());
    const dbi::fs::path file = dir / L"good.json";
    dbi::image::write_layer_metadata(file, good);
    check(dbi::fs::exists(file), "a valid document is written");

    // The bytes on disk are exactly what the encoder produced.
    const std::vector<unsigned char> expected = dbi::image::encode_layer_metadata(good);
    std::vector<unsigned char> actual(static_cast<size_t>(dbi::fs::file_size(file, ignored)));
    if (FILE* handle = nullptr; _wfopen_s(&handle, file.c_str(), L"rb") == 0 && handle) {
        fread(actual.data(), 1, actual.size(), handle);
        fclose(handle);
    }
    check(actual == expected, "the file holds exactly the encoded bytes");

    const auto refused = [&](const dbi::fs::path& at, const dbi::image::LayerJson& document, const std::string& what) {
        bool threw = false;
        try {
            dbi::image::write_layer_metadata(at, document);
        } catch (const dbi::Error&) {
            threw = true;
        }
        check(threw, what);
    };
    refused(file, good, "an existing file is never overwritten");
    check(dbi::fs::file_size(file, ignored) == expected.size(), "the refused overwrite left the file alone");

    dbi::image::LayerJson with_unknown = good;
    with_unknown["OverlayDirectory"] = "Windows";
    const dbi::fs::path unknown_path = dir / L"unknown.json";
    refused(unknown_path, with_unknown, "a document with an unknown key is refused");
    check(!dbi::fs::exists(unknown_path), "the refused document left no file behind");

    dbi::image::LayerJson not_object = dbi::image::LayerJson::array({1, 2});
    const dbi::fs::path array_path = dir / L"array.json";
    refused(array_path, not_object, "a document that is not an object is refused");
    check(!dbi::fs::exists(array_path), "the refused array left no file behind");

    dbi::image::LayerJson short_doc = good;
    short_doc.erase("LayerId");
    const dbi::fs::path short_path = dir / L"short.json";
    refused(short_path, short_doc, "a document missing a known key is refused");
    check(!dbi::fs::exists(short_path), "the refused short document left no file behind");

    dbi::fs::remove_all(dir, ignored);
}

}  // namespace

int main() {
    encoding_is_utf16le_without_a_bom();
    non_bmp_becomes_a_surrogate_pair();
    encoding_round_trips();
    key_order_is_what_we_wrote();
    document_has_the_keys_the_service_knows();
    unknown_and_missing_keys_are_reported();
    ids_are_required_and_must_be_guids();
    the_wcifs_descriptor_id_defaults_to_the_recipe_value();
    a_false_boolean_is_still_written();
    writing_refuses_bad_documents_and_never_overwrites();
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("layer metadata checks passed\n");
    return 0;
}
