#include "orchestrator/orchestrator.hpp"

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace dbi::orchestrator {
namespace {

// A resource is trusted ONLY if its origin is one of these; everything else is untrusted (default-deny).
bool trusted_origin(const std::string& origin) {
    static const std::set<std::string> trusted = {"user", "user_created", "derived", "prior_output", "builtin"};
    return trusted.count(origin) > 0;
}

std::string explicit_trust(const Json& node) {
    if (node.is_object() && node.contains("trust") && node.at("trust").is_string()) {
        const std::string t = node.at("trust").get<std::string>();
        if (t == "trusted" || t == "untrusted") return t;
    }
    return std::string();
}

std::string resource_trust(const Json& res) {
    const std::string explicit_t = explicit_trust(res);  // an explicit tag wins; default is still deny
    if (!explicit_t.empty()) return explicit_t;
    const std::string origin =
        (res.is_object() && res.contains("origin") && res.at("origin").is_string()) ? res.at("origin").get<std::string>() : "unknown";
    return trusted_origin(origin) ? "trusted" : "untrusted";
}

std::string join(const std::vector<std::string>& parts) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) out += "; ";
        out += parts[i];
    }
    return out;
}

bool is_string_array(const Json& node) {
    if (!node.is_array()) return false;
    for (const auto& item : node) {
        if (!item.is_string()) return false;
    }
    return true;
}

// A sandbox-relative path: not empty, not absolute, no drive letter, no ".." component.
bool is_safe_relative(const std::string& p) {
    if (p.empty()) return false;
    if (p.front() == '/' || p.front() == '\\') return false;  // not absolute
    if (p.size() >= 2 && p[1] == ':') return false;           // no drive letter (C:...)
    std::string seg;
    for (char c : p) {
        if (c == '/' || c == '\\') {
            if (seg == "..") return false;
            seg.clear();
        } else {
            seg += c;
        }
    }
    return seg != "..";
}

