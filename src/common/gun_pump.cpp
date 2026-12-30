#include "common/gun_pump.h"

#include <algorithm>

#include "common/gun_view.h"
#include "common/mesh_parts.h"
#include "kernel/kernel.h"

using namespace kernel;

namespace sr {
namespace {

// the pieces of it that lie where the pump is
std::vector<Strip> FindPump(uint32_t mesh, const Pump& pump) {
    std::vector<Strip> strips;
    for (const Piece& piece : TakeApart(mesh, {}).pieces) {
        bool within = std::all_of(piece.corners.begin(), piece.corners.end(),
                                  [&](Vec corner) { return corner.z > pump.from && corner.z < pump.to; });
        if (within) strips.insert(strips.end(), piece.strips.begin(), piece.strips.end());
    }
    std::sort(strips.begin(), strips.end(), [](Strip a, Strip b) { return a.first < b.first; });
    return strips;
}

}  // namespace

void QueuedHeldMesh(uint32_t mesh, uint32_t entry) {
    static MeshKey without;  // a shell in his other hand
    const Pump& pump = GunPump();
    MeshKey key = KeyOf(mesh);
    if (!entry || !pump.to || key == without) return;
    static MeshKey found;
    if (key != found) {
        std::vector<Strip> strips = FindPump(mesh, pump);
        if (strips.empty()) {
            without = key;
            return;
        }
        found = key;
        g_gun_pump.buffers = key.buffers;
        g_gun_pump.strips = std::move(strips);
    }
    g_gun_pump.moved.at.z = -pump.far * PumpedBack();
    g_gun_pump.object = R32(entry);
}

}  // namespace sr
