#include <winsock2.h>
#include <ws2tcpip.h>
#include "runtime/workspace_view.hpp"
#include "runtime/workspace_broker.hpp"
#include <bcrypt.h>
#include <atomic>
#include <thread>
#include <fstream>
#include <iostream>
#include <iterator>

namespace dbi::workspace {
namespace view_http {
bool parse_head(std::string_view head, Request& request) {
    const auto line_end = head.find("\r\n");
    if (line_end == std::string_view::npos) return false;
    const auto line = head.substr(0, line_end);
    const auto first = line.find(' '), second = line.rfind(' ');
    if (first == std::string_view::npos || second == first || line.substr(second + 1).rfind("HTTP/1.", 0) != 0) return false;
    request.method = std::string(line.substr(0, first));
    const auto target = line.substr(first + 1, second - first - 1);
    if (target.empty() || target.front() != '/') return false;
    const auto question = target.find('?');
    request.path = std::string(target.substr(0, question));
    if (question != std::string_view::npos) {
        auto rest = target.substr(question + 1);
        while (!rest.empty()) {
            const auto amp = rest.find('&');
            const auto pair = rest.substr(0, amp);
            const auto equals = pair.find('=');
            if (equals != std::string_view::npos)
                request.query[url_decode(pair.substr(0, equals))] = url_decode(pair.substr(equals + 1));
            if (amp == std::string_view::npos) break;
            rest = rest.substr(amp + 1);
        }
    }
    auto rest = head.substr(line_end + 2);
    while (!rest.empty()) {
        const auto end = rest.find("\r\n");
        const auto header = rest.substr(0, end);
        if (header.empty()) break;
        const auto colon = header.find(':');
        if (colon == std::string_view::npos || colon == 0) return false;
        std::string name(header.substr(0, colon));
        for (auto& c : name) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        auto value = header.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        request.headers[name] = std::string(value);
        if (end == std::string_view::npos) break;
        rest = rest.substr(end + 2);
    }
    return true;
}
std::string url_decode(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') { out += ' '; continue; }
        if (text[i] == '%' && i + 2 < text.size() && isxdigit(static_cast<unsigned char>(text[i + 1])) &&
            isxdigit(static_cast<unsigned char>(text[i + 2]))) {
            out += static_cast<char>(std::stoi(std::string(text.substr(i + 1, 2)), nullptr, 16));
            i += 2;
            continue;
        }
        out += text[i];
    }
    return out;
}
bool host_allowed(const std::string& host, unsigned short port) {
    const auto suffix = ":" + std::to_string(port);
    return host == "127.0.0.1" + suffix || host == "localhost" + suffix;
}
bool token_matches(const std::string& given, const std::string& token) {
    if (given.size() != token.size() || token.empty()) return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < token.size(); ++i) difference |= static_cast<unsigned char>(given[i] ^ token[i]);
    return difference == 0;
}
bool frame_path_inside(const fs::path& root, const std::string& id, const fs::path& frame) {
    if (!valid_id(id) || frame.extension() != L".png") return false;
    const auto stem = utf8(frame.stem().native());
    if (!valid_id(stem)) return false;
    std::error_code error;
    const auto expected = fs::weakly_canonical(root / L"workspaces" / wide(id), error);
    if (error) return false;
    const auto actual = fs::weakly_canonical(frame.parent_path(), error);
    return !error && actual == expected;
}
Json input_action(const Json& body) {
    if (!body.is_object() || !body.contains("cmd") || !body["cmd"].is_string())
        throw Error("invalid_action", "Viewer input needs a cmd");
    const auto cmd = body["cmd"].get<std::string>();
    if (cmd != "click" && cmd != "type" && cmd != "key")
        throw Error("invalid_action", "The viewer forwards only click, type and key");
    if (!body.contains("hwnd") || !body.contains("pid"))
        throw Error("invalid_action", "Viewer input must name its window");
    // Every field is passed through unchanged, so an unknown one is refused by
    // validate_action instead of being dropped here where nobody would notice.
    Json action = body;
    validate_action(action);  // field set, ranges and types: the broker's own rules
    return action;
}
}

