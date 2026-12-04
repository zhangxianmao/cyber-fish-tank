#include "asset_store.h"

#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_spiffs.h>

namespace assets {

namespace {

constexpr const char* kTag = "AssetStore";

struct __attribute__((packed)) PakHeader {
    char magic[4];
    uint16_t version;
    uint16_t count;
};

struct __attribute__((packed)) PakEntry {
    uint16_t id;
    uint16_t width;
    uint16_t height;
    uint8_t format;
    uint8_t mip_level;  // 0 = L1 标准 1x，1 = L0 高清 2x
    uint32_t offset;
    uint32_t size;
};

}  // namespace

AssetStore& AssetStore::GetInstance() {
    static AssetStore instance;
    return instance;
}

esp_err_t AssetStore::Init() {
    if (loaded_) return ESP_OK;

    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/assets",
        .partition_label = "assets",
        .max_files = 4,
        .format_if_mount_failed = false,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to mount SPIFFS /assets: %s", esp_err_to_name(err));
        return err;
    }

    FILE* fp = std::fopen("/assets/aquarium.pak", "rb");
    if (!fp) {
        ESP_LOGE(kTag, "Missing /assets/aquarium.pak");
        return ESP_ERR_NOT_FOUND;
    }

    std::fseek(fp, 0, SEEK_END);
    const long file_size = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (file_size <= static_cast<long>(sizeof(PakHeader))) {
        std::fclose(fp);
        ESP_LOGE(kTag, "Invalid aquarium.pak size: %ld", file_size);
        return ESP_ERR_INVALID_SIZE;
    }

    pak_buf_ = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(file_size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pak_buf_) {
        std::fclose(fp);
        ESP_LOGE(kTag, "Failed to allocate %ld bytes in PSRAM", file_size);
        return ESP_ERR_NO_MEM;
    }

    const size_t read_n = std::fread(pak_buf_, 1, static_cast<size_t>(file_size), fp);
    std::fclose(fp);
    if (read_n != static_cast<size_t>(file_size)) {
        ESP_LOGE(kTag, "Short read: %u / %ld", static_cast<unsigned>(read_n), file_size);
        return ESP_FAIL;
    }

    const auto* hdr = reinterpret_cast<const PakHeader*>(pak_buf_);
    if (std::memcmp(hdr->magic, "AQPK", 4) != 0 || hdr->version != 1) {
        ESP_LOGE(kTag, "Bad AQPK header");
        return ESP_ERR_INVALID_RESPONSE;
    }

    const auto* entries = reinterpret_cast<const PakEntry*>(pak_buf_ + sizeof(PakHeader));
    int loaded_cnt = 0;
    int hires_cnt = 0;
    for (uint16_t i = 0; i < hdr->count; ++i) {
        const auto& e = entries[i];
        if (e.id >= static_cast<uint16_t>(AssetId::kCount)) continue;
        if (e.offset + e.size > static_cast<uint32_t>(file_size)) continue;
        if (e.mip_level > 1) continue;

        auto& dst = (e.mip_level == 1) ? hires_assets_[e.id] : assets_[e.id];
        dst.width = e.width;
        dst.height = e.height;
        dst.format = static_cast<PixelFormat>(e.format);
        dst.rgb565 = reinterpret_cast<const uint16_t*>(pak_buf_ + e.offset);
        if (dst.format == PixelFormat::kRgb565A8) {
            const size_t rgb_bytes = static_cast<size_t>(e.width) * e.height * sizeof(uint16_t);
            dst.alpha = pak_buf_ + e.offset + rgb_bytes;
        } else {
            dst.alpha = nullptr;
        }
        if (e.mip_level == 1) ++hires_cnt;
        else ++loaded_cnt;
    }

    loaded_ = true;
    ESP_LOGI(kTag, "Loaded %d realistic assets + %d L0 hires (%ld KB) into PSRAM | Free PSRAM: %u KB",
             loaded_cnt, hires_cnt, file_size / 1024,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return ESP_OK;
}

const Asset* AssetStore::Get(AssetId id) const {
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= static_cast<int>(AssetId::kCount)) return nullptr;
    if (!assets_[idx].rgb565) return nullptr;
    return &assets_[idx];
}

const Asset* AssetStore::GetHiRes(AssetId id) const {
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= static_cast<int>(AssetId::kCount)) return nullptr;
    if (!hires_assets_[idx].rgb565) return nullptr;
    return &hires_assets_[idx];
}

}  // namespace assets
