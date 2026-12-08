#include "koi_water_surface.h"

#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    using koi::KoiWaterSurface;
    KoiWaterSurface s;
    s.Reset();
    s.Impulse(160, 120, 3000);
    assert(!s.Active());  // Dry cells do not accept impulses.
    for (int y = 0; y <= s.kRows; ++y)
        for (int x = 0; x <= s.kCols; ++x)
            s.SetWet(x, y, x != 15);  // Solid bank through the grid.
    s.Impulse(-1, 120, 3000);
    s.Impulse(NAN, 120, 3000);
    assert(!s.Active());
    s.Impulse(160, 120, 3000);
    assert(s.Active() && s.Height(20, 15) == 3000);
    int dx, dy;
    s.Slope(21, 15, dx, dy);
    assert(dx < 0 && dy == 0);
    int reach = 0;
    for (int i = 0; i < 110; ++i) {
        s.Advance(1.0f / 30);
        if (std::abs(s.Height(24, 15)) > 32) ++reach;
        for (int y = 0; y <= s.kRows; ++y)
            for (int x = 0; x <= s.kCols; ++x) {
                assert(std::abs(s.Height(x, y)) <= 4096);
                if (x <= 15) assert(s.Height(x, y) == 0);
            }
    }
    assert(reach > 3);
    assert(!s.Active() && s.Height(20, 15) == 0);

    // The outermost corner is a valid impulse; saturation cannot wrap.
    for (int i = 0; i < 10; ++i) s.Impulse(320, 240, 3000);
    assert(s.Height(40, 30) == 4096);
    s.Advance(1.0f);
    assert(s.Active());
    s.Reset();
    assert(!s.Active() && s.Height(40, 30) == 0);
    std::puts("Koi surface: propagation, solid-bank isolation, bounds, decay and reset OK");
}
