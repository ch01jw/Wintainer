// End-to-end check of `dbictl workspace view` on loopback: a real in-process broker
// (named pipe) with a fake runner and a fake controller, the real viewer loop on a
// thread, and a raw HTTP client. No VM, no guest, no host input. The fake
// controller answers `windows` with one window, `capture` by writing a small PNG
// where the real broker would, and echoes input actions.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "runtime/workspace_broker.hpp"
#include "runtime/workspace_view.hpp"
#include <atomic>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using dbi::Json;
using namespace dbi::workspace;
int passed = 0;
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
    ++passed;
    std::cout << "ok " << message << "\n" << std::flush;
}
// A 1x1 PNG (67 bytes) so frame bytes can be recognised without an image library.
const unsigned char kPng[] = {
    0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x01,
    0x00,0x00,0x00,0x01,0x08,0x02,0x00,0x00,0x00,0x90,0x77,0x53,0xDE,0x00,0x00,0x00,0x0C,0x49,0x44,0x41,
    0x54,0x08,0xD7,0x63,0xF8,0xCF,0xC0,0x00,0x00,0x03,0x01,0x01,0x00,0x18,0xDD,0x8D,0xB0,0x00,0x00,0x00,
    0x00,0x49,0x45,0x4E,0x44,0xAE,0x42,0x60,0x82};
