#pragma once
// The filesystem path as a UTF-8 std::string, native separators.

#include <maya/core/target.hpp>

#include <filesystem>
#include <string>

namespace xibe::util {

// Windows: path::string() narrows through the ANSI code page (CP1252 on a
// German box) and MSVC THROWS std::system_error on a character it cannot
// represent. One file named "Übera<U+0303><U+033D><U+032A>.hpp" anywhere under
// the workspace aborted xibe at startup — the handoff walk and the secret-mask
// sweep both called .string() on every entry. u8string() is UTF-8 by
// construction and cannot fail for a valid wide path.
//
// POSIX: string() is already the bytes, and cannot throw.
//
// Inline for the same reason as progress_tail in tool/util/utf8.hpp: the
// narrow test targets build these sources without linking another .cpp.
// Native separators, not generic: the trust gate compares path strings as
// prefixes ('\' on Windows), and a '/' would silently break those compares.
[[nodiscard]] inline std::string path_utf8(const std::filesystem::path& p) {
#if MAYA_OS_WINDOWS
    const auto u8 = p.u8string();
    return std::string{reinterpret_cast<const char*>(u8.data()), u8.size()};
#else
    return p.string();
#endif
}

}  // namespace xibe::util