namespace {
using namespace view_http;
std::atomic<bool> stopping{false};
std::atomic<SOCKET> active_listener{INVALID_SOCKET};
// First Ctrl+C: stop the loop and close the listening socket so a blocked select
// returns. A second Ctrl+C falls through to the default handler (terminate).
BOOL WINAPI on_console(DWORD) {
    if (stopping.exchange(true)) return FALSE;
    const SOCKET listener = active_listener.exchange(INVALID_SOCKET);
    if (listener != INVALID_SOCKET) closesocket(listener);
    return TRUE;
}

std::string random_token() {
    unsigned char bytes[16]{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        throw Error("random_failed", "Could not create the viewer token");
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (const auto b : bytes) { out += digits[b >> 4]; out += digits[b & 15]; }
    return out;
}
bool send_all(SOCKET socket, const char* data, size_t size) {
    while (size) {
        const int sent = send(socket, data, static_cast<int>(size < 65536 ? size : 65536), 0);
        if (sent <= 0) return false;
        data += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}
void respond(SOCKET socket, int status, const char* reason, const std::string& type, const std::string& body,
             const std::string& extra = {}) {
    const auto head = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\nContent-Type: " + type +
        "\r\nContent-Length: " + std::to_string(body.size()) +
        "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n" + extra + "\r\n";
    if (send_all(socket, head.data(), head.size())) send_all(socket, body.data(), body.size());
}
void respond_json(SOCKET socket, int status, const Json& value) {
    respond(socket, status, status == 200 ? "OK" : "Error", "application/json; charset=utf-8",
            value.dump(-1, ' ', false, Json::error_handler_t::replace));
}
// One absolute deadline per request rather than a fresh timeout per recv: the
// loop is single-threaded and a trickling client must not keep it from accept.
bool recv_before(SOCKET socket, char* buffer, int size, ULONGLONG deadline, int& got) {
    const auto now = GetTickCount64();
    if (now >= deadline) return false;
    const DWORD remaining = static_cast<DWORD>(deadline - now);
    // The deadline guarantee rests on this re-arm; refuse the request rather than fall back.
    if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&remaining), sizeof(remaining))) return false;
    got = recv(socket, buffer, size, 0);
    return got > 0;
}
// Reads one request: headers up to 16 KiB, then a body up to 64 KiB by Content-Length.
bool read_request(SOCKET socket, Request& request, std::string& body) {
    const auto deadline = GetTickCount64() + 5000;
    std::string data;
    char buffer[4096];
    size_t head_end = std::string::npos;
    while ((head_end = data.find("\r\n\r\n")) == std::string::npos) {
        if (data.size() > 16384) return false;
        int got = 0;
        if (!recv_before(socket, buffer, sizeof(buffer), deadline, got)) return false;
        data.append(buffer, static_cast<size_t>(got));
    }
    if (head_end > 16384) return false;  // the head itself is over the limit, however it arrived
    if (!parse_head(std::string_view(data).substr(0, head_end + 2), request)) return false;
    size_t length = 0;
    if (const auto found = request.headers.find("content-length"); found != request.headers.end()) {
        if (found->second.empty() || found->second.size() > 6 ||
            found->second.find_first_not_of("0123456789") != std::string::npos) return false;
        length = std::stoul(found->second);
        if (length > 65536) return false;
    }
    body = data.substr(head_end + 4);
    while (body.size() < length) {
        int got = 0;
        if (!recv_before(socket, buffer, sizeof(buffer), deadline, got)) return false;
        body.append(buffer, static_cast<size_t>(got));
    }
    body.resize(length);
    return true;
}
Json control(const fs::path& root, const std::string& id, const Json& action) {
    // A dead broker must be reported at once, not after a 20 s pipe wait: this loop is
    // single-threaded and the page polls every second, so a long wait would queue every
    // other request behind it. The ping is cheap; the control call then gets a budget just
    // above the broker's own 7 s guest command timeout.
    try { (void)call_broker(root, {{"method", "ping"}}, 1000); }
    catch (const Error& error) {
        if (error.code() == "broker_unavailable") throw Error("broker_gone", "No workspace broker is listening");
        // broker_busy (another client holds the single pipe instance) is passed through:
        // the page retries on the next tick instead of this loop waiting on it.
        throw;
    }
    const auto response = call_broker(root, {{"method", "control"}, {"id", id}, {"action", action}}, 9000);
    if (!response.value("ok", false)) {
        const auto error = response.value("error", Json::object());
        throw Error(error.value("code", "broker_error"), error.value("message", "Broker refused the request"));
    }
    return response.at("result");
}

