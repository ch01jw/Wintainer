// The layer census (layer_census.hpp): pure classification over a service state, the limit a new preparation is
// checked against, and the two file readers (a root's image records, a recipe's Metadata.json). Also the text
// cut a failed build's message uses (utf8_prefix). No service, no layer, no VM; files only under the test
// executable's folder.
#include "runtime/layer_census.hpp"
#include "runtime/workspace.hpp"
#include "image/build_record.hpp"
#include <atomic>
#include <fstream>
#include <iostream>
#include <thread>

using namespace dbi;
using dbi::workspace::LayerCensusOptions;
using dbi::workspace::ServiceEntry;
using dbi::workspace::ServiceState;

namespace {
int failures = 0;
void check(bool value, const char* what) {
    std::cout << (value ? "ok   " : "FAIL ") << what << "\n";
    if (!value) ++failures;
}
const std::string kBase = "6e5339aa-58a5-4c79-9466-639779d313bc";
ServiceEntry layer(const std::string& descriptor, unsigned first_boot, const char* os_version, unsigned state = 3, Json client = 31u) {
    ServiceEntry entry;
    entry.client = std::move(client);
    entry.metadata = Json{{"Version", 1}, {"FirstBootActions", first_boot}, {"LayerId", descriptor}}.dump();
    entry.os_version = os_version ? Json(os_version) : Json(nullptr);
    entry.state = state;
    return entry;
}
const Json& row(const Json& census, const std::string& id) {
    static const Json none;
    for (const auto& item : census.at("layers"))
        if (item.at("id") == id) return item;
    return none;
}
void write_bytes(const fs::path& path, const std::string& bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
// UTF-16LE of a UTF-8 text (through the product's own conversion, so non-ASCII takes the high byte path).
std::string utf16le(const std::string& text, bool bom) {
    std::string bytes = bom ? std::string("\xFF\xFE", 2) : std::string();
    for (const wchar_t c : wide(text)) { bytes.push_back(static_cast<char>(c & 0xFF)); bytes.push_back(static_cast<char>((c >> 8) & 0xFF)); }
    return bytes;
}
bool refuses(const Json& census, bool allow, std::string* message = nullptr) {
    try { workspace::require_image_room(census, allow); return false; }
    catch (const Error& error) {
        if (message) *message = error.what();
        return error.code() == "image_limit_reached";
    }
}
}

int main() {
    try {
        const std::string sandbox = "c05b20b0-e7ae-43c0-b2fc-43926b4326d2", mine = "adf13be1-1012-4172-a050-0c920cf78768",
                          other_a = "6f6770bd-d009-4e57-97f1-51f848935704", other_b = "284563b4-0000-4000-8000-000000000001",
                          old = "9f51b684-3e53-42d9-acd8-f09dcae5a8c3", half = "33adfad1-aebd-4726-8f84-bfc704c8af68",
                          odd = "11111111-2222-4333-8444-555555555555";
        ServiceState state;
        state.layers[sandbox] = layer(kBase, 1, "10.0.26300.9974");
        state.layers[mine] = layer("7eabe327-81f0-430d-ba1b-e9d19c0e60ba", 2, "10.0.26300.9974");
        state.layers[other_a] = layer("7ecd924c-0efd-45b9-8943-5a30e12280e8", 2, "10.0.26300.9974");
        state.layers[old] = layer("aaaaaaaa-0efd-45b9-8943-5a30e12280e8", 2, "10.0.26200.9711");
        LayerCensusOptions options;
        options.host_build = "26300.9974";
        options.base_descriptor = kBase;
        options.own_layers = {mine};

        auto census = workspace::layer_census(state, options);
        check(census["kind"] == "dbi.layer-census" && census["read_only"] == true && census["host_build"] == "26300.9974" &&
              census["base_descriptor"] == kBase, "the census names the build and the Sandbox base descriptor it used");
        check(census["this_build"]["total"] == 3 && census["this_build"]["sandbox_base"] == 1 && census["this_build"]["this_root"] == 1 &&
              census["this_build"]["other"] == 1 && census["other_builds"] == 1,
              "layers of this build are counted by owner; another build's layer is counted apart");
        check(row(census, sandbox)["role"] == "sandbox_base" && row(census, sandbox)["first_boot_actions"] == 1,
              "the layer with the recipe's own descriptor is the Sandbox base");
        check(row(census, mine)["role"] == "this_root" && row(census, other_a)["role"] == "other",
              "a layer this root's records claim is this root's; any other is 'other'");
        check(row(census, old)["current_build"] == false && row(census, old)["build"] == "26200.9711",
              "an older update level's layer is listed with its build and not counted for this one");
        check(census["room_for_new_image"] == true && census["other_image_limit"] == workspace::kOtherImageLimit && !refuses(census, false),
              "one other layer leaves room for a new image");

        // An enablement package may name the build differently in the two registry values: the revision decides.
        ServiceState renamed;
        renamed.layers[other_a] = layer("7ecd924c-0efd-45b9-8943-5a30e12280e8", 2, "10.0.26100.9974");
        census = workspace::layer_census(renamed, options);
        check(row(census, other_a)["current_build"] == true && row(census, other_a)["build"] == "26100.9974" && census["this_build"]["other"] == 1,
              "a layer of the same update revision counts for this build whatever the build number reads");

        // The limit: two layers of other work folders refuse one more image unless the request allows it.
        state.layers[other_b] = layer("bbbbbbbb-0efd-45b9-8943-5a30e12280e8", 2, "10.0.26300.9974");
        census = workspace::layer_census(state, options);
        check(census["this_build"]["other"] == 2 && census["room_for_new_image"] == false, "two other layers: no room");
        std::string message;
        check(refuses(census, false, &message) && message.find(other_a) != std::string::npos && message.find(other_b) != std::string::npos &&
              message.find("--allow-extra-image") != std::string::npos && message.find("not the Windows Sandbox base") != std::string::npos,
              "the refusal names the other layers and the option that overrides it");
        check(!refuses(census, true), "allow_extra_image lets the preparation go on");

        // What cannot be read never makes a layer harmless.
        state.layers[half] = layer("7eabe327-0000-430d-ba1b-e9d19c0e60ba", 2, nullptr, 1);  // no OSVersion, still being built
        state.layers[odd] = ServiceEntry{};                                                  // nothing readable at all
        state.layers[odd].client = "31";
        state.layers[odd].metadata = "{not json";
        state.layers[odd].os_version = "10.0.26300";                                         // not four numbers
        census = workspace::layer_census(state, options);
        check(census["this_build"]["other"] == 4, "a layer without a readable OSVersion or metadata counts for this build as 'other'");
        check(row(census, half)["state"] == 1 && row(census, half)["build"].is_null() && row(census, half)["current_build"] == true,
              "a layer still being built is listed with its state");
        check(row(census, odd)["client"] == 31 && row(census, odd)["descriptor"].is_null() && row(census, odd)["first_boot_actions"].is_null() &&
              row(census, odd)["build"].is_null() && row(census, odd)["current_build"] == true,
              "a text ClientId reads as a number; unreadable metadata and a garbled OSVersion leave the fields empty");
        state.layers[odd].os_version = "10.0.x.1";
        check(workspace::layer_census(state, options)["this_build"]["other"] == 4, "a non-numeric OSVersion counts for this build too");
        // Five others: the refusal shows four and says there are more.
        state.layers["99999999-0000-4000-8000-000000000009"] = layer("cccccccc-0efd-45b9-8943-5a30e12280e8", 2, "10.0.26300.9974");
        message.clear();
        check(refuses(workspace::layer_census(state, options), false, &message) && message.find("5 container layers") != std::string::npos &&
              message.find(", ...") != std::string::npos, "more than four others: the refusal counts them all and shows four");

        // Without the recipe's descriptor the Sandbox base cannot be told apart: it counts as 'other' (refuses sooner).
        LayerCensusOptions blind = options;
        blind.base_descriptor.clear();
        ServiceState two;
        two.layers[sandbox] = state.layers[sandbox];
        two.layers[mine] = state.layers[mine];
        census = workspace::layer_census(two, blind);
        check(census["base_descriptor"].is_null() && census["this_build"]["sandbox_base"] == 0 && census["this_build"]["other"] == 1,
              "an unknown base descriptor: the Sandbox base counts as 'other', never as nothing");
        two.layers[other_a] = state.layers[other_a];
        message.clear();
        check(refuses(workspace::layer_census(two, blind), false, &message) && message.find("could not be told apart") != std::string::npos,
              "and the refusal says that the Sandbox base is among the layers counted");
        // A record's claim wins over the descriptor (a root never loses its own layer to a look-alike).
        LayerCensusOptions claims_base = options;
        claims_base.own_layers = {sandbox};
        check(row(workspace::layer_census(two, claims_base), sandbox)["role"] == "this_root", "a claimed layer is this root's even with the base descriptor");
        census = workspace::layer_census(ServiceState{}, options);
        check(census["this_build"]["total"] == 0 && census["layers"].is_array() && census["layers"].empty() && !refuses(census, false),
              "no layer: an empty census with an empty list");

        // ---- the root's own layers, from its image records ----
        const auto area = executable_directory() / L"layer-census-tests" / wide(workspace::new_id());
        const auto root = area / L"root";
        const std::string key_a(64, 'a'), key_b(64, 'b');
        fs::create_directories(root / L"images" / wide(key_a));
        fs::create_directories(root / L"images" / wide(key_b));
        fs::create_directories(root / L"images" / (wide(key_b) + L".failed-123"));
        write_bytes(root / L"images" / wide(key_a) / L"r1.imagerecord.json",
                    Json{{"kind", "dbi.image_record"}, {"layer_id", "{ADF13BE1-1012-4172-A050-0C920CF78768}"},
                         {"owns", Json::array({Json{{"kind", "layer"}, {"id", mine}}, Json{{"kind", "storage"}, {"id", other_a}}})}}.dump());
        write_bytes(root / L"images" / wide(key_b) / L"r2.imagerecord.json", "{broken");
        write_bytes(root / L"images" / wide(key_b) / L"r3.imagerecord.json",
                    Json{{"layer_id", ""}, {"owns", Json::array({Json{{"kind", "layer"}, {"id", half}}, Json{{"kind", "layer"}, {"id", "not-a-guid"}}})}}.dump());
        write_bytes(root / L"images" / (wide(key_b) + L".failed-123") / L"r4.imagerecord.json", Json{{"layer_id", old}}.dump());
        write_bytes(root / L"images" / wide(key_a) / L"notes.json", Json{{"layer_id", odd}}.dump());
        write_bytes(root / L"images" / wide(key_a) / L".imagerecord.json", Json{{"layer_id", other_b}}.dump());  // no record id before the suffix
        const auto own = workspace::root_image_layers(root);
        check(own.size() == 3 && own.contains(mine) && own.contains(half) && own.contains(old),
              "a root's layers: layer_id and owned layers of every record, braces and case normalized, set-aside folders included");
        check(!own.contains(other_a) && !own.contains(odd) && !own.contains(other_b), "a claimed storage and files that are not image records are not layers");
        check(workspace::root_image_layers(area / L"missing").empty() && workspace::root_image_layers({}).empty(),
              "a missing or empty root has no layers");
        // A build replaces its record after every step, and a rename cannot replace a file someone holds open,
        // whatever the share mode. The census reads a record for a moment; the build waits that moment out.
        {
            const auto path = root / L"images" / wide(key_b) / (wide(workspace::new_id()) + L".imagerecord.json");
            image::ImageRecord record;
            record.image_id = workspace::new_id(); record.layer_id = half; record.outcome = "incomplete";
            image::write_image_record(path, record);
            // 0: not yet, 1: the reader holds the file, 2: it could not open it (the test then fails, it does not hang).
            std::atomic<int> reader_state = 0;
            std::thread reader([&] {
                // No sharing at all: the strictest reader there can be (the census itself shares everything). Tried for
                // a second, since something else (a scanner) may hold a file this new for a moment.
                Handle held;
                for (int attempt = 0; attempt < 50 && !held; ++attempt) {
                    held = Handle(CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                    if (!held) Sleep(20);
                }
                reader_state = held ? 1 : 2;
                if (held) Sleep(300);
            });
            while (reader_state == 0) Sleep(5);
            record.outcome = "failed_at_adjust_layer";
            bool replaced = true;
            const auto started = GetTickCount64();
            try { image::replace_image_record(path, record); } catch (const std::exception&) { replaced = false; }
            const auto waited = GetTickCount64() - started;
            reader.join();
            check(reader_state == 1 && replaced && read_json(path).value("outcome", std::string()) == "failed_at_adjust_layer",
                  "a build's record is replaced although a reader held it for a moment");
            // Held 300 ms from the open; the replacement began at most a timer tick or two later.
            check(waited >= 150, "and the replacement waited the reader out (it was refused first, then tried again)");
            check(workspace::root_image_layers(root).contains(half), "and the census reads the replaced record");
        }

        // ---- the recipe's Metadata.json ----
        const std::string document = R"({"Version":1,"FirstBootActions":1,"LayerId":"6E5339AA-58A5-4C79-9466-639779D313BC","SpecializationFlags":31})";
        const std::string korean = "{\"Note\":\"\xEA\xB8\xB0\xEB\xB3\xB8\",\"LayerId\":\"6e5339aa-58a5-4c79-9466-639779d313bc\"}";  // a non-ASCII value
        write_bytes(area / L"Metadata.utf16.json", utf16le(document, false));
        write_bytes(area / L"Metadata.bom16.json", utf16le(document, true));
        write_bytes(area / L"Metadata.utf8.json", document);
        write_bytes(area / L"Metadata.bom8.json", "\xEF\xBB\xBF" + document);
        write_bytes(area / L"Metadata.korean16.json", utf16le(korean, false));
        write_bytes(area / L"Metadata.number.json", utf16le("{\"LayerId\":17}", false));
        write_bytes(area / L"Metadata.text.json", utf16le("{\"LayerId\":\"6e5339aa-58a5-4c79-9466-639779d313bz\"}", false));
        write_bytes(area / L"Metadata.odd.json", utf16le(document, false) + "x");
        check(workspace::recipe_base_descriptor(area / L"Metadata.utf16.json") == kBase, "BOM-less UTF-16LE (as the recipe ships it) is read");
        check(workspace::recipe_base_descriptor(area / L"Metadata.bom16.json") == kBase && workspace::recipe_base_descriptor(area / L"Metadata.utf8.json") == kBase &&
              workspace::recipe_base_descriptor(area / L"Metadata.bom8.json") == kBase, "UTF-16LE with a BOM and UTF-8 with or without one are read too");
        check(workspace::recipe_base_descriptor(area / L"Metadata.korean16.json") == kBase, "non-ASCII text in the document does not break the reading");
        check(workspace::recipe_base_descriptor(area / L"Metadata.number.json").empty() && workspace::recipe_base_descriptor(area / L"Metadata.text.json").empty() &&
              workspace::recipe_base_descriptor(area / L"none.json").empty(),
              "a LayerId that is a number or not a GUID, or a missing file, gives no descriptor");
        check(workspace::recipe_base_descriptor(area / L"Metadata.odd.json") == kBase, "a stray last byte is dropped");

        // ---- text cut for a failure message (utf8_prefix, common/platform.hpp) ----
        {
            const std::string ga = "\xEA\xB0\x80";        // one Korean character, three bytes
            const std::string face = "\xF0\x9F\x99\x82";  // one four-byte character
            check(utf8_prefix("abc", 3) == "abc" && utf8_prefix("abcd", 3) == "abc" && utf8_prefix("", 3).empty() && utf8_prefix("abc", 0).empty(),
                  "text within the limit is kept and longer text is cut to it");
            check(utf8_prefix("ab" + ga, 5) == "ab" + ga && utf8_prefix("ab" + ga, 4) == "ab" && utf8_prefix("ab" + ga, 3) == "ab" &&
                  utf8_prefix("ab" + ga, 2) == "ab", "a cut never keeps part of a character");
            check(utf8_prefix(face + face, 7) == face && utf8_prefix(face, 1).empty(), "a four-byte character is kept whole or not at all");
            std::string hangul;
            for (int i = 0; i < 100; ++i) hangul += ga;
            const auto cut = utf8_prefix(hangul, 200);
            bool dumped = true;
            try { (void)Json(cut).dump(); } catch (const std::exception&) { dumped = false; }
            check(cut.size() == 198 && dumped, "300 bytes of Korean cut at 200 keep 66 whole characters and still serialize");
        }
        std::error_code ignored;
        fs::remove_all(area, ignored);
    } catch (const std::exception& error) {
        std::cout << "FAIL exception: " << error.what() << "\n";
        return 1;
    }
    std::cout << (failures ? "FAILED" : "passed") << "\n";
    return failures ? 1 : 0;
}
