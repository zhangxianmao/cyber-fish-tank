#pragma once

#include <cstddef>
#include <cstdint>

namespace gfx::fish_turn_atlas {

struct Entry {
    uint16_t id;
    uint8_t width;
    uint8_t height;
    uint32_t offset;
};

}  // namespace gfx::fish_turn_atlas

#include "fish_turn_atlas_index.h"

namespace gfx::fish_turn_atlas {

inline constexpr int kFrameCount = 6;
inline constexpr int kFirstYawDeg = 30;
inline constexpr int kYawStepDeg = 12;

extern "C" const uint8_t fish_turn_atlas_start[] asm("_binary_fish_turn_atlas_bin_start");

struct Pose {
    const uint16_t* rgb565 = nullptr;
    const uint8_t* alpha = nullptr;
    int width = 0;
    int height = 0;
};

inline const Entry* Find(uint16_t id) {
    // Compact enough that a scan is cheaper than asset-size storage per fish.
    for (const auto& entry : kIndex) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

constexpr size_t AlignedFrameBytes(size_t pixels) {
    return (pixels * 3u + 1u) & ~size_t{1};
}

inline Pose Get(uint16_t id, int frame, bool toward_camera, bool hires) {
    const auto* entry = Find(id);
    if (!entry || frame < 0 || frame >= kFrameCount) return {};
    const int mip = hires ? 2 : 1;
    const int w = entry->width * mip;
    const int h = entry->height * mip;
    const size_t pixels = static_cast<size_t>(w) * h;
    const size_t stride = AlignedFrameBytes(pixels);
    const size_t base_tier = hires ? 2 * kFrameCount *
        AlignedFrameBytes(static_cast<size_t>(entry->width) * entry->height) : 0;
    const size_t offset = entry->offset + base_tier +
                           (frame + (toward_camera ? 0 : kFrameCount)) * stride;
    if (offset + stride > kPayloadBytes) return {};
    const auto* data = fish_turn_atlas_start + offset;
    return {reinterpret_cast<const uint16_t*>(data), data + pixels * 2u, w, h};
}

}  // namespace gfx::fish_turn_atlas
