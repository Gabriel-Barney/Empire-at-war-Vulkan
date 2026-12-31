#pragma once
#include <utility>
#include <vector>

namespace alamo::tactical::abilities {

// OI abilities: the CubicInterpolator (vtable 0x85c120, TACTICAL_GAPS §3.3) for ability curves (the Whirlwind
// Activation_Chance): points sorted by x, natural cubic spline (y'' = 0 at both ends), float; before the first point
// the first y, at or past the last point the last y.
struct CubicCurve {
    std::vector<float> x, y, y2;
    bool empty() const { return x.empty(); }
    void set(std::vector<std::pair<float, float>> points);  // sorts (stable) and builds the spline
    float eval(float v) const;
};

}  // namespace alamo::tactical::abilities
