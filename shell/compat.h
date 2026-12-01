#pragma once
// Small helpers for the few C++20 library features ccc uses, so the code also builds as C++17
// (the Windows XP toolset). Each one picks the standard version when the library has it.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_bitops)
#include <bit>
#elif defined(_MSC_VER)
#include <intrin.h>
#endif

namespace ccc {

inline bool startsWith(std::string_view s, std::string_view prefix) { return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0; }
inline bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }

template <class C, class V> void eraseValue(C& c, const V& v) { c.erase(std::remove(c.begin(), c.end(), v), c.end()); }
template <class C, class P> void eraseIf(C& c, P pred) { c.erase(std::remove_if(c.begin(), c.end(), pred), c.end()); }

// Index of the lowest set bit; x must not be zero.
inline unsigned lowestBit(uint64_t x) {
#if defined(__cpp_lib_bitops)
    return (unsigned)std::countr_zero(x);
#elif defined(_MSC_VER)
    unsigned long i;
    if (_BitScanForward(&i, (unsigned long)x)) return (unsigned)i;
    _BitScanForward(&i, (unsigned long)(x >> 32));
    return (unsigned)i + 32;
#else
    return (unsigned)__builtin_ctzll(x);
#endif
}

// A UTF-8 std::string as a filesystem path.
inline std::filesystem::path fsPath(const std::string& s) {
#if defined(__cpp_char8_t)
    return std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size());
#else
    return std::filesystem::u8path(s);
#endif
}

// The key to look up a std::string-keyed hash map with: the view itself when the library
// supports heterogeneous lookup, else a copy.
#if defined(__cpp_lib_generic_unordered_lookup)
inline std::string_view hashKey(std::string_view s) { return s; }
#else
inline std::string hashKey(std::string_view s) { return std::string(s); }
#endif

}
