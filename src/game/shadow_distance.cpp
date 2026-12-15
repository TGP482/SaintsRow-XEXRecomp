// SHADOWS draw distance, a multiplier on how far they reach: the stencil volumes of cars, characters, buildings and
// static meshes, and the sun map, which fits the view cut at the tree distance (8219C248). The fade bands stay stock.
// Each distance needs its view frustum: 82127B00 cuts one per entry of a table of whole metres each frame, and
// 82126E38 finds a distance's by its whole metres, else gives the uncut view, so the table is scaled with them.
// Frame_Build sets the building distance and its entry from the time of day (82154530) before either, so the rest is
// scaled there too.
#include <bit>
#include <iterator>

#include "common/settings.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

// ShadowFrustumDistances: the building entry first, then the tree, car, and character and static mesh ones
constexpr uint32_t kFixedFrustums = 3;

// the game's own value, kept so the multiplier applies to stock
struct Field {
    uint32_t stock = 0;
    uint32_t applied = 0;
    bool seen = false;

    uint32_t Stock(uint32_t raw) {
        if (!seen || raw != applied) {
            stock = raw;
            seen = true;
        }
        return stock;
    }
};

uint32_t Times(float value, uint32_t mult) { return std::bit_cast<uint32_t>(value * float(mult)); }

void ScaleFloat(uint32_t addr, uint32_t mult, Field& f) {
    f.applied = Times(std::bit_cast<float>(f.Stock(R32(addr))), mult);
    W32(addr, f.applied);
}

void ScaleInt(uint32_t addr, uint32_t mult, Field& f) {
    f.applied = f.Stock(R32(addr)) * mult;
    W32(addr, f.applied);
}

}  // namespace

PPC_EXTERN_FUNC(GUEST_ORIG(Shadow_CityDistance));

PPC_FUNC(GUEST(Shadow_CityDistance)) {
    GUEST_ORIG(Shadow_CityDistance)(ctx, base);
    uint32_t mult = sr::Get().shadow_distance;
    uint32_t table = SYM_ShadowFrustumDistances;
    W32(SYM_CityShadowDist, Times(GF(SYM_CityShadowDist), mult));
    W32(table, R32(table) * mult);
    const uint32_t fixed[] = {SYM_CarShadowDist, SYM_CharShadowDist, SYM_StaticMeshShadowDist, SYM_TreeShadowDist};
    static Field floats[std::size(fixed)];
    static Field frustums[kFixedFrustums];
    for (size_t i = 0; i < std::size(fixed); i++) ScaleFloat(fixed[i], mult, floats[i]);
    for (uint32_t i = 0; i < kFixedFrustums; i++) ScaleInt(table + 4 + i * 4, mult, frustums[i]);
}

PPC_EXTERN_FUNC(GUEST_ORIG(Shadow_LightJobs));

// The casters a light's job takes grow with the shadow area, so the jobs stay within the 1024 the pool holds
// (82188E20 gives none past that). Set here on the render thread, which sizes and fills each job's list by it.
PPC_FUNC(GUEST(Shadow_LightJobs)) {
    static Field instances;
    uint32_t mult = sr::Get().shadow_distance;
    ScaleInt(SYM_ShadowJobInstances, mult * mult, instances);
    GUEST_ORIG(Shadow_LightJobs)(ctx, base);
}
