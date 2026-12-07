#include "koi_assets.h"
#include "gfx/canvas.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>

namespace koi {

namespace {

constexpr const char* kTag = "KoiAssets";

struct __attribute__((packed)) KoiPakHeader {
    char magic[4];
    uint16_t version;
    uint16_t count;
};

struct __attribute__((packed)) KoiPakEntry {
    uint16_t id;
    uint16_t width;
    uint16_t height;
    uint8_t format;
    uint8_t reserved;
    uint32_t offset;
    uint32_t size;
};

}  // namespace

KoiAssetStore& KoiAssetStore::GetInstance() {
    static KoiAssetStore instance;
    return instance;
}

esp_err_t KoiAssetStore::Init() {
    if (loaded_) return ESP_OK;

    FILE* fp = std::fopen("/assets/koi_pond.pak", "rb");
    if (!fp) {
        ESP_LOGE(kTag, "Missing /assets/koi_pond.pak (did SPIFFS image rebuild?)");
        return ESP_ERR_NOT_FOUND;
    }

    std::fseek(fp, 0, SEEK_END);
    const long file_size = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (file_size <= static_cast<long>(sizeof(KoiPakHeader))) {
        std::fclose(fp);
        ESP_LOGE(kTag, "Invalid koi_pond.pak size: %ld", file_size);
        return ESP_ERR_INVALID_SIZE;
    }

    pak_buf_ = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(file_size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pak_buf_) {
        std::fclose(fp);
        ESP_LOGE(kTag, "Failed to allocate %ld bytes in PSRAM for koi_pond.pak", file_size);
        return ESP_ERR_NO_MEM;
    }

    const size_t read_n = std::fread(pak_buf_, 1, static_cast<size_t>(file_size), fp);
    std::fclose(fp);
    if (read_n != static_cast<size_t>(file_size)) {
        ESP_LOGE(kTag, "Short read koi_pond.pak: %u / %ld", static_cast<unsigned>(read_n), file_size);
        return ESP_FAIL;
    }

    const auto* hdr = reinterpret_cast<const KoiPakHeader*>(pak_buf_);
    if (std::memcmp(hdr->magic, "KOIP", 4) != 0 || hdr->version != 1) {
        ESP_LOGE(kTag, "Invalid KOIP header");
        return ESP_ERR_INVALID_RESPONSE;
    }

    const auto* entries = reinterpret_cast<const KoiPakEntry*>(pak_buf_ + sizeof(KoiPakHeader));
    int loaded_cnt = 0;
    for (uint16_t i = 0; i < hdr->count; ++i) {
        const auto& e = entries[i];
        if (e.id >= static_cast<uint16_t>(KoiAssetId::kCount)) continue;
        if (e.offset + e.size > static_cast<uint32_t>(file_size)) continue;

        auto& dst = assets_[e.id];
        dst.width = e.width;
        dst.height = e.height;
        dst.format = static_cast<KoiPixelFormat>(e.format);
        if (dst.format == KoiPixelFormat::kRgb565) {
            dst.rgb565 = reinterpret_cast<const uint16_t*>(pak_buf_ + e.offset);
            dst.alpha = nullptr;
        } else if (dst.format == KoiPixelFormat::kRgb565A8) {
            dst.rgb565 = reinterpret_cast<const uint16_t*>(pak_buf_ + e.offset);
            const size_t rgb_bytes = static_cast<size_t>(e.width) * e.height * sizeof(uint16_t);
            dst.alpha = pak_buf_ + e.offset + rgb_bytes;
        } else {
            dst.rgb565 = nullptr;
            dst.alpha = pak_buf_ + e.offset;
        }
        ++loaded_cnt;
    }

    BuildFgRowSpans();
    BuildExpandedKoiCaches();

    loaded_ = true;
    ESP_LOGI(kTag, "Loaded %d koi pond assets (%ld KB) into PSRAM | Free PSRAM: %u KB",
             loaded_cnt, file_size / 1024,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return ESP_OK;
}

void KoiAssetStore::BuildFgRowSpans() {
    const auto* fg = Get(KoiAssetId::kPondFg);
    if (!fg || !fg->alpha || fg->height == 0) return;

    fg_spans_ = static_cast<FgRowSpans*>(
        heap_caps_calloc(fg->height, sizeof(FgRowSpans), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!fg_spans_) return;

    const int w = fg->width;
    const int h = fg->height;
    for (int y = 0; y < h; ++y) {
        const uint8_t* arow = fg->alpha + y * w;
        auto& row = fg_spans_[y];
        int x = 0;
        while (x < w) {
            while (x < w && arow[x] == 0) ++x;
            if (x >= w) break;
            const int start = x;
            while (x < w && arow[x] != 0) ++x;
            const int end = x;
            if (row.count < FgRowSpans::kMaxSpans) {
                row.x0[row.count] = static_cast<uint16_t>(start);
                row.x1[row.count] = static_cast<uint16_t>(end);
                ++row.count;
            } else {
                // 超过最大段数时合并到最后一段，保证绝不遗漏任何前景像素
                row.x1[FgRowSpans::kMaxSpans - 1] = static_cast<uint16_t>(end);
            }
        }
    }
}

void KoiAssetStore::BuildExpandedKoiCaches() {
    for (int s = 0; s < kNumSpecies; ++s) {
        const auto* a = Get(static_cast<KoiAssetId>(static_cast<int>(KoiAssetId::kKoiKohaku) + s));
        if (!a || !a->rgb565) continue;
        const size_t n = static_cast<size_t>(a->width) * a->height;
        auto* buf = static_cast<uint32_t*>(
            heap_caps_malloc(n * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf) continue;
        for (size_t i = 0; i < n; ++i) {
            buf[i] = gfx::detail::ExpandRgb565(a->rgb565[i]);
        }
        expanded_koi_[s] = buf;
    }
}

const KoiAsset* KoiAssetStore::Get(KoiAssetId id) const {
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= static_cast<int>(KoiAssetId::kCount)) return nullptr;
    if (assets_[idx].width == 0 || assets_[idx].height == 0) return nullptr;
    return &assets_[idx];
}

const uint32_t* KoiAssetStore::ExpandedKoiColors(int species_idx) const {
    if (species_idx < 0 || species_idx >= kNumSpecies) return nullptr;
    return expanded_koi_[species_idx];
}

uint8_t KoiAssetStore::SampleWaterOpenness(float x, float y) const {
    const auto* mask = Get(KoiAssetId::kWaterMask);
    if (!mask || !mask->alpha) return 255;
    // 320x240 -> 80x60（比例 1/4）
    const int mx = std::clamp(static_cast<int>(x * 0.25f), 0, static_cast<int>(mask->width) - 1);
    const int my = std::clamp(static_cast<int>(y * 0.25f), 0, static_cast<int>(mask->height) - 1);
    return mask->alpha[my * mask->width + mx];
}

}  // namespace koi