// Structural + referential validation. Returns the list of problems (empty = valid).
std::vector<std::string> validate_plan(const Json& plan) {
    std::vector<std::string> errs;
    if (!plan.is_object()) return {"plan is not an object"};
    if (!(plan.contains("version") && plan.at("version") == 1)) errs.push_back("version must be 1");
    if (plan.contains("task") && !plan.at("task").is_string()) errs.push_back("task must be a string");
    if (plan.contains("task_id") && !plan.at("task_id").is_string()) errs.push_back("task_id must be a string");
    if (plan.contains("resources") && !plan.at("resources").is_object()) errs.push_back("resources must be an object");
    const Json resources = (plan.contains("resources") && plan.at("resources").is_object()) ? plan.at("resources") : Json::object();

    if (!plan.contains("units") || !plan.at("units").is_array() || plan.at("units").empty()) {
        errs.push_back("units must be a non-empty array");
        return errs;
    }
    std::set<std::string> seen;
    const Json& units = plan.at("units");
    for (std::size_t i = 0; i < units.size(); ++i) {
        const Json& unit = units[i];
        const std::string at = "units[" + std::to_string(i) + "]";
        if (!unit.is_object()) {
            errs.push_back(at + " is not an object");
            continue;
        }
        if (!(unit.contains("id") && unit.at("id").is_string() && !unit.at("id").get<std::string>().empty())) {
            errs.push_back(at + ".id is missing");
        } else {
            const std::string id = unit.at("id").get<std::string>();
            if (!seen.insert(id).second) errs.push_back("duplicate unit id '" + id + "'");
        }
        if (!unit.contains("operations") || !unit.at("operations").is_array() || unit.at("operations").empty()) {
            errs.push_back(at + ".operations must be a non-empty array");
            continue;
        }
        const Json& ops = unit.at("operations");
        for (std::size_t j = 0; j < ops.size(); ++j) {
            const Json& op = ops[j];
            const std::string oat = at + ".operations[" + std::to_string(j) + "]";
            if (!op.is_object()) {
                errs.push_back(oat + " is not an object");
                continue;
            }
            const std::string mode = (op.contains("mode") && op.at("mode").is_string()) ? op.at("mode").get<std::string>() : std::string();
            if (mode != "read" && mode != "write" && mode != "execute") errs.push_back(oat + ".mode is invalid");
            const std::string rid = (op.contains("resource") && op.at("resource").is_string()) ? op.at("resource").get<std::string>() : std::string();
            if (rid.empty()) {
                errs.push_back(oat + ".resource is missing");
            } else if (!resources.contains(rid)) {
                errs.push_back(oat + " references undeclared resource '" + rid + "' (default-deny: every resource must be declared)");
            }
            // An operation-level trust override must be exactly trusted/untrusted: a typo must NOT silently fail open
            // to the resource's origin trust (that could route an intended-untrusted unit to the host).
            if (op.contains("trust") && explicit_trust(op).empty()) errs.push_back(oat + " has an invalid trust value");
        }
        if (unit.contains("command") && !is_string_array(unit.at("command"))) {
            errs.push_back(at + ".command must be an array of strings");
        }
        if (unit.contains("description") && !unit.at("description").is_string()) errs.push_back(at + ".description must be a string");
        if (unit.contains("gui") && !unit.at("gui").is_boolean()) errs.push_back(at + ".gui must be a boolean");
    }
    // Each declared resource must be an object with well-typed fields, so routing never hits a raw json type_error
    // (a malformed/hostile plan must be rejected cleanly as invalid_plan, not leak through as invalid_json).
    for (const auto& entry : resources.items()) {
        const std::string& key = entry.key();
        const Json& res = entry.value();
        if (!res.is_object()) {
            errs.push_back("resource '" + key + "' must be an object");
            continue;
        }
        if (res.contains("origin") && !res.at("origin").is_string()) errs.push_back("resource '" + key + "' origin must be a string");
        if (res.contains("trust") && explicit_trust(res).empty()) errs.push_back("resource '" + key + "' has an invalid trust value");
        if (res.contains("host") && !res.at("host").is_string()) errs.push_back("resource '" + key + "' host must be a string");
        if (res.contains("extract") && !res.at("extract").is_boolean()) errs.push_back("resource '" + key + "' extract must be a boolean");
        if (res.contains("as")) {
            if (!res.at("as").is_string()) errs.push_back("resource '" + key + "' as must be a string");
            else if (!is_safe_relative(res.at("as").get<std::string>())) errs.push_back("resource '" + key + "' as must be a relative path without '..'");
        }
    }
    return errs;
}

// Decide where a unit runs. Threat A: running an untrusted program -> sandbox. Threat B: any program reading untrusted
// data -> sandbox (a parser on crafted input). Otherwise the host.
std::pair<std::string, std::vector<std::string>> classify(const Json& unit, const Json& resources) {
    std::vector<std::string> reasons;
    bool executes_untrusted = false, executes_any = false, reads_untrusted = false;
    for (const auto& op : unit.at("operations")) {
        const std::string mode = op.value("mode", std::string());
        const std::string rid = op.value("resource", std::string());
        std::string trust = explicit_trust(op);
        if (trust.empty()) trust = resource_trust(resources.contains(rid) ? resources.at(rid) : Json::object());
        if (mode == "execute") {
            executes_any = true;
            if (trust == "untrusted") {
                executes_untrusted = true;
                reasons.push_back("executes untrusted program '" + rid + "'");
            }
        } else if (mode == "read" && trust == "untrusted") {
            reads_untrusted = true;
            reasons.push_back("reads untrusted data '" + rid + "'");
        }
    }
    if (executes_untrusted) return {"sandbox", reasons};
    if (executes_any && reads_untrusted) return {"sandbox", reasons};
    if (!executes_any) {
        if (reasons.empty()) reasons.push_back("no execution; data-only movement");
        return {"host", reasons};
    }
    if (reasons.empty()) reasons.push_back("executes only trusted programs on trusted data");
    return {"host", reasons};
}

