#pragma once
#include "common/platform.hpp"
#include <functional>
#include <memory>

namespace dbi::workspace {
// A live attachment belongs to this broker's live runtime, never to a record
// loaded after restart. Destruction closes local handles; it does not claim a
// share was removed. Only successful Remove or confirmed VM absence does that.
class FolderShare {
public:
    virtual ~FolderShare() = default;
    virtual Json description() const = 0;
    virtual Json attach() = 0;
    virtual Json detach() = 0;
};
using ShareFactory = std::function<std::shared_ptr<FolderShare>(const Json&, const Json&)>;
ShareFactory native_share_factory(const fs::path& workspace_root);

// File-only admission, also exercised by tests without loading HCS.
class ShareDirectory {
public:
    ShareDirectory(const fs::path& path, const fs::path& workspace_root);
    const fs::path& path() const { return path_; }
    const Json& identity() const { return identity_; }
private:
    fs::path path_;
    Json identity_;
    std::vector<Handle> pins_;
};
std::string share_guest_path(std::string_view share_id);
Json share_modification(const Json& share, bool add);
}
