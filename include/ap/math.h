#pragma once

#include <cmath>

namespace ap {

inline constexpr float deg_to_rad = 0.017453292519943295474f;

struct vec2 {
    float x = 0.f;
    float y = 0.f;
};

struct vec3 {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
};

inline vec2 operator+(vec2 a, vec2 b) noexcept { return {a.x + b.x, a.y + b.y}; }
inline vec2 operator-(vec2 a, vec2 b) noexcept { return {a.x - b.x, a.y - b.y}; }
inline vec2 operator*(vec2 a, float k) noexcept { return {a.x * k, a.y * k}; }

inline bool operator==(vec2 a, vec2 b) noexcept {
    return a.x == b.x && a.y == b.y;
}
inline bool operator!=(vec2 a, vec2 b) noexcept { return !(a == b); }

inline float length(vec2 v) noexcept { return std::sqrt(v.x * v.x + v.y * v.y); }

inline float distance(vec2 a, vec2 b) noexcept { return length(a - b); }

inline float lerp(float a, float b, float k) noexcept { return a + (b - a) * k; }

inline float clamp(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

// 二维逆时针旋转（世界坐标，y 轴向上）。
inline vec2 rotate(vec2 v, float rad) noexcept {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

} // namespace ap
