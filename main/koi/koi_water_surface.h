#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace koi {

// Small signed height field. Only the update thread writes it; rendering
// consumes a separate, immutable grid of reflection weights.
class KoiWaterSurface {
public:
    static constexpr int kCell = 8;
    static constexpr int kCols = 320 / kCell;
    static constexpr int kRows = 240 / kCell;

    void Reset() {
        std::memset(height_, 0, sizeof(height_));
        std::memset(wet_, 0, sizeof(wet_));
        front_ = 0;
        step_time_ = 0.0f;
        energy_frames_ = 0;
    }

    void SetWet(int x, int y, bool wet) { wet_[y][x] = wet; }

    void Impulse(float px, float py, int strength) {
        if (!(px >= 0.0f && px <= 320.0f && py >= 0.0f && py <= 240.0f)) return;
        const float gx = px / kCell, gy = py / kCell;
        const int x0 = std::min(kCols - 1, static_cast<int>(gx));
        const int y0 = std::min(kRows - 1, static_cast<int>(gy));
        const float fx = gx - x0, fy = gy - y0;
        const float wx[] = {1.0f - fx, fx}, wy[] = {1.0f - fy, fy};
        bool disturbed = false;
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                if (!wet_[y0 + y][x0 + x]) continue;
                const int delta = static_cast<int>(strength * wx[x] * wy[y] + 0.5f);
                if (delta == 0) continue;
                // Shift both histories equally: a displacement, not a permanent push.
                for (auto& buffer : height_) {
                    auto& p = buffer[y0 + y][x0 + x];
                    p = Limit(p + delta);
                }
                disturbed = true;
            }
        }
        if (disturbed) energy_frames_ = 110;
    }

    void Advance(float dt) {
        if (!Active()) return;
        constexpr float kStep = 1.0f / 30.0f;
        step_time_ = std::min(step_time_ + dt, 4.0f * kStep);
        while (step_time_ >= kStep && Active()) {
            step_time_ -= kStep;
            Step();
            if (--energy_frames_ == 0) {
                std::memset(height_, 0, sizeof(height_));
                step_time_ = 0.0f;
            }
        }
    }

    bool Active() const { return energy_frames_ != 0; }

    int Height(int x, int y) const { return height_[front_][y][x]; }

    void Slope(int x, int y, int& dx, int& dy) const {
        if (!Active() || !wet_[y][x]) { dx = dy = 0; return; }
        dx = Height(std::min(x + 1, kCols), y) - Height(std::max(x - 1, 0), y);
        dy = Height(x, std::min(y + 1, kRows)) - Height(x, std::max(y - 1, 0));
    }

private:
    static int16_t Limit(int value) {
        return static_cast<int16_t>(std::clamp(value, -4096, 4096));
    }

    void Step() {
        const auto& now = height_[front_];
        auto& next = height_[front_ ^ 1];
        for (int y = 0; y <= kRows; ++y) {
            const int up = std::max(y - 1, 0), down = std::min(y + 1, kRows);
            for (int x = 0; x <= kCols; ++x) {
                if (!wet_[y][x]) continue;
                const int left = std::max(x - 1, 0), right = std::min(x + 1, kCols);
                const int h = now[y][x];
                const int lap = now[y][left] + now[y][right] + now[up][x] + now[down][x] - 4 * h;
                // Courant squared ~0.09, safely below 0.5 for this stencil.
                // Attenuate both velocity and height; dry cells remain at zero.
                next[y][x] = Limit((h * 1020 + (h - next[y][x]) * 954 + lap * 92) / 1024);
            }
        }
        front_ ^= 1;
    }

    int16_t height_[2][kRows + 1][kCols + 1] = {};
    bool wet_[kRows + 1][kCols + 1] = {};
    int front_ = 0;
    int energy_frames_ = 0;
    float step_time_ = 0.0f;
};

}  // namespace koi
