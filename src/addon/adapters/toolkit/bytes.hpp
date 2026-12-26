#pragma once
// A game's code as bytes, for an adapter that finds its engine in the exe: the image as mapped, patterns written as text, and strings by
// their contents. Pure functions, so tests run them on a made-up image.
#include <cstdint>
#include <cstring>
#include <vector>

namespace fw::adapters::toolkit {

struct Image {
    const std::uint8_t* base = nullptr;  // as mapped
    std::uint64_t pointers = 0;          // the address the image's own pointers count from (== base in the game)
    std::uint32_t text = 0, text_size = 0, rdata = 0, rdata_size = 0;
};

template <class T> T load(const std::uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

// A pattern: hex, ?? any.
struct Bytes { std::vector<std::uint8_t> value, known; };
inline Bytes parse(const char* text) {
    Bytes b;
    for (const char* p = text; *p;) {
        if (*p == ' ') { ++p; continue; }
        const bool wild = *p == '?';
        auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; };
        b.value.push_back(wild ? 0 : static_cast<std::uint8_t>(digit(p[0]) * 16 + digit(p[1])));
        b.known.push_back(wild ? 0 : 1);
        p += 2;
    }
    return b;
}
// at: as many readable bytes as the pattern has.
inline bool matches(const Bytes& b, const std::uint8_t* at) {
    for (std::size_t k = 0; k < b.value.size(); ++k) if (b.known[k] && b.value[k] != at[k]) return false;
    return true;
}

// Every place in .rdata where the text ends a string (the linker shares the tails of longer ones).
inline std::vector<std::uint32_t> strings(const Image& m, const void* text, std::size_t size) {
    std::vector<std::uint32_t> at;
    const std::uint8_t *p = m.base + m.rdata, *const end = p + m.rdata_size;
    const auto* t = static_cast<const std::uint8_t*>(text);
    while (p + size <= end && (p = static_cast<const std::uint8_t*>(std::memchr(p, t[0], static_cast<std::size_t>(end - p) - size + 1)))) {
        if (std::memcmp(p, t, size) == 0) at.push_back(static_cast<std::uint32_t>(p - m.base));
        ++p;
    }
    return at;
}

}  // namespace fw::adapters::toolkit
