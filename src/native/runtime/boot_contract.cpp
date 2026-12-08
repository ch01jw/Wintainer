#include "runtime/boot_contract.hpp"

#include <algorithm>
#include <cctype>

namespace dbi::runtime {
namespace {

bool is_guid(std::string_view value) {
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

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// The HvSocket services we allow.
//
// Four are open to everyone inside the VM; the fifth is SYSTEM-only. Corrected 2026-10-02 (H-105):
// an earlier version of this comment said all five are what "the platform's own first boot allows",
// and the captured first-boot document has only the FOUR. The fifth, f58797f6, comes from a
// snapshot of an already-running Sandbox - so the platform appears to add it later, not at create.
// We send it at create. `match_platform_document` drops it so that difference can be tested.
Json hvsocket_service_table(bool platform_only) {
    const auto anyone = [] {
        return Json{{"BindSecurityDescriptor", "D:P(D;;FA;;;WD)"},
                    {"ConnectSecurityDescriptor", "D:P(D;;FA;;;WD)"},
                    {"AllowWildcardBinds", true}};
    };
    Json table = Json::object();
    for (const char* id : {"befcbc10-1381-45ab-946e-b1a12d6bce94",
                           "7b3014c3-284a-40d4-a97f-9d23a75c6a80",
                           "e97910d9-55bb-455e-9170-114fdfce763d",
                           "e5afd2e3-9b98-4913-b37c-09de98772940"}) {
        table[id] = anyone();
    }
    if (!platform_only) {
        table["f58797f6-c9f3-4d63-9bd4-e52ac020e586"] =
            Json{{"BindSecurityDescriptor", "D:P(A;;FA;;;SY)"},
                 {"ConnectSecurityDescriptor", "D:P(A;;FA;;;SY)"},
                 {"AllowWildcardBinds", true}};
    }
    return Json{{"HvSocketConfig", Json{{"ServiceTable", table}}}};
}

Json add_value_in(const char* hive, const char* key, const char* name, const char* type, Json value) {
    Json entry{{"Key", Json{{"Hive", hive}, {"Name", key}}}, {"Name", name}, {"Type", type}};
    if (std::string_view(type) == "String") entry["StringValue"] = value;
    else if (std::string_view(type) == "QWord") entry["QWordValue"] = value;
    else entry["DWordValue"] = value;
    return entry;
}

Json add_value(const char* key, const char* name, const char* type, Json value) {
    return add_value_in("System", key, name, type, std::move(value));
}

// The autologger the platform configures in the guest. It writes inside the guest only; we keep it
// because a boot that goes wrong leaves its trace there and nowhere else.
void append_container_user_logger(Json& values) {
    const char* key = "ControlSet001\\Control\\WMI\\Autologger\\ContainerUserLogger";
    const char* provider =
        "ControlSet001\\Control\\WMI\\Autologger\\ContainerUserLogger\\{159b9577-56e4-4d96-8d33-e443ff7aaf79}";
    values.push_back(add_value(key, "BufferSize", "DWord", 1024));
    values.push_back(add_value(key, "ClockType", "DWord", 1));
    values.push_back(add_value(key, "FileName", "String", "C:\\Windows\\Logs\\Containers\\ContainerTraceUser.etl"));
    values.push_back(add_value(key, "FlushTimer", "DWord", 60));
    values.push_back(add_value(key, "Guid", "String", "{d19b558f-8171-412f-a740-329aac9faa7f}"));
    values.push_back(add_value(key, "LogFileMode", "DWord", 2));
    values.push_back(add_value(key, "MaxFileSize", "DWord", 256));
    values.push_back(add_value(key, "MaximumBuffers", "DWord", 16));
    values.push_back(add_value(key, "MinimumBuffers", "DWord", 16));
    values.push_back(add_value(key, "Start", "DWord", 1));
    values.push_back(add_value(provider, "Enabled", "DWord", 1));
    values.push_back(add_value(provider, "EnableLevel", "DWord", 255));
    values.push_back(add_value(provider, "MatchAnyKeyword", "QWord", 18446744073709551615ull));
}

// The agent the guest's Winlogon loads on session creation. Without these three values no session
// notification reaches the container agent, which is how the platform learns a desktop exists.
void append_agent_notification(Json& values) {
    const char* key = "ControlSet001\\Control\\Winlogon\\Notifications\\Components\\CmAgent";
    values.push_back(add_value(key, "Events", "String", "CreateSession"));
    values.push_back(add_value(key, "Friendly Name", "String", "Container Manager Agent"));
    values.push_back(add_value(key, "ServiceName", "String", "CmAgent"));
}
}

std::string guest_computer_name(std::string_view system_id) {
    std::string name(system_id);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (name.size() > 15) name.resize(15);
    return name;
}

std::vector<ContractProblem> check_boot_contract(const BootContract& contract) {
    std::vector<ContractProblem> problems;
    const auto bad = [&](std::string field, std::string reason) {
        problems.push_back(ContractProblem{std::move(field), std::move(reason)});
    };

    if (!is_guid(contract.instance_id)) bad("instance_id", "must be a GUID in 8-4-4-4-12 form");
    if (!is_guid(contract.system_id)) bad("system_id", "must be a GUID in 8-4-4-4-12 form");
    // The two ids are deliberately separate (P4-01). Equal ids mean someone collapsed them, and then
    // a restart - which must keep instance_id and take a new system_id - silently cannot happen.
    if (is_guid(contract.instance_id) && lower(contract.instance_id) == lower(contract.system_id)) {
        bad("system_id", "must differ from instance_id: the product id outlives any one compute system");
    }

    std::error_code ec;
    if (contract.layer_files.empty()) {
        bad("layer_files", "the layer's Files directory is required");
    } else if (!fs::is_directory(contract.layer_files, ec)) {
        bad("layer_files", "not a directory: " + path_utf8(contract.layer_files));
    } else if (!fs::exists(contract.layer_files / L"Windows\\System32\\config\\SYSTEM", ec)) {
        bad("layer_files", "does not look like a layer: Windows\\System32\\config\\SYSTEM is missing");
    }

    if (contract.instance_disk.empty()) {
        bad("instance_disk", "the writable disk is required");
    } else if (!contract.instance_disk.is_absolute()) {
        bad("instance_disk", "must be an absolute path");
    } else if (!fs::exists(contract.instance_disk, ec)) {
        bad("instance_disk", "does not exist yet: create the instance storage first");
    }

    if (contract.guest_state.empty()) bad("guest_state", "the guest state file path is required");
    else if (!contract.guest_state.is_absolute()) bad("guest_state", "must be an absolute path");

    if (contract.memory_mb < 512) bad("memory_mb", "a Windows GUI guest needs at least 512 MB");
    if (contract.processor_count == 0) bad("processor_count", "must be at least 1");
    if (contract.owner.empty()) bad("owner", "the compute system owner must say who made it");

    // Restore-from-template is optional; when asked for, the id must be a compute-system GUID and the
    // saved-state path must be absolute and present, so a typo fails here rather than at PowerOnRestore.
    if (!contract.restore_template_id.empty() && !is_guid(contract.restore_template_id)) {
        bad("restore_template_id", "must be a GUID in 8-4-4-4-12 form");
    }
    if (!contract.restore_runtime_state.empty()) {
        const fs::path vmrs(wide(contract.restore_runtime_state));
        if (!vmrs.is_absolute()) bad("restore_runtime_state", "must be an absolute path");
        else if (!fs::exists(vmrs, ec)) bad("restore_runtime_state", "does not exist: " + contract.restore_runtime_state);
    }

    return problems;
}

Json boot_document(const BootContract& contract) {
    const auto problems = check_boot_contract(contract);
    if (!problems.empty()) {
        std::string text;
        for (const auto& p : problems) {
            if (!text.empty()) text += "; ";
            text += p.field + ": " + p.reason;
        }
        throw Error("boot_contract_invalid", text);
    }

    // What follows is the CmFirstBoot document with four deliberate changes:
    //
    //  1. Owner is ours, not "CmService". The platform's own records say who made a compute system,
    //     and claiming to be the service would make our instances indistinguishable from its.
    //  2. ShouldTerminateOnLastHandleClosed defaults to false. The platform's pipeline VMs are meant
    //     to die with the client that drove them; ours are meant to keep running with no window and
    //     no viewer, which is the whole point, so the instance must outlive dbictl's handle.
    //  3. No network. Nothing in P4 needs one, and adding one is a change to the host's networking.
    //  4. EnhancedModeVideo carries no AccessSids. The platform grants the launching user's SID so a
    //     viewer can attach; we attach none, and the named pipe is left for later.
    Json memory{{"SizeInMB", contract.memory_mb}};
    if (!contract.memory_backing.empty()) memory["Backing"] = contract.memory_backing;
    if (!contract.hosting_process_suffix.empty()) {
        memory["HostingProcessNameSuffix"] = contract.hosting_process_suffix;
    }
    if (contract.memory_sharing) {
        memory["BackingPageSize"] = "Small";
        memory["FaultClusterSizeShift"] = 4;
        memory["DirectMapFaultClusterSizeShift"] = 4;
        memory["EnablePrivateCompressionStore"] = true;
        memory["EnableHotHint"] = true;
        memory["EnableColdHint"] = true;
        memory["SharedMemoryMB"] = 2048;
        memory["EnableEpf"] = true;
        memory["EnableDeferredCommit"] = true;
    }

    Json processor{{"Count", contract.processor_count},
                   {"EnablePerfmonPmu", true},
                   {"SynchronizeHostFeatures", true},
                   {"EnableSchedulerAssist", true},
                   {"DefaultVpCpuPriority", 10},
                   {"EnableProcessorIdling", true}};

    Json attachment{{"Type", "VirtualDisk"},
                    {"Path", path_utf8(contract.instance_disk)},
                    {"CachingMode", "ReadOnlyCached"},
                    {"NoWriteHardening", true},
                    {"DisableExpansionOptimization", true},
                    {"IgnoreRelativeLocator", true},
                    {"CaptureIoAttributionContext", true},
                    {"SupportCompressedVolumes", true}};

    // ReparseBaseLayer is what makes the host's files readable through the share without copying
    // them: the placeholders in the layer point at the host, and the share resolves them.
    Json os_share{{"Name", "os"},
                  {"Path", path_utf8(contract.layer_files)},
                  {"Options", Json{{"ReadOnly", true},
                                   {"TakeBackupPrivilege", true},
                                   {"NoDirectmap", true},
                                   {"NoLocks", true},
                                   {"ReparseBaseLayer", true},
                                   {"PseudoOplocks", true},
                                   {"PseudoDirnotify", true},
                                   {"SupportCloudFiles", true}}}};

    Json devices{{"Scsi", Json{{"primary", Json{{"Attachments", Json{{"0", attachment}}},
                                                {"DisableInterruptBatching", true}}}}},
                 {"VirtualSmb", Json{{"Shares", Json::array({os_share})},
                                     {"DirectFileMappingInMB", contract.direct_file_mapping_mb == 0 ? contract.memory_mb
                                                                                   : contract.direct_file_mapping_mb}}}};
    if (contract.configure_guest) {
        devices["HvSocket"] = hvsocket_service_table(contract.match_platform_document);
        Json connection{{"NamedPipe", "\\\\.\\pipe\\" + contract.system_id}};
        // AccessSids is the pipe's ACL: the platform grants the launching user's SID so a viewer can
        // open the pipe (H-16). We do the same when a SID was provided, which is what turns the pipe from
        // "created but unreachable" into one a WindowsSandboxClient of the same user can attach to.
        if (!contract.video_access_sid.empty()) {
            connection["AccessSids"] = Json::array({contract.video_access_sid});
        }
        devices["EnhancedModeVideo"] = Json{{"ConnectionOptions", connection}};
        devices["Licensing"] = Json{{"ContainerID", "00000000-0000-0000-0000-000000000000"},
                                    {"PackageFamilyNames", Json::array()}};
        devices["Battery"] = Json::object();
        devices["KernelIntegration"] = Json::object();
    }
    if (!contract.crash_dump.empty()) {
        devices["GuestCrashReporting"] =
            Json{{"WindowsCrashSettings", Json{{"DumpFileName", path_utf8(contract.crash_dump)},
                                               {"MaxDumpSize", 1140850688},
                                               {"DumpType", "Summary"}}}};
    }

    Json values = Json::array();
    values.push_back(Json{{"Key", Json{{"Hive", "System"}, {"Name", ""}}},
                          {"Name", "ForceImcUpdate"},
                          {"Type", "DWord"},
                          {"DWordValue", 1}});
    values.push_back(add_value("ControlSet001\\Control", "ContainerId", "String", contract.system_id));
    values.push_back(add_value("ControlSet001\\Control", "ContainerType", "DWord", 4));
    values.push_back(add_value("ControlSet001\\Control\\ComputerName\\ComputerName", "ComputerName", "String",
                               guest_computer_name(contract.system_id)));
    // Not in the platform's creation document (H-104). Kept by default, dropped for the comparison.
    if (!contract.match_platform_document) {
        values.push_back(add_value("ControlSet001\\Control\\Containers", "FirstBootExperienceEnabled",
                                   "DWord", contract.first_boot_experience ? 1 : 0));
    }
    values.push_back(add_value("ControlSet001\\Control\\CrashControl", "CrashDumpEnabled", "DWord", 2));
    values.push_back(add_value("ControlSet001\\Control\\Session Manager", "NumberOfInitialSessions", "DWord", 2));
    if (!contract.match_platform_document) append_agent_notification(values);
    append_container_user_logger(values);
    values.push_back(add_value("ControlSet001\\Services\\Tcpip\\Parameters", "NV HostName", "String",
                               contract.system_id));

    Json guest_state{{"GuestStateFilePath", path_utf8(contract.guest_state)}};
    if (contract.transient_guest_state) guest_state["ForceTransientState"] = true;

    Json uefi = Json::object();
    if (!contract.no_boot_entry) {
        uefi["BootThis"] = Json{{"DeviceType", "VmbFs"},
                                {"DevicePath", "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"}};
    }
    if (contract.secure_boot_template == "skip") {
        uefi["ApplySecureBootTemplate"] = "Skip";
    } else if (!contract.secure_boot_template.empty()) {
        uefi["ApplySecureBootTemplate"] = "Apply";
        // The two templates Hyper-V ships. "windows" is the one a Windows guest expects.
        uefi["SecureBootTemplateId"] = contract.secure_boot_template == "uefi-ca"
                                           ? "272e7447-90a4-4563-a4b9-8e4ab00526ce"
                                           : "1734c6e8-3154-4dda-ba5f-a874cc483422";
    }
    if (contract.uefi_debugger) uefi["EnableDebugger"] = true;
    if (!contract.firmware_console_pipe.empty()) {
        uefi["Console"] = contract.uefi_console.empty() ? "ComPort1" : contract.uefi_console;
        uefi["StopOnBootFailure"] = true;
        devices["ComPorts"] = Json{{"0", Json{{"NamedPipe", contract.firmware_console_pipe}}}};
    }

    Json machine{{"StopOnReset", contract.stop_on_reset},
                 {"Chipset", Json{{"Uefi", uefi}}},
                 {"ComputeTopology", Json{{"Memory", memory}, {"Processor", processor}}},
                 {"Devices", devices},
                 {"GuestState", guest_state},
                 {"LaunchOptions", Json{{"Type", "None"}}},
                 {"GuestConnection", Json{{"UseConnectedSuspend", true}, {"UseHostTimeZone", true}}}};
    if (contract.configure_guest) machine["RegistryChanges"] = Json{{"AddValues", values}};
    // Restore from a zygote template instead of cold-booting the layer (H-16). The platform's per-VM
    // Sandbox boots this way, and it is the only path that reaches 18601 for these layers (a cold boot
    // resets in ~0.2s, H-66/H-77). TemplateSystemId restores a live template system; RuntimeStateFilePath
    // restores a saved .vmrs (H-20). The firmware/BootThis block stays, as the platform's own document
    // keeps it alongside RestoreState.
    if (!contract.restore_template_id.empty() || !contract.restore_runtime_state.empty()) {
        Json restore = Json::object();
        if (!contract.restore_template_id.empty()) restore["TemplateSystemId"] = contract.restore_template_id;
        if (!contract.restore_runtime_state.empty()) restore["RuntimeStateFilePath"] = contract.restore_runtime_state;
        machine["RestoreState"] = restore;
    }

    Json document{{"Owner", contract.owner},
                  {"SchemaVersion", Json{{"Major", 2}, {"Minor", 4}}},
                  {"VirtualMachine", machine},
                  {"ShouldTerminateOnLastHandleClosed", contract.terminate_on_last_handle_closed}};
    // Left out by default. \ContainerManager is the container service's own object directory; asking
    // for a job inside it from a process that is not that service is asking for a path that, from
    // here, is not there.
    if (!contract.job_name.empty()) document["JobName"] = contract.job_name;
    return document;
}
}
