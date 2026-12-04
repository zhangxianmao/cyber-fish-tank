#pragma once

#include <cstdint>
#include <esp_err.h>

namespace assets {

enum class AssetId : uint16_t {
    kBgPlantedTank = 0,
    kBgCoralReef = 1,

    // Freshwater fish (2..7)
    kFishNeonTetra = 2,
    kFishAngelfish = 3,
    kFishDiscus = 4,
    kFishGoldfish = 5,
    kFishGuppy = 6,
    kFishCorydoras = 7,

    // Marine fish (8..13)
    kFishClownfish = 8,
    kFishBlueTang = 9,
    kFishYellowTang = 10,
    kFishButterflyfish = 11,
    kFishBoxfish = 12,
    kFishCardinalfish = 13,

    // Translucent / bottom creatures (14..16)
    kCreatureMoonJelly = 14,
    kCreatureSeaNettle = 15,
    kCreatureRedShrimp = 16,

    // Predator Shark (17..18)
    kSharkCruise = 17,
    kSharkBite = 18,

    // Plants & Anemone (19..24)
    kPlantAmazonSword = 19,
    kPlantVallisneria = 20,
    kPlantRedRotala = 21,
    kPlantAnubias = 22,
    kPlantJavaFern = 23,
    kPlantAnemone = 24,

    // Hardscape Rocks & Driftwood (25..30)
    kRockSeiryu = 25,
    kRockDragon = 26,
    kRockDriftwood = 27,
    kRockPebbles = 28,
    kRockArch = 29,
    kRockReef = 30,

    // Benthic Sand-Floor Creatures (31..36)
    kBenthicCrab0 = 31,
    kBenthicCrab1 = 32,
    kBenthicConch = 33,
    kBenthicClamClosed = 34,
    kBenthicClamOpen = 35,
    kBenthicStarfish = 36,

    // Gentle Giant Whale Shark (37)
    kWhaleShark = 37,

    // Marine reef scenery (38..39)
    kCoralSeaFan = 38,
    kCoralAcropora = 39,

    // Additional marine fish (40..43)
    kFishEmperorAngelfish = 40,
    kFishRoyalGramma = 41,
    kFishPurpleFirefish = 42,
    kFishFlameHawkfish = 43,

    // Aligned crab gait (44..48)
    kBenthicCrabIdle = 44,
    kBenthicCrabStep0 = 45,
    kBenthicCrabStep1 = 46,
    kBenthicCrabStep2 = 47,
    kBenthicCrabStep3 = 48,

    // Aligned clam lid positions, closed to fully open (49..54)
    kBenthicClamBreath0 = 49,
    kBenthicClamBreath1 = 50,
    kBenthicClamBreath2 = 51,
    kBenthicClamBreath3 = 52,
    kBenthicClamBreath4 = 53,
    kBenthicClamBreath5 = 54,

    kCount = 55
};

enum class PixelFormat : uint8_t {
    kRgb565 = 0,
    kRgb565A8 = 1,
    kRgb565Add = 2,
};

struct Asset {
    uint16_t width = 0;
    uint16_t height = 0;
    PixelFormat format = PixelFormat::kRgb565;
    const uint16_t* rgb565 = nullptr;
    const uint8_t* alpha = nullptr;  // 仅 kRgb565A8 有效
};

class AssetStore {
public:
    static AssetStore& GetInstance();

    // 挂载 SPIFFS 分区并将 aquarium.pak 整包加载至 Octal PSRAM
    esp_err_t Init();

    const Asset* Get(AssetId id) const;
    const Asset* GetHiRes(AssetId id) const;

private:
    AssetStore() = default;

    uint8_t* pak_buf_ = nullptr;
    Asset assets_[static_cast<int>(AssetId::kCount)] = {};
    Asset hires_assets_[static_cast<int>(AssetId::kCount)] = {};
    bool loaded_ = false;
};

}  // namespace assets
