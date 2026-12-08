#pragma once
#include "runtime/workspace.hpp"
#include <functional>
#include <map>
#include <stop_token>

namespace dbi::workspace {
// A local browser viewer for one workspace: it shows window-targeted captures and
// forwards clicks, text and keys through the broker. It never touches the VM's
// lifetime; closing it changes nothing in the workspace. Loopback only, with a
// per-run token and a Host check against other local pages and DNS rebinding.
int view(const fs::path& root, const std::string& id, unsigned short port);
// The loop itself: serves until `stop` is requested. `ready` receives the full URL
// (with token) once the socket is bound. The CLI entry above wraps it with Ctrl+C.
int serve_view(const fs::path& root, const std::string& id, unsigned short port, std::stop_token stop,
               const std::function<void(const std::string& url, unsigned short bound)>& ready);
std::string view_page(const std::string& token, const std::string& id);
// The DbiView window for one workspace (D-20261029-02): resolves the container id through the broker
// and starts DbiView.exe (next to dbictl), which shows the guest agent's live view over HvSocket. Returns
// at once; the window is its own process and closing it changes nothing in the workspace. `report`
// (optional) is where DbiView writes its stream counters on exit.
Json open_window(const fs::path& root, const std::string& id, const fs::path& report = {});

// Pure pieces, kept apart for tests.
namespace view_http {
struct Request {
    std::string method, path;
    std::map<std::string, std::string> query, headers;  // header names lower-case
};
// Parses the request line and headers (up to the blank line). False on anything malformed.
bool parse_head(std::string_view head, Request& request);
std::string url_decode(std::string_view text);
bool host_allowed(const std::string& host, unsigned short port);
bool token_matches(const std::string& given, const std::string& token);
// A frame path the broker returned must be a canonical-GUID .png directly in this
// workspace's own capture directory before the viewer reads or removes it.
bool frame_path_inside(const fs::path& root, const std::string& id, const fs::path& frame);
// Builds the broker action for a browser input; only window-targeted click, type
// and key are accepted, then validate_action applies the broker's own rules.
Json input_action(const Json& body);
}
}
