// Parts of a rigid mesh that the game can't move on their own: found once by which triangles touch, then drawn apart
// from the rest with a turn or a shift of their own
#pragma once
#include <cstdint>
#include <vector>

#include "common/place.h"

namespace sr {

// triangles of a strip, by the index each starts at
struct Strip {
    uint32_t first, last;
};

// triangles that touch
struct Piece {
    std::vector<Strip> strips;
    std::vector<Vec> corners;
    uint32_t triangles = 0;
};

// tells one mesh from the next that is loaded there
struct MeshKey {
    uint32_t buffers = 0, counts = 0;
    bool operator==(const MeshKey&) const = default;
};
MeshKey KeyOf(uint32_t mesh);

// what a mesh is made of up close, off a place on it
struct MeshPieces {
    std::vector<Vec> corners;
    std::vector<Piece> pieces;
    uint32_t indices = 0;

    Vec Corner(uint32_t at) const;  // of a triangle, by its index
};
MeshPieces TakeApart(uint32_t mesh, const Place& off);

struct LoosePart {
    uint32_t object = 0;  // draws the mesh this frame, 0 for none
    uint32_t buffers = 0;
    std::vector<Strip> strips;  // in order
    Place moved;                // on the mesh
};
// set while a frame has queued nothing yet, or for what it just did
extern LoosePart g_steering_wheel;
extern LoosePart g_gun_pump;

// render threads: what draws at a place World_Push gets
uint32_t ObjectAt(uint32_t place);

}  // namespace sr
