#ifndef TANK_TUNING_H
#define TANK_TUNING_H

namespace sim::tuning {

inline constexpr int kTargetFps = 30;
inline constexpr float kRayUpdateHz = 6.0f;
inline constexpr float kGlintUpdateHz = 10.0f;
inline constexpr float kCausticUpdateHz = 8.0f;

inline constexpr float kTailSwishAmp = 0.15f;

}  // namespace sim::tuning

#endif
