#pragma once
// xibe::util::json_or — read a field of a JSON object somebody else wrote.
//
// nlohmann's value(key, fallback) returns the fallback only when the key is
// ABSENT. Present with another type it throws, so `"url": null` in a cloned
// repo's .xibe/mcp.json took the whole process down. This one answers the
// fallback for both.

#include <string>
#include <type_traits>

#include <nlohmann/json.hpp>

namespace xibe::util {

template <class T>
[[nodiscard]] T json_or(const nlohmann::json& j, const char* key, T fallback) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    if constexpr (std::is_same_v<T, std::string>) return it->is_string() ? it->template get<T>() : fallback;
    else if constexpr (std::is_same_v<T, bool>)   return it->is_boolean() ? it->template get<T>() : fallback;
    else { static_assert(std::is_arithmetic_v<T>); return it->is_number() ? it->template get<T>() : fallback; }
}

}  // namespace xibe::util
