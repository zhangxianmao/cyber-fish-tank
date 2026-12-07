#pragma once

#include <cstdint>
#include <esp_err.h>

namespace koi {

enum class KoiAssetId : uint16_t {
    kPondBg = 0,
    kPondFg = 1,
    kWaterMask = 2,

    // 8 种经典中式俯视锦鲤（112x36 RGB565+A8，头朝右、尾朝左、脊柱居中）
    kKoiKohaku = 3,    // 红白
    kKoiSanke = 4,     // 大正三色
    kKoiShowa = 5,     // 昭和三色
    kKoiTancho = 6,    // 丹顶
    kKoiYamabuki = 7,  // 黄金
    kKoiPlatinum = 8,  // 白金
    kKoiAsagi = 9,     // 浅黄
    kKoiKarasu = 10,   // 金鳞墨鲤

    kPectoralFin = 11,  // 22x14 半透明放射鳍条胸鳍

    // 水面荷叶、睡莲与飘落红枫叶
    kLotusLarge = 12,
    kLotusMedium = 13,
    kLotusSmall = 14,
    kWaterLily = 15,
    kMapleLeafLarge = 16,
    kMapleLeafSmall = 17,
    kPondDepth = 18,  // 80x60 池底深度场（0=浅岸卵石，255=池心深潭）

    kCount = 19,
};

enum class KoiPixelFormat : uint8_t {
    kRgb565 = 0,
    kRgb565A8 = 1,
    kA8 = 2,
};

struct KoiAsset {
    uint16_t width = 0;
    uint16_t height = 0;
    KoiPixelFormat format = KoiPixelFormat::kRgb565;
    const uint16_t* rgb565 = nullptr;
    const uint8_t* alpha = nullptr;
};

// 前景遮挡层每行的非透明活跃水平区间（跳过中间约 70% 开阔水面）
struct FgRowSpans {
    static constexpr int kMaxSpans = 6;
    uint8_t count = 0;
    uint16_t x0[kMaxSpans] = {};
    uint16_t x1[kMaxSpans] = {};
};

class KoiAssetStore {
public:
    static KoiAssetStore& GetInstance();

    esp_err_t Init();
    bool IsLoaded() const { return loaded_; }

    const KoiAsset* Get(KoiAssetId id) const;
    const FgRowSpans* FgSpans() const { return fg_spans_; }
    const uint32_t* ExpandedKoiColors(int species_idx) const;

    // 查询世界坐标 (x, y) 处的开放水域深度（0=实体假山/驳岸，255=中心深潭）
    uint8_t SampleWaterOpenness(float x, float y) const;

    // 基于 160x120 SDF 双线性插值返回有符号距离（屏幕像素，水中 > 0，岸上 < 0）
    float SampleShoreDistance(float x, float y) const;
    // 屏内整数像素的中心采样，等价于 SampleShoreDistance(x + 0.5, y + 0.5)。
    float SamplePixelShoreDistance(int x, int y) const;

    // 返回指向开阔水域的单位梯度向量
    void SampleShoreGradient(float x, float y, float& gx, float& gy) const;

    // 返回局部池底最大深度 [0.0f, 1.0f]（0.0=极浅岸边，1.0=池心深水）
    float SamplePondDepth(float x, float y) const;

private:
    KoiAssetStore() = default;
    void BuildFgRowSpans();
    void BuildExpandedKoiCaches();

    static constexpr int kNumSpecies = 8;

    bool loaded_ = false;
    uint8_t* pak_buf_ = nullptr;
    KoiAsset assets_[static_cast<int>(KoiAssetId::kCount)] = {};
    FgRowSpans* fg_spans_ = nullptr;
    uint32_t* expanded_koi_[kNumSpecies] = {};
};

}  // namespace koi
