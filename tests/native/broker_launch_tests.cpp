// Real command-line decoding and authenticated IPC. No VM backend is called.
#include "runtime/broker_launch.hpp"
#include "runtime/workspace_broker.hpp"
#include <shellapi.h>
#include <atomic>
#include <iostream>
#include <thread>

using namespace dbi;
using namespace dbi::workspace;
namespace {
void expect(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
}
int main() {
    try {
        for (const auto* path : {L"C:\\plain", L"C:\\space and 한글\\", L"C:\\ampersand & percent % (name)"}) {
            const auto line = L"dbictl.exe " + broker_arguments(fs::path(path));
            int count = 0;
            auto* args = CommandLineToArgvW(line.c_str(), &count);
            expect(args != nullptr, "Windows argument decoding failed");
            const bool ok = count == 6 && std::wstring(args[1]) == L"workspace" &&
                std::wstring(args[2]) == L"serve" && std::wstring(args[3]) == L"--native-context" &&
                std::wstring(args[4]) == L"--root" && std::wstring(args[5]) == path;
            LocalFree(args);
            expect(ok, "broker root did not round-trip as one argument");
        }
        bool refused = false;
        try { (void)broker_arguments(fs::path(L"relative")); }
        catch (const Error&) { refused = true; }
        expect(refused, "relative broker root admitted");
        refused = false;
        try {
            auto invalid = std::wstring(L"C:\\root"); invalid.push_back(L'\0'); invalid += L"hidden";
            (void)broker_arguments(fs::path(invalid));
        } catch (const Error&) { refused = true; }
        expect(refused, "embedded NUL admitted");
        const auto root = executable_directory() / L"broker-launch-tests" / wide(new_id());
        fs::create_directories(root.parent_path());
        std::atomic<bool> vm_called = false;
        std::exception_ptr failure;
        std::jthread broker([&](std::stop_token stop) {
            try {
                serve_broker(root, [&](const Json&, std::stop_token, const Events&) -> Json {
                    vm_called = true; throw std::runtime_error("VM backend must not run");
                }, stop);
            } catch (...) { failure = std::current_exception(); }
        });
        const auto response = call_broker(root, {{"method", "broker_context"}, {"client_binary", own_binary_sha256()}}, 5000);
        expect(response.value("ok", false), "context handshake failed");
        const auto& context = response.at("result");
        const auto owner = current_identity();
        expect(context.at("pid") == GetCurrentProcessId() && context.at("in_job") == process_in_job() &&
            context.at("user_sid") == owner.sid && context.at("integrity_rid") == owner.integrity &&
            context.at("binary_sha256") == own_binary_sha256(), "context must describe the real server process");
        const auto wrong_build = call_broker(root, {{"method", "broker_context"}, {"client_binary", std::string(64, '0')}});
        expect(!wrong_build.value("ok", true) && wrong_build.at("error").at("code") == "broker_version_mismatch",
            "wrong build admitted to launch handshake");
        expect(!vm_called, "handshake started VM work");
        broker.request_stop(); broker.join();
        if (failure) std::rethrow_exception(failure);
        std::cout << "PASS argument boundaries, real context handshake, build mismatch, no VM dispatch\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