void handle(SOCKET socket, const fs::path& root, const std::string& id, const std::string& token, unsigned short port) {
    Request request;
    std::string body;
    if (!read_request(socket, request, body)) return respond(socket, 400, "Bad Request", "text/plain", "bad request");
    const auto host = request.headers.find("host");
    if (host == request.headers.end() || !host_allowed(host->second, port))
        return respond(socket, 403, "Forbidden", "text/plain", "host not allowed");
    const auto given = request.query.find("t");
    if (given == request.query.end() || !token_matches(given->second, token))
        return respond(socket, 403, "Forbidden", "text/plain", "token required");
    try {
        if (request.method == "GET" && request.path == "/") {
            return respond(socket, 200, "OK", "text/html; charset=utf-8", view_page(token, id),
                "Content-Security-Policy: default-src 'none'; img-src blob:; style-src 'unsafe-inline'; "
                "script-src 'nonce-" + token + "'; connect-src 'self'; frame-ancestors 'none'\r\n"
                "Referrer-Policy: no-referrer\r\n");
        }
        if (request.method == "GET" && request.path == "/windows") {
            const auto result = control(root, id, {{"cmd", "windows"}});
            return respond_json(socket, 200, result.value("reply", Json::object()));
        }
        if (request.method == "GET" && request.path == "/frame") {
            Json action{{"cmd", "capture"}};
            for (const auto* key : {"hwnd", "pid"}) {
                const auto value = request.query.find(key);
                if (value == request.query.end() || value->second.empty() ||
                    value->second.size() > 20 || value->second.find_first_not_of("0123456789") != std::string::npos)
                    return respond(socket, 400, "Bad Request", "text/plain", "hwnd and pid required");
                action[key] = std::stoull(value->second);
            }
            validate_action(action);
            const auto result = control(root, id, action);
            if (!result.value("acknowledged", false) || !result.contains("frame"))
                return respond_json(socket, 502, {{"error", "capture_failed"}, {"reply", result.value("reply", Json())}});
            const fs::path frame = wide(result.at("frame").get<std::string>());
            if (!frame_path_inside(root, id, frame))
                return respond(socket, 502, "Bad Gateway", "text/plain", "unexpected frame location");
            std::ifstream file(frame, std::ios::binary);
            std::string png((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            const bool readable = file.is_open() && png.size() > 8 && png.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0;
            file.close();
            // An unreadable frame is reported, never served as an empty image; the file stays for inspection.
            if (!readable) return respond_json(socket, 502, {{"error", "frame_unreadable"}});
            std::error_code ignored;
            fs::remove(frame, ignored);  // the viewer consumes its own capture; nothing accumulates
            return respond(socket, 200, "OK", "image/png", png);
        }
        if (request.method == "POST" && request.path == "/input") {
            // JSON only: an HTML form from another origin cannot send this type without a
            // CORS preflight, and no CORS headers are ever issued, so the preflight fails.
            const auto type = request.headers.find("content-type");
            if (type == request.headers.end() || type->second.rfind("application/json", 0) != 0)
                return respond(socket, 415, "Unsupported Media Type", "text/plain", "application/json required");
            const auto action = input_action(Json::parse(body));
            const auto result = control(root, id, action);
            return respond_json(socket, 200, {{"acknowledged", result.value("acknowledged", false)},
                                              {"reply", result.value("reply", Json())}});
        }
        respond(socket, 404, "Not Found", "text/plain", "not found");
    } catch (const Error& error) {
        // The viewer's own refusals are 400; what the broker or the guest reported is 502.
        const bool local = error.code() == "invalid_action" || error.code() == "invalid_request" ||
                           error.code() == "invalid_arguments";
        const bool later = error.code() == "broker_gone" || error.code() == "broker_busy";
        const int status = local ? 400 : later ? 503 : 502;
        const Json failure{{"error", error.code()}, {"message", error.what()}};
        respond(socket, status, status == 503 ? "Service Unavailable" : "Error", "application/json; charset=utf-8",
                failure.dump(-1, ' ', false, Json::error_handler_t::replace), later ? "Retry-After: 1\r\n" : "");
    } catch (const std::exception&) {
        respond_json(socket, 400, {{"error", "invalid_request"}});
    }
}
}

int serve_view(const fs::path& root, const std::string& id, unsigned short port, std::stop_token stop,
               const std::function<void(const std::string&, unsigned short)>& ready) {
    if (!valid_id(id)) throw Error("invalid_arguments", "Use a canonical workspace --id");
    const auto status = call_broker(root, {{"method", "status"}, {"id", id}});
    if (!status.value("ok", false)) throw Error("workspace_unavailable", "The broker does not know this workspace");
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) throw Error("socket_failed", "Winsock unavailable");
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) throw Error("socket_failed", "Could not create the viewer socket");
    // Close ownership of the listener is decided by one atomic exchange, shared with the
    // console handler, so neither an early throw nor Ctrl+C can close it twice or close a
    // reused handle. Published before bind so every throw path below still closes it.
    struct ListenerCloser {
        SOCKET s;
        ~ListenerCloser() {
            SOCKET expected = s;
            if (active_listener.compare_exchange_strong(expected, INVALID_SOCKET)) closesocket(s);
        }
    } closer{listener};
    active_listener = listener;
    struct Closer { SOCKET s; ~Closer() { closesocket(s); } };
    BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // never reachable from another machine
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 8))
        throw Error("socket_failed", "Could not listen on the viewer port");
    int size = sizeof(address);
    if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) || !address.sin_port)
        throw Error("socket_failed", "Could not determine the viewer port");
    const auto bound = ntohs(address.sin_port);
    const auto token = random_token();
    if (ready) ready("http://127.0.0.1:" + std::to_string(bound) + "/?t=" + token, bound);
    while (!stop.stop_requested() && !stopping) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval wait{0, 500000};
        const int signalled = select(0, &readable, nullptr, nullptr, &wait);
        if (signalled == SOCKET_ERROR) {
            if (stopping) break;  // the console handler closed the listener under us
            throw Error("socket_failed", "Viewer accept failed");
        }
        if (!signalled) continue;
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
        Closer client_closer{client};
        const DWORD timeout = 5000;  // same budget as the request deadline; a non-reading client is cut per chunk
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        handle(client, root, id, token, bound);
    }
    return 0;
}

