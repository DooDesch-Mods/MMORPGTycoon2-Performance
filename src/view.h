// Decisions without game or Windows access, so tests can run them.
#pragma once
#include <algorithm>
#include <cstdint>

namespace performance {
// The game keeps six planes: six points, then six normals that point into the view.
inline bool outside(const float* planes, const float* position, float margin) {
    for (int i = 0; i < 6; ++i) {
        const float* const point = planes + i * 3;
        const float* const normal = planes + 18 + i * 3;
        const float distance = (position[0] - point[0]) * normal[0] + (position[1] - point[1]) * normal[1] + (position[2] - point[2]) * normal[2];
        if (distance < -margin) return true;
    }
    return false;
}
inline bool farther(const float* a, const float* b, float distance) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z > distance * distance;
}
// 0 is no limit.
inline int lowest_limit(int a, int b) { return !a ? b : !b ? a : std::min(a, b); }
// Returns how long to wait and moves next to the end of the coming frame. A late frame starts a new rhythm
// instead of being caught up.
inline uint64_t pace(uint64_t& next, uint64_t now, uint64_t step) {
    if (!step) return next = 0;
    if (next <= now || next - now > step) {
        next = now + step;
        return 0;
    }
    const auto wait = next - now;
    next += step;
    return wait;
}
}
