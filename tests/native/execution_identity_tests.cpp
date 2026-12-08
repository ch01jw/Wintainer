// Each privilege mutation is in an owned child of this test, never another
// process or Windows service. No CM/servicing/VM operation is linked to a case.
#include "common/execution_identity.hpp"
#include "image/build_worker.hpp"
#include <sddl.h>
#include <iostream>

using namespace dbi;
namespace {
void expect(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
Handle own_token() {
    HANDLE raw{};
    expect(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
        &raw) != 0, "owned token open");
    return Handle(raw);
}
LUID debug_id() { LUID id{}; expect(LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &id) != 0, "debug privilege lookup"); return id; }
void set_debug(HANDLE token, DWORD attributes) {
    TOKEN_PRIVILEGES change{}; change.PrivilegeCount = 1; change.Privileges[0] = {debug_id(), attributes};
    SetLastError(ERROR_SUCCESS);
    const BOOL changed = AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr);
    const auto error = GetLastError();
    expect(changed && error == ERROR_SUCCESS, "owned child debug privilege mutation");
}
bool refused(const char* code) {
    try { (void)prepare_high_execution_context(); }
    catch (const Error& error) { return error.code() == code; }
    return false;
}
}
int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 3 && std::wstring(argv[1]) == L"--case") {
            const std::wstring mode(argv[2]);
            if (mode == L"disabled") {
                const auto token = own_token(); set_debug(token.get(), 0);
                const auto first = prepare_high_execution_context();
                expect(first.at("se_debug_was_enabled") == false && first.at("se_debug_enabled") == true,
                    "disabled SeDebug was not explicitly enabled and read back");
                expect(prepare_high_execution_context().at("se_debug_was_enabled") == true,
                    "process-lifetime privilege policy was not retained");
            } else if (mode == L"missing") {
                const auto token = own_token(); set_debug(token.get(), SE_PRIVILEGE_REMOVED);
                expect(refused("execution_privilege_failed"), "missing privilege silently admitted");
            } else if (mode == L"medium") {
                expect(refused("execution_identity_mismatch"), "real Medium child admitted");
            } else if (mode == L"impersonated") {
                expect(ImpersonateSelf(SecurityIdentification) != 0, "self impersonation fixture");
                struct Revert { ~Revert() { if (!RevertToSelf()) std::terminate(); } } revert;
                expect(refused("execution_identity_mismatch"), "identification thread token admitted");
            } else throw std::runtime_error("unknown case");
            return 0;
        }
        std::wstring exe(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        expect(size && size < exe.size(), "test executable identity"); exe.resize(size);
        for (const auto* mode : {L"disabled", L"missing", L"impersonated", L"medium"}) {
            Handle restricted;
            if (std::wstring_view(mode) == L"medium") {
                const auto token = own_token();
                LUID_AND_ATTRIBUTES remove{debug_id(), 0}; HANDLE raw{};
                expect(CreateRestrictedToken(token.get(), 0, 0, nullptr, 1, &remove, 0, nullptr, &raw) != 0,
                    "owned restricted-token fixture");
                restricted = Handle(raw);
                PSID sid{};
                expect(ConvertStringSidToSidW(L"S-1-16-8192", &sid) != 0, "Medium SID fixture");
                struct Free { PSID sid; ~Free() { LocalFree(sid); } } keep{sid};
                TOKEN_MANDATORY_LABEL label{{sid, SE_GROUP_INTEGRITY}};
                expect(SetTokenInformation(restricted.get(), TokenIntegrityLevel, &label,
                    static_cast<DWORD>(sizeof(label) + GetLengthSid(sid))) != 0, "owned Medium token fixture");
            }
            const auto result = image::run_build_worker(fs::path(exe), L"--case " + std::wstring(mode),
                restricted.get(), 5000, [](const Json&) {});
            if (!result.value("successful", false)) std::cerr << result.dump(2) << '\n';
            expect(result.value("successful", false), "owned identity case failed");
            std::cout << "PASS " << utf8(mode) << '\n';
        }
        std::cout << "4 actual-token execution identity invariants passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
