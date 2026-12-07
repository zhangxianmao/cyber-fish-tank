#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace gfx::fish_pectoral_rigs {

struct Entry {
    uint16_t id;
    uint8_t body_w, body_h, fin_w, fin_h;
    uint32_t body_offset, fin_offset;
    float body_root_x, body_root_y;
    float fin_root_x, fin_root_y;
    float rate, axial_spread;
};

}  // namespace gfx::fish_pectoral_rigs

#include "fish_pectoral_rigs_index.h"

namespace gfx::fish_pectoral_rigs {

extern "C" const uint8_t fish_pectoral_rigs_start[] asm("_binary_fish_pectoral_rigs_bin_start");

inline constexpr auto kLookup = [] {
    std::array<const Entry*, 55> entries{};
    for (const auto& e : kEntries) entries[e.id] = &e;
    return entries;
}();

inline const Entry* Find(uint16_t id) {
    return id < kLookup.size() ? kLookup[id] : nullptr;
}

struct Sprite {
    const uint16_t* rgb565;
    const uint8_t* alpha;
    int width;
    int height;
};

inline Sprite Lookup(uint32_t offset, int w, int h) {
    const auto pixels = static_cast<size_t>(w) * h;
    if (offset + 3u * pixels > kPayloadBytes) return {};
    const auto* data = fish_pectoral_rigs_start + offset;
    return {reinterpret_cast<const uint16_t*>(data), data + 2u * pixels, w, h};
}

inline Sprite Body(const Entry& e) { return Lookup(e.body_offset, e.body_w, e.body_h); }
inline Sprite Fin(const Entry& e) { return Lookup(e.fin_offset, e.fin_w, e.fin_h); }

}  // namespace gfx::fish_pectoral_rigs