namespace {
std::wstring quote_argument(std::wstring_view text) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'"') out += L'\\';
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}
}

Json open_window(const fs::path& root, const std::string& id, const fs::path& report) {
    if (!valid_id(id)) throw Error("invalid_arguments", "Use a canonical workspace --id");
    const auto status = call_broker(root, {{"method", "status"}, {"id", id}});
    if (!status.value("ok", false) || !status.contains("result") || !status["result"].is_object())
        throw Error("workspace_unavailable", "The broker does not know this workspace");
    const auto& record = status["result"];
    if (record.value("state", "") != "Running") throw Error("workspace_not_running", "The workspace is not Running");
    const std::string container = record.contains("container_id") && record["container_id"].is_string()
        ? record["container_id"].get<std::string>() : std::string();
    if (!valid_id(container)) throw Error("workspace_not_owned", "The workspace has no container id");
    std::string label = record.contains("label") && record["label"].is_string() ? record["label"].get<std::string>() : std::string();
    if (label.empty()) label = id.substr(0, 8);
    // A window needs an interactive desktop; session 0 (a service, a SYSTEM task) has none to show it on.
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0)
        throw Error("window_needs_desktop", "workspace window must run in an interactive session");
    // DbiView sets this event once its live-view channel is bound and the window is up. It is the only
    // handle the child inherits (PROC_THREAD_ATTRIBUTE_HANDLE_LIST); no job, so the window outlives us.
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    Handle ready(CreateEventW(&inheritable, TRUE, FALSE, nullptr));
    if (!ready) throw Error("window_launch_failed", "Could not create the viewer ready event");
    const auto exe = executable_directory() / L"DbiView.exe";
    auto command = quote_argument(exe.native()) + L" --vmid " + wide(container) + L" --title " + quote_argument(wide(label)) +
                   L" --ready-event " + std::to_wstring(reinterpret_cast<uintptr_t>(ready.get()));
    if (!report.empty()) command += L" --report " + quote_argument(report.native());
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
        throw Error("window_launch_failed", "Could not initialize the viewer handle list");
    struct List { LPPROC_THREAD_ATTRIBUTE_LIST p; ~List() { DeleteProcThreadAttributeList(p); } } list{attributes};
    HANDLE inherited = ready.get();
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited, sizeof(inherited), nullptr, nullptr))
        throw Error("window_launch_failed", "Could not restrict the viewer's inherited handles");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                        &startup.StartupInfo, &child))
        throw Error("window_launch_failed", "Could not start DbiView.exe: " + hex_code(GetLastError()));
    Handle process(child.hProcess), thread(child.hThread);
    const HANDLE waits[2] = {ready.get(), process.get()};
    const DWORD signalled = WaitForMultipleObjects(2, waits, FALSE, 15000);
    Json result{{"workspace_id", id}, {"container_id", container}, {"viewer", "DbiView"}, {"viewer_pid", child.dwProcessId}};
    if (signalled == WAIT_OBJECT_0) {
        result["ok"] = true;
        result["opened"] = true;
        result["note"] = "closing the window does not affect the workspace";
        return result;
    }
    if (signalled != WAIT_OBJECT_0 + 1)
        throw Error("viewer_not_ready", "DbiView (pid " + std::to_string(child.dwProcessId) +
                    ") did not report its window within 15 s and is still running");
    DWORD code = 0;
    if (!GetExitCodeProcess(process.get(), &code)) throw Error("viewer_failed", "Could not read DbiView's exit status");
    if (code == 0) {  // another DbiView already shows this workspace and was brought forward
        result["ok"] = true;
        result["opened"] = false;
        result["already_open"] = true;
        result.erase("viewer_pid");
        return result;
    }
    if (code == 5) throw Error("viewer_busy", "Another DbiView for this workspace is starting or closing; try again");
    if (code >= 10000 && code < 20000)
        throw Error("viewer_bind_failed", "DbiView could not open the workspace's live-view channel (WSA " + std::to_string(code) + ")");
    throw Error("viewer_failed", "DbiView exited with " + hex_code(code));
}

int view(const fs::path& root, const std::string& id, unsigned short port) {
    SetConsoleCtrlHandler(on_console, TRUE);
    std::stop_source source;
    std::jthread watcher([&source](std::stop_token token) {
        while (!token.stop_requested() && !stopping) Sleep(100);
        source.request_stop();
    });
    const auto result = serve_view(root, id, port, source.get_token(), [&id](const std::string& url, unsigned short) {
        std::cout << Json{{"viewer", url}, {"workspace", id},
                          {"note", "loopback only; stop with Ctrl+C; the workspace is not affected"}}.dump() << std::endl;
    });
    watcher.request_stop();
    return result;
}
}