Runner fake_runner(std::atomic<int>& active) {
    return [&active](const Json&, std::stop_token stop, const Events& events) {
        const auto container = new_id();
        events({{"phase", "created"}, {"container_id", container}});
        ++active;
        events({{"phase", "running"}, {"container_id", container}});
        while (!stop.stop_requested()) Sleep(5);
        --active;
        events({{"phase", "releasing"}, {"container_id", container}});
        return Json{{"container_created", true}, {"cleaned_up", true}};
    };
}
Controller fake_controller(const dbi::fs::path& root, std::atomic<int>& captures, Json& last_action) {
    return [&, root](const Json& record, const Json& action, std::stop_token) {
        validate_action(action);
        last_action = action;
        const auto id = record.at("id").get<std::string>();
        const auto cmd = action.at("cmd").get<std::string>();
        Json result{{"acknowledged", true}, {"action", cmd}, {"workspace_id", id}, {"task_completed", false}};
        if (cmd == "windows") {
            result["reply"] = {{"ok", true}, {"windows", Json::array({{{"hwnd", 131234}, {"pid", 3628},
                {"class", "DbiGuiProbeWindow"}, {"title", "GuiProbe <b>[A]</b>"}, {"left", 26}, {"top", 26}, {"right", 626}, {"bottom", 426}}})}};
        } else if (cmd == "capture") {
            const auto frames = root / L"workspaces" / dbi::wide(id);
            dbi::fs::create_directories(frames);
            const auto frame = frames / (dbi::wide(new_id()) + L".png");
            std::ofstream(frame, std::ios::binary).write(reinterpret_cast<const char*>(kPng), sizeof(kPng));
            ++captures;
            result["frame"] = dbi::path_utf8(frame);
        } else {
            if (cmd == "type" && action.value("text", "") == "slow") Sleep(2500);  // a long guest command holding the pipe
            result["reply"] = {{"ok", true}, {"delivery", "posted"}, {"posted", 1}, {"requested", 1}};
        }
        return result;
    };
}
struct Response { int status = 0; std::string headers, body; };
Response http(unsigned short port, const std::string& method, const std::string& target, const std::string& host,
              const std::string& body = {}, bool json = true) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET; address.sin_port = htons(port); address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address))) throw std::runtime_error("connect");
    std::string request = method + " " + target + " HTTP/1.1\r\nHost: " + host + "\r\n" +
        (body.empty() ? std::string() : std::string(json ? "Content-Type: application/json\r\n" : "Content-Type: text/plain\r\n") +
                                        "Content-Length: " + std::to_string(body.size()) + "\r\n") +
        "\r\n" + body;
    send(s, request.data(), static_cast<int>(request.size()), 0);
    std::string data; char buffer[4096];
    for (int got; (got = recv(s, buffer, sizeof(buffer), 0)) > 0;) data.append(buffer, static_cast<size_t>(got));
    closesocket(s);
    Response response;
    const auto end = data.find("\r\n\r\n");
    if (end == std::string::npos) return response;
    response.headers = data.substr(0, end);
    response.body = data.substr(end + 4);
    if (data.size() > 12) response.status = std::stoi(data.substr(9, 3));
    return response;
}
}
int main() {
    dbi::workspace::set_host_memory_mb_for_tests(1024ull * 1024ull);  // the starts here do not depend on this PC's memory
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
    try {
        // The broker creates the root itself with its private ACL; a pre-made directory is refused.
        const auto parent = dbi::executable_directory() / L"workspace-view-tests";
        dbi::fs::create_directories(parent);
        const auto root = parent / dbi::wide(new_id());
        std::atomic<int> active = 0, captures = 0;
        Json last_action;
        std::exception_ptr broker_error;
        // The threads use their own stop tokens so a failing check can never hang in a join.
        std::jthread broker([&](std::stop_token stop) {
            try { serve_broker(root, fake_runner(active), stop, fake_controller(root, captures, last_action)); }
            catch (...) { broker_error = std::current_exception(); }
        });
        for (int i = 0; i < 300; ++i) {
            if (broker_error) std::rethrow_exception(broker_error);
            try { call_broker(root, {{"method", "ping"}}, 200); break; } catch (...) { Sleep(20); }
        }
        const auto started = call_broker(root, {{"method", "start"}, {"label", "viewer"}, {"startup_timeout_ms", 30000}});
        const auto id = started.at("result").at("id").get<std::string>();
        for (int i = 0; i < 500; ++i) {
            if (call_broker(root, {{"method", "status"}, {"id", id}}).at("result").at("state") == "Running") break;
            Sleep(10);
        }
        std::string url; unsigned short port = 0;
        std::atomic<bool> ready = false;
        std::jthread viewer([&](std::stop_token stop) {
            serve_view(root, id, 0, stop, [&](const std::string& u, unsigned short p) { url = u; port = p; ready = true; });
        });
        for (int i = 0; i < 500 && !ready; ++i) Sleep(10);
        check(ready && port != 0 && url.rfind("http://127.0.0.1:", 0) == 0, "viewer bound a loopback port and reported its URL");
        const auto token = url.substr(url.find("?t=") + 3);
        check(token.size() == 32 && token.find_first_not_of("0123456789abcdef") == std::string::npos, "token is 128-bit hex");
        const std::string host = "127.0.0.1:" + std::to_string(port), t = "?t=" + token;

        check(http(port, "GET", "/", host).status == 403, "page without token refused");
        check(http(port, "GET", "/" + t, "evil.example:" + std::to_string(port)).status == 403, "foreign Host refused even with token");
        check(http(port, "GET", "/" + t, "127.0.0.1:1").status == 403, "wrong port in Host refused");
        check(http(port, "GET", "/?t=" + std::string(32, '0'), host).status == 403, "wrong token refused");
        auto page = http(port, "GET", "/" + t, host);
        check(page.status == 200 && page.headers.find("Content-Security-Policy") != std::string::npos &&
              page.body.find("nonce=\"" + token + "\"") != std::string::npos, "page served with CSP and nonce");
        check(page.headers.find("Content-Length: " + std::to_string(page.body.size())) != std::string::npos, "content-length matches body");

        auto windows = http(port, "GET", "/windows" + t, host);
        check(windows.status == 200 && Json::parse(windows.body).at("windows").size() == 1, "windows forwarded from the broker");
        check(http(port, "GET", "/frame" + t, host).status == 400, "frame without hwnd/pid refused");
        check(http(port, "GET", "/frame" + t + "&hwnd=abc&pid=1", host).status == 400, "non-numeric frame target refused");
        auto frame = http(port, "GET", "/frame" + t + "&hwnd=131234&pid=3628", host);
        check(frame.status == 200 && frame.body.size() == sizeof(kPng) && memcmp(frame.body.data(), kPng, sizeof(kPng)) == 0 &&
              frame.headers.find("image/png") != std::string::npos, "frame bytes delivered as image/png");
        check(captures == 1 && last_action.at("cmd") == "capture" && last_action.at("hwnd") == 131234 && last_action.at("pid") == 3628,
              "capture was window-targeted");
        bool leftovers = false;
        for (const auto& item : dbi::fs::directory_iterator(root / L"workspaces" / dbi::wide(id)))
            if (item.path().extension() == L".png") leftovers = true;
        check(!leftovers, "delivered frame was removed from the capture directory");

        auto click = http(port, "POST", "/input" + t, host, R"({"cmd":"click","hwnd":131234,"pid":3628,"x":300,"y":200})");
        check(click.status == 200 && Json::parse(click.body).at("acknowledged") == true &&
              last_action.at("cmd") == "click" && last_action.at("x") == 300, "click forwarded as window-targeted action");
        auto typed = http(port, "POST", "/input" + t, host, R"({"cmd":"type","hwnd":131234,"pid":3628,"text":"한글 café"})");
        check(typed.status == 200 && last_action.at("text") == "한글 café", "Korean text forwarded unchanged");
        check(http(port, "POST", "/input" + t, host, R"({"cmd":"run","hwnd":131234,"pid":3628,"exe":"cmd.exe"})").status == 400, "run refused by the viewer");
        check(http(port, "POST", "/input" + t, host, R"({"cmd":"click","x":1,"y":1})").status == 400, "untargeted click refused");
        check(http(port, "POST", "/input" + t, host, R"({"cmd":"click","hwnd":131234,"pid":3628,"x":1,"y":1,"vmid":"x"})").status == 400, "extra field refused");
        check(http(port, "POST", "/input" + t, host, "not json").status == 400, "malformed body refused");
        check(http(port, "POST", "/input" + t, host, R"({"cmd":"click","hwnd":131234,"pid":3628,"x":1,"y":1})", false).status == 415,
              "form-style content type refused (no CORS-free path for other origins)");
        check(page.headers.find("frame-ancestors 'none'") != std::string::npos &&
              page.headers.find("Referrer-Policy: no-referrer") != std::string::npos, "page cannot be framed and sends no referrer");
        {   // slow client: one byte then silence; the viewer must drop it by its deadline and serve the next client
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(port); address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address));
            send(s, "G", 1, 0);
            const auto began = GetTickCount64();
            std::string got; char buffer[64];
            for (int n; (n = recv(s, buffer, sizeof(buffer), 0)) > 0;) got.append(buffer, static_cast<size_t>(n));
            closesocket(s);
            const auto waited = GetTickCount64() - began;
            check(got.rfind("HTTP/1.1 400", 0) == 0 && waited >= 4000 && waited < 9000, "slow client dropped by the request deadline");
            check(http(port, "GET", "/windows" + t, host).status == 200, "next client served after the slow one");
        }
        check(http(port, "POST", "/input" + t, host, R"({"cmd":"capture","hwnd":131234,"pid":3628})").status == 400, "capture not accepted on the input endpoint");
        check(http(port, "GET", "/nothing" + t, host).status == 404, "unknown path");
        check(http(port, "GET", "/..\\x" + t, host).status == 404, "odd path is just unknown");
        {   // oversized header block is rejected before parsing. Just over the limit, so the server has
            // consumed every byte when it closes: unread bytes would make Windows reset the connection
            // and discard the 400 already sent.
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(port); address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address));
            std::string big = "GET / HTTP/1.1\r\nHost: " + host + "\r\nX: " + std::string(16500, 'a') + "\r\n\r\n";
            send(s, big.data(), static_cast<int>(big.size()), 0);
            std::string got; char buffer[256];
            for (int n; (n = recv(s, buffer, sizeof(buffer), 0)) > 0;) got.append(buffer, static_cast<size_t>(n));
            closesocket(s);
            check(got.rfind("HTTP/1.1 400", 0) == 0, "oversized headers refused");
        }
        {   // another client holds the single pipe instance for ~2.5 s: the viewer must not call the broker gone
            std::exception_ptr other_error;
            std::jthread other([&] {
                try { call_broker(root, {{"method", "control"}, {"id", id}, {"action", {{"cmd", "type"}, {"hwnd", 131234}, {"pid", 3628}, {"text", "slow"}}}}, 15000); }
                catch (...) { other_error = std::current_exception(); }
            });
            Sleep(300);
            const auto began = GetTickCount64();
            auto busy = http(port, "GET", "/windows" + t, host);
            const auto waited = GetTickCount64() - began;
            const auto body = busy.body.empty() ? Json::object() : Json::parse(busy.body, nullptr, false);
            const bool ok_or_busy = busy.status == 200 ||
                (busy.status == 503 && body.is_object() && body.value("error", "") == "broker_busy" &&
                 busy.headers.find("Retry-After: 1") != std::string::npos);
            check(ok_or_busy && (busy.status != 503 || waited < 3000), "busy broker is reported as busy (retry), never as gone");
            other.join();
            if (other_error) std::rethrow_exception(other_error);
            check(http(port, "GET", "/windows" + t, host).status == 200, "viewer serves again once the pipe is free");
        }
        check(active == 1 && call_broker(root, {{"method", "status"}, {"id", id}}).at("result").at("state") == "Running",
              "workspace untouched by viewer traffic");
        viewer.request_stop();
        viewer.join();
        check(active == 1 && call_broker(root, {{"method", "status"}, {"id", id}}).at("result").at("state") == "Running",
              "stopping the viewer leaves the workspace running");
        {   // a viewer that outlives its broker reports that at once instead of queueing long pipe waits
            std::atomic<bool> ready2 = false; unsigned short port2 = 0; std::string url2;
            std::jthread viewer2([&](std::stop_token stop) {
                serve_view(root, id, 0, stop, [&](const std::string& u, unsigned short p) { url2 = u; port2 = p; ready2 = true; });
            });
            for (int i = 0; i < 500 && !ready2; ++i) Sleep(10);
            const std::string t2 = "?t=" + url2.substr(url2.find("?t=") + 3), host2 = "127.0.0.1:" + std::to_string(port2);
            call_broker(root, {{"method", "stop"}, {"id", id}});
            broker.request_stop();  // the broker leaves its accept loop on its own stop token
            broker.join();
            const auto began = GetTickCount64();
            auto gone = http(port2, "GET", "/windows" + t2, host2);
            const auto waited = GetTickCount64() - began;
            check(gone.status == 503 && Json::parse(gone.body).at("error") == "broker_gone" && waited < 3000,
                  "dead broker reported as 503 within the ping budget");
            viewer2.request_stop();
            viewer2.join();
        }
        std::cout << passed << " viewer invariants passed; in-process broker, fake controller, loopback HTTP, no VM\n";
        WSACleanup();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << "\n";
        WSACleanup();
        return 1;
    }
}
