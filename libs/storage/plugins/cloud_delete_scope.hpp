#pragma once

#include <string_view>

namespace falcon::storage::detail {

// Reject roots and dot components before the HTTP client can normalize them.
inline bool safe_delete_key(std::string_view key) {
    if (key.find_first_not_of('/') == key.npos ||
        key.find_first_of("\\?#") != key.npos || key.find('\0') != key.npos)
        return false;
    while (!key.empty()) {
        const auto slash = key.find('/');
        const auto part = key.substr(0, slash);
        if (part == "." || part == "..") return false;
        if (slash == key.npos) break;
        key.remove_prefix(slash + 1);
    }
    return true;
}

inline bool delete_child(std::string_view target, std::string_view key) {
    if (target.back() == '/') target.remove_suffix(1);
    return key.size() > target.size() && key[target.size()] == '/' &&
           key.substr(0, target.size()) == target && safe_delete_key(key);
}

}  // namespace falcon::storage::detail
