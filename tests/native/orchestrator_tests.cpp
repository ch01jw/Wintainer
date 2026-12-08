#include "orchestrator/orchestrator.hpp"
#include <iostream>

using dbi::Json;
namespace {
void expect(bool value, const char* description) { if (!value) throw std::runtime_error(description); }

bool rejected(const Json& plan) {
    try {
        dbi::orchestrator::route(plan);
        return false;
    } catch (const dbi::Error& error) {
        return error.code() == "invalid_plan";
    }
}
Json route_ok(const Json& plan) { return dbi::orchestrator::route(plan); }
std::string location_of(const Json& plan, std::size_t index) {
    return route_ok(plan).at("routing").at(index).at("location").get<std::string>();
}

Json unit(const char* id, Json operations, Json command = Json()) {
    Json u = {{"id", id}, {"operations", std::move(operations)}};
    if (!command.is_null()) u["command"] = std::move(command);
    return u;
}
Json op(const char* mode, const char* resource) { return {{"mode", mode}, {"resource", resource}}; }
}  // namespace

int main() {
    try {
        // A valid plan routes (unit reads untrusted data, no execute -> host/data-only).
        Json good = {{"version", 1}, {"resources", {{"a", {{"origin", "web"}}}}},
                     {"units", Json::array({unit("u", Json::array({op("read", "a")}))})}};
        expect(route_ok(good).at("routing").size() == 1, "good plan routes");

        // --- validation rejects malformed/hostile plans (default-deny; engine is the boundary) ---
        expect(rejected({{"resources", Json::object()}, {"units", good.at("units")}}), "missing version rejected");
        expect(rejected({{"version", 1}, {"resources", Json::object()},
                         {"units", Json::array({unit("u", Json::array({op("read", "x")}))})}}),
               "undeclared resource rejected");
        expect(rejected({{"version", 1}, {"resources", {{"a", Json::object()}}},
                         {"units", Json::array({unit("u", Json::array({op("launch", "a")}))})}}),
               "invalid mode rejected");
        expect(rejected({{"version", 1}, {"resources", Json::object()}, {"units", Json::array()}}),
               "empty units rejected");
        expect(rejected({{"version", 1}, {"resources", {{"a", Json::object()}}},
                         {"units", Json::array({unit("u", Json::array({op("read", "a")})),
                                                unit("u", Json::array({op("read", "a")}))})}}),
               "duplicate unit id rejected");

        // --- routing: the two threats ---
        Json threat_a = {{"version", 1}, {"resources", {{"t", {{"origin", "external"}, {"host", "C:/t.exe"}}}}},
                         {"units", Json::array({unit("x", Json::array({op("execute", "t")}), Json::array({"t"}))})}};
        expect(location_of(threat_a, 0) == "sandbox", "untrusted program -> sandbox");

        Json threat_b = {{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}}}, {"d", {{"origin", "web"}, {"host", "C:/d"}}}}},
                         {"units", Json::array({unit("x", Json::array({op("execute", "tool"), op("read", "d")}),
                                                     Json::array({"tool", "d"}))})}};
        expect(location_of(threat_b, 0) == "sandbox", "trusted program on untrusted data -> sandbox");

        Json host_trusted = {{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}}}, {"d", {{"origin", "derived"}}}}},
                             {"units", Json::array({unit("x", Json::array({op("execute", "tool"), op("read", "d")}))})}};
        expect(location_of(host_trusted, 0) == "host", "trusted program on trusted data -> host");

        Json data_only = {{"version", 1}, {"resources", {{"d", {{"origin", "web"}}}}},
                          {"units", Json::array({unit("x", Json::array({op("write", "d")}))})}};
        expect(location_of(data_only, 0) == "host", "data-only movement -> host");

        // --- emitted isolated-run request shape ---
        Json shape = {{"version", 1}, {"task_id", "t"},
                      {"resources", {{"z", {{"origin", "external"}, {"host", "C:/z.zip"}, {"as", "z.zip"}, {"extract", true}}},
                                     {"d", {{"origin", "web"}, {"host", "C:/d"}, {"as", "d"}}},
                                     {"o", {{"origin", "derived"}, {"as", "out/o"}}}}},
                      {"units", Json::array({[] {
                          Json u = unit("x", Json::array({op("execute", "z"), op("read", "d"), op("write", "o")}),
                                        Json::array({"z/exe", "d"}));
                          u["gui"] = true;
                          return u;
                      }()})}};
        Json req = route_ok(shape).at("routing").at(0).at("isolated_run_request");
        expect(req.at("network") == false, "request network is false");
        expect(req.at("gui") == true, "request gui passthrough");
        expect(req.at("outputs") == Json::array({"out/o"}), "request declares output");
        bool staged_exe = false, staged_read = false;
        for (const auto& in : req.at("inputs")) {
            if (in.at("as") == "z.zip" && in.value("extract", false) && in.value("executable", false)) staged_exe = true;
            if (in.at("as") == "d") staged_read = true;
        }
        expect(staged_exe, "request stages executable archive with extract");
        expect(staged_read, "request stages read input");

        // A sandbox unit must have a command to run.
        expect(rejected({{"version", 1}, {"resources", {{"t", {{"origin", "external"}, {"host", "C:/t"}}}}},
                        {"units", Json::array({unit("x", Json::array({op("execute", "t")}))})}}),
               "sandbox unit without command rejected");

        // A host unit's command is exposed in the routing entry so a driver can run it.
        Json host_cmd = {{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}}}}},
                         {"units", Json::array({unit("h", Json::array({op("execute", "tool")}), Json::array({"tool", "--go"}))})}};
        expect(route_ok(host_cmd).at("routing").at(0).contains("command"), "host unit command exposed");

        // --- hardening: a malformed/hostile plan is rejected as invalid_plan, never a raw json exception ---
        expect(rejected({{"version", 1}, {"resources", {{"d", "notanobject"}}},
                        {"units", Json::array({unit("u", Json::array({op("read", "d")}))})}}),
               "resource value not an object rejected");
        expect(rejected({{"version", 1}, {"resources", {{"d", {{"origin", "web"}, {"host", 5}}}}},
                        {"units", Json::array({unit("u", Json::array({op("read", "d")}))})}}),
               "non-string host rejected");
        expect(rejected({{"version", 1}, {"resources", {{"d", {{"origin", "web"}, {"host", "C:/d"}, {"as", 7}}}}},
                        {"units", Json::array({unit("u", Json::array({op("read", "d")}))})}}),
               "non-string as rejected");
        expect(rejected({{"version", 1}, {"resources", {{"d", {{"origin", "web"}, {"host", "C:/d"}, {"as", "../escape"}}}}},
                        {"units", Json::array({unit("u", Json::array({op("read", "d")}))})}}),
               "path traversal in as rejected");
        expect(rejected({{"version", 1}, {"resources", {{"z", {{"origin", "external"}, {"host", "C:/z"}, {"extract", "yes"}}}}},
                        {"units", Json::array({unit("x", Json::array({op("execute", "z")}), Json::array({"z"}))})}}),
               "non-bool extract rejected");
        {
            Json u = unit("x", Json::array({op("execute", "t")}), Json::array({"t"}));
            u["gui"] = "yes";
            expect(rejected({{"version", 1}, {"resources", {{"t", {{"origin", "external"}, {"host", "C:/t"}}}}}, {"units", Json::array({u})}}),
                   "non-bool gui rejected");
        }
        expect(rejected({{"version", 1}, {"task", 5}, {"resources", {{"a", Json::object()}}},
                        {"units", Json::array({unit("u", Json::array({op("read", "a")}))})}}),
               "non-string task rejected");

        // op-level trust: an explicit override works; a typo is rejected (must NOT silently fail open to the host)
        {
            Json over = {{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}, {"host", "C:/tool.exe"}}}}},
                         {"units", Json::array({unit("x", Json::array({Json{{"mode", "execute"}, {"resource", "tool"}, {"trust", "untrusted"}}}),
                                                     Json::array({"C:/x"}))})}};
            expect(location_of(over, 0) == "sandbox", "op-level untrusted override routes to sandbox");
            Json typo = {{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}}}}},
                         {"units", Json::array({unit("x", Json::array({Json{{"mode", "execute"}, {"resource", "tool"}, {"trust", "untrused"}}}),
                                                     Json::array({"tool"}))})}};
            expect(rejected(typo), "typo'd op trust rejected (no fail-open)");
        }

        // sandbox staging requirements: read/untrusted-exec resources need a host; task_id length is bounded
        expect(rejected({{"version", 1}, {"resources", {{"tool", {{"origin", "builtin"}}}, {"d", {{"origin", "web"}}}}},
                        {"units", Json::array({unit("x", Json::array({op("execute", "tool"), op("read", "d")}), Json::array({"tool", "d"}))})}}),
               "sandbox read without host rejected");
        expect(rejected({{"version", 1}, {"resources", {{"t", {{"origin", "external"}}}}},
                        {"units", Json::array({unit("x", Json::array({op("execute", "t")}), Json::array({"t"}))})}}),
               "sandbox untrusted-exec without host rejected");
        {
            const std::string long_id(130, 'a');
            Json over_long = {{"version", 1}, {"resources", {{"t", {{"origin", "external"}, {"host", "C:/t"}}}}},
                             {"units", Json::array({unit(long_id.c_str(), Json::array({op("execute", "t")}), Json::array({"t"}))})}};
            expect(rejected(over_long), "over-long task_id rejected");
        }

        // every emitted input host is a string (schema requires string host)
        for (const auto& in : req.at("inputs")) expect(in.at("host").is_string(), "emitted input host is a string");

        std::cout << "orchestrator_policy_invariants: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