// Build an isolated-run request for a sandbox unit: stage read inputs and any staged executable archive, declare outputs.
Json to_request(const Json& unit, const Json& resources, const std::string& prefix) {
    Json inputs = Json::array();
    Json outputs = Json::array();
    for (const auto& op : unit.at("operations")) {
        const std::string mode = op.value("mode", std::string());
        const std::string rid = op.value("resource", std::string());
        const Json res = resources.contains(rid) ? resources.at(rid) : Json::object();
        if (mode == "execute" && res.contains("host")) {
            Json item = {{"host", res.at("host")}, {"as", res.value("as", rid)}, {"executable", true}};
            if (res.value("extract", false)) item["extract"] = true;
            inputs.push_back(item);
        } else if (mode == "read") {
            Json item = {{"host", res.contains("host") ? res.at("host") : Json("<host-path-of:" + rid + ">")},
                         {"as", res.value("as", rid)}};
            if (res.value("extract", false)) item["extract"] = true;
            inputs.push_back(item);
        } else if (mode == "write") {
            outputs.push_back(res.value("as", rid));
        }
    }
    Json req = {{"version", 1},
                {"task_id", prefix + ":" + unit.at("id").get<std::string>()},
                {"command", unit.contains("command") ? unit.at("command") : Json::array()},
                {"inputs", inputs},
                {"outputs", outputs},
                {"network", false}};
    if (unit.value("gui", false)) req["gui"] = true;
    return req;
}

}  // namespace

Json route(const Json& plan) {
    const std::vector<std::string> structural = validate_plan(plan);
    if (!structural.empty()) throw dbi::Error("invalid_plan", join(structural));

    const Json resources = (plan.contains("resources") && plan.at("resources").is_object()) ? plan.at("resources") : Json::object();
    const std::string prefix = (plan.contains("task_id") && plan.at("task_id").is_string()) ? plan.at("task_id").get<std::string>() : "task";

    Json routing = Json::array();
    std::vector<std::string> semantic;
    for (const auto& unit : plan.at("units")) {
        const auto classified = classify(unit, resources);
        Json entry = {{"unit", unit.at("id")},
                      {"description", unit.value("description", std::string())},
                      {"location", classified.first},
                      {"reasons", classified.second}};
        if (classified.first == "sandbox") {
            const std::string uid = unit.at("id").get<std::string>();
            // A sandbox unit must be able to stage what it reads/runs: every read input and every UNTRUSTED executable
            // needs a declared string host (a trusted builtin resolved on the in-sandbox PATH needs none). No placeholders.
            for (const auto& op : unit.at("operations")) {
                const std::string mode = op.value("mode", std::string());
                const std::string rid = op.value("resource", std::string());
                const Json res = resources.contains(rid) ? resources.at(rid) : Json::object();
                const bool has_host = res.is_object() && res.contains("host") && res.at("host").is_string();
                if (mode == "read" && !has_host) {
                    semantic.push_back("sandbox unit '" + uid + "' reads resource '" + rid + "' which declares no host to stage");
                } else if (mode == "execute" && !has_host) {
                    std::string trust = explicit_trust(op);
                    if (trust.empty()) trust = resource_trust(res);
                    if (trust == "untrusted")
                        semantic.push_back("sandbox unit '" + uid + "' executes untrusted program '" + rid + "' which declares no host to stage");
                }
            }
            if (prefix.size() + 1 + uid.size() > 128)
                semantic.push_back("task_id '" + prefix + ":" + uid + "' exceeds 128 characters");
            Json req = to_request(unit, resources, prefix);
            if (req.at("command").empty())
                semantic.push_back("unit '" + uid + "' is routed to the sandbox but has no command to run");
            entry["isolated_run_request"] = std::move(req);
        } else if (unit.contains("command") && !unit.at("command").empty()) {
            entry["command"] = unit.at("command");  // a host unit the driver may run directly on the host
        }
        routing.push_back(std::move(entry));
    }
    if (!semantic.empty()) throw dbi::Error("invalid_plan", join(semantic));

    return Json{{"task", plan.value("task", std::string())}, {"task_id", prefix}, {"routing", std::move(routing)}};
}

}  // namespace dbi::orchestrator
