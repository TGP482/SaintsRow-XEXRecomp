// Points and turned places in guest memory, for first person
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

#include "kernel/memory.h"
#include "xdk/hle.h"

namespace sr {

struct Vec {
    float x, y, z;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Length(Vec a) { return std::sqrt(Dot(a, a)); }
inline Vec Unit(Vec a) { return a * (1.0f / std::max(Length(a), 1e-6f)); }
inline Vec Mix(Vec a, Vec b, float share) { return a + (b - a) * share; }

struct Place {
    Vec at{0, 0, 0};
    Vec row[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // right, up, forward
};

inline Vec Turned(const Place& p, Vec v) { return p.row[0] * v.x + p.row[1] * v.y + p.row[2] * v.z; }
inline Vec Unturned(const Place& p, Vec v) { return {Dot(p.row[0], v), Dot(p.row[1], v), Dot(p.row[2], v)}; }

// something at inner, seen from where outer is
inline Place operator*(const Place& outer, const Place& inner) {
    Place p;
    p.at = outer.at + Turned(outer, inner.at);
    for (int i = 0; i < 3; i++) p.row[i] = Turned(outer, inner.row[i]);
    return p;
}

inline Place Inverse(const Place& p) {
    Place out;
    out.at = Unturned(p, p.at) * -1.0f;
    out.row[0] = {p.row[0].x, p.row[1].x, p.row[2].x};
    out.row[1] = {p.row[0].y, p.row[1].y, p.row[2].y};
    out.row[2] = {p.row[0].z, p.row[1].z, p.row[2].z};
    return out;
}

// what a right hand holds, for the left one. A gun is no mirror image, so its right side stays its right
inline Place Mirrored(const Place& p) {
    auto& [right, up, ahead] = p.row;
    return {{-p.at.x, p.at.y, p.at.z},
            {{right.x, -right.y, -right.z}, {-up.x, up.y, up.z}, {-ahead.x, ahead.y, ahead.z}}};
}

// radians, right, up and to the right
inline Place TurnedBy(float yaw, float pitch, float roll) {
    float cy = std::cos(yaw), sy = std::sin(yaw);
    float cp = std::cos(pitch), sp = std::sin(pitch);
    float cr = std::cos(roll), slant = std::sin(roll);
    Place y{{}, {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}}};
    Place p{{}, {{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}}};
    Place r{{}, {{cr, -slant, 0}, {slant, cr, 0}, {0, 0, 1}}};
    return y * p * r;
}

inline Place Mix(const Place& a, const Place& b, float share) {
    if (share <= 0) return a;
    if (share >= 1) return b;
    Place p;
    p.at = Mix(a.at, b.at, share);
    p.row[2] = Unit(Mix(a.row[2], b.row[2], share));
    Vec up = Mix(a.row[1], b.row[1], share);
    p.row[0] = Unit(Cross(up, p.row[2]));
    p.row[1] = Cross(p.row[2], p.row[0]);
    return p;
}

inline Vec ReadVec(uint32_t at) { return {GF(at), GF(at + 4), GF(at + 8)}; }

inline void WF(uint32_t at, float value) { kernel::W32(at, std::bit_cast<uint32_t>(value)); }

inline void WriteVec(uint32_t at, Vec v) {
    WF(at, v.x);
    WF(at + 4, v.y);
    WF(at + 8, v.z);
}

inline Place ReadPlace(uint32_t at, uint32_t rows) {
    return {ReadVec(at), {ReadVec(rows), ReadVec(rows + 12), ReadVec(rows + 24)}};
}

inline void WritePlace(uint32_t at, uint32_t rows, const Place& p) {
    WriteVec(at, p.at);
    for (uint32_t i = 0; i < 3; i++) WriteVec(rows + i * 12, p.row[i]);
}

}  // namespace sr
