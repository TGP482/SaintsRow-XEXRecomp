// DRAW DISTANCE, a multiplier on how far the game draws objects and keeps their detail. A streamed chunk's object
// draws while its squared distance from the camera is within its own (82129550), or its group's for grouped clutter
// such as fences and cones (821268B8). A render item takes the first of its LOD distances that holds its view depth
// (82233E70, every item's vtable), and a tree fades through its LODs over a range scaled by Tree_lod_scale (8251A260).
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

double Multiplier() { return double(sr::Get().draw_distance); }

}  // namespace

// f2 the object's squared draw distance, before the compare with f1 its squared distance from the camera
void ObjectDrawDistance(PPCContext& ctx, uint8_t*) { ctx.f[2] *= Multiplier() * Multiplier(); }

// f31 the group's squared draw distance, before the compare with f1 the group's squared distance from the camera
void GroupDrawDistance(PPCContext& ctx, uint8_t*) { ctx.f[31] *= Multiplier() * Multiplier(); }

// f0 the item's view depth, before the walk over its LOD distances
void ItemLodDepth(PPCContext& ctx, uint8_t*) { ctx.f[0] /= Multiplier(); }

// f13 Tree_lod_scale, just loaded
void TreeLodScale(PPCContext& ctx, uint8_t*) { ctx.f[13] *= Multiplier(); }
