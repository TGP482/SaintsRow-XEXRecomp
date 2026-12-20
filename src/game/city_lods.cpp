// The city's LODs by distance. A chunk's low detail stand ins sit in a chunk that is always loaded, under the name of
// the chunk they stand in for. The game swapped them a whole chunk at a time (8211D568), and only in the chunks its
// baked camera cell shows. Here each stand in gives way on its own to the objects it covers once the camera is near,
// in every loaded chunk. Objects whose stand ins the cell leaves out keep showing, or they would be missing.
#include <bit>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "game/city.h"
#include "kernel/memory.h"

using namespace sr::city;

namespace {

constexpr float kDetailDistance = 80;  // times LEVEL OF DETAIL, in the game's scaled metres
constexpr float kSwapBack = 1.1f;  // a stand in returns this much farther out, so it never flickers
constexpr float kEverywhere = 1e6f;
constexpr float kThinnest = 0.05f;  // flat boxes still get a volume
constexpr float kCovered = 0.2f;  // the share of the smaller box inside the other
constexpr float kBehind = 1.005f;  // a stand in draws this much farther and larger, the same on screen

// a render item
constexpr uint32_t kItemPosition = 0x08;
constexpr uint32_t kItemRotation = 0x14;  // 3x3 floats
constexpr uint32_t kRotationBytes = 36;

// a chunk's baked visibility: its own order of chunks and objects, each with the loaded one's place
constexpr uint32_t kPvsBytes = 12;
constexpr uint32_t kPvsNames = 0x10C;  // pointer
constexpr uint32_t kNamesChunks = 0x04;
constexpr uint32_t kNamesIds = 0x10;  // u8 by chunk id, its place in the order
constexpr uint32_t kNamedChunkBytes = 0x20;
constexpr uint32_t kNamedChunkId = 0x04;
constexpr uint32_t kNamedChunkObjects = 0x0C;
constexpr uint32_t kNamedObjectBytes = 8;
constexpr uint32_t kNamedObjectIndex = 4;
constexpr uint32_t kCellObjects = 0x24;  // pointer to the cell's packed list
constexpr uint32_t kNone = 0xFFFFFFFF;

// what a chunk stands in for, the other chunk's name first
constexpr uint32_t kStandInBytes = 0x50;
constexpr uint32_t kStandInObjectCount = 0x48;
constexpr uint32_t kStandInObjects = 0x4C;

struct Box {
    float lo[3];
    float hi[3];
};

struct StandIn {
    uint32_t object;
    Box box;
    std::vector<uint32_t> covers;  // objects of the detailed chunk
    bool hidden = false;
    bool listed = false;  // the camera cell's baked list has it
};

struct Covered {
    uint16_t shown_by = 0;  // hidden stand ins, 1 more when none shows it
    uint16_t stood_for = 0;  // stand ins drawn in its place
    bool hidden = false;
    uint32_t queued = 0;  // the last walk DetailBehind gave it in
};

struct Detail {
    uint32_t chunk;
    std::vector<StandIn> stand_ins;
    std::vector<Covered> objects;
};

struct Place {
    size_t detail;
    size_t stand_in;
};

std::mutex g_mutex;
std::vector<Detail> g_details;
std::unordered_multimap<uint32_t, Place> g_places;  // by the stand in's object
float g_eye[3];
uint32_t g_cell = 0;  // the camera cell the stand ins are listed for

Box ReadBox(uint32_t object) {
    Box box;
    for (uint32_t i = 0; i < 3; i++) {
        box.lo[i] = GF(object + i * 4);
        box.hi[i] = GF(object + kBoxMax + i * 4);
    }
    return box;
}

float Volume(const Box& b) {
    float volume = 1;
    for (int i = 0; i < 3; i++) volume *= std::max(b.hi[i] - b.lo[i], kThinnest);
    return volume;
}

float SharedVolume(const Box& a, const Box& b) {
    float volume = 1;
    for (int i = 0; i < 3; i++) {
        float side = std::min(a.hi[i], b.hi[i]) - std::max(a.lo[i], b.lo[i]);
        volume *= side < 0 ? 0 : std::max(side, kThinnest);
    }
    return volume;
}

float GapSquared(const Box& a, const Box& b) {
    float sum = 0;
    for (int i = 0; i < 3; i++) {
        float gap = std::max({a.lo[i] - b.hi[i], b.lo[i] - a.hi[i], 0.0f});
        sum += gap * gap;
    }
    return sum;
}

float EyeDistanceSquared(const Box& b) {
    Box eye;
    std::copy(g_eye, g_eye + 3, eye.lo);
    std::copy(g_eye, g_eye + 3, eye.hi);
    return GapSquared(eye, b) * kDistanceScale * kDistanceScale;
}

// an object draws while nothing hides it
void Hide(uint32_t object, bool hide) {
    uint32_t count = object + kObjectHidden;
    W16(count, uint16_t(R16(count) + (hide ? 1 : -1)));
}

void Set(Detail& detail, StandIn& stand_in, bool hidden, bool listed) {
    if (stand_in.hidden == hidden && stand_in.listed == listed) return;
    if (stand_in.hidden != hidden) Hide(stand_in.object, hidden);
    int shown_by = int(hidden) - int(stand_in.hidden);
    int stood_for = int(listed && !hidden) - int(stand_in.listed && !stand_in.hidden);
    stand_in.hidden = hidden;
    stand_in.listed = listed;
    for (uint32_t index : stand_in.covers) {
        Covered& object = detail.objects[index];
        object.shown_by += shown_by;
        object.stood_for += stood_for;
        bool hide = !object.shown_by && object.stood_for;
        if (object.hidden != hide) Hide(ChunkObject(detail.chunk, index), hide);
        object.hidden = hide;
    }
}

// the missions' own version of a chunk has stand ins the game trades by itself
bool SwapsWhole(uint32_t chunk) {
    return R8(SYM_CityMissionSwap) && R8(chunk + kChunkStandInChunk) == R32(SYM_CityMissionStandIns);
}

void SwapByDistance(Detail& detail) {
    float distance = kDetailDistance * float(sr::Get().detail_distance);
    if (SwapsWhole(detail.chunk)) distance = kEverywhere;
    for (StandIn& s : detail.stand_ins) {
        float limit = s.hidden ? distance * kSwapBack : distance;
        Set(detail, s, EyeDistanceSquared(s.box) < limit * limit, s.listed);
    }
}

// bits from the low end of each byte, as 825C6018
struct PackedList {
    uint32_t data;
    uint32_t at = 0;

    uint32_t Take(uint32_t count) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < count; i++, at++) value |= uint32_t(R8(data + (at >> 3)) >> (at & 7) & 1) << i;
        return value;
    }
};

// The always loaded objects the camera cell lists, as 825C4030 walks it: a chunk, then how many objects to skip and to
// take in turns until two zeros.
std::unordered_set<uint32_t> ListedObjects(uint32_t cell) {
    constexpr uint32_t kChunkBits = 8;
    constexpr uint32_t kRunBits = 5;
    constexpr uint32_t kEnd = 0xFF;
    std::unordered_set<uint32_t> listed;
    uint32_t pvs = R32(SYM_CityPvs + R32(SYM_CityPvsChunk) * kPvsBytes);
    uint32_t names = R8(SYM_CityCellOwnIds) ? 0 : R32(pvs + kPvsNames);
    PackedList list{R32(cell + kCellObjects)};
    for (uint32_t id = list.Take(kChunkBits); id != kEnd; id = list.Take(kChunkBits)) {
        uint32_t named = names ? R32(names + kNamesChunks) + id * kNamedChunkBytes : 0;
        uint32_t loaded = names ? R32(named + kNamedChunkId) : id;
        uint32_t objects = names ? R32(named + kNamedChunkObjects) : 0;
        uint32_t chunk = loaded < kEnd ? R32(SYM_ChunksById + loaded * 4) : 0;
        bool wanted = chunk && R8(chunk + kChunkFlags) & kAlwaysLoaded;
        uint32_t index = 0;
        uint32_t skip = list.Take(kRunBits);
        uint32_t take = list.Take(kRunBits);
        while (skip || take) {
            index += skip;
            for (uint32_t end = index + take; index < end; index++) {
                if (!wanted) continue;
                uint32_t object = index;
                if (named) object = R32(objects + index * kNamedObjectBytes + kNamedObjectIndex);
                if (object != kNone) listed.insert(ChunkObject(chunk, object));
            }
            bool ends = take == 0;  // when nothing is skipped next either
            skip = list.Take(kRunBits);
            take = ends && !skip ? 0 : list.Take(kRunBits);
        }
    }
    return listed;
}

void ListStandIns() {
    uint32_t cell = R32(SYM_CityCell);
    if (cell == g_cell) return;
    g_cell = cell;
    std::unordered_set<uint32_t> listed;
    if (cell) listed = ListedObjects(cell);
    for (Detail& d : g_details) {
        bool baked = CellShows(d.chunk);
        for (StandIn& s : d.stand_ins) Set(d, s, s.hidden, !baked || listed.count(s.object));
    }
}

// what always_loaded holds in place of chunk
void AddStandIns(uint32_t always_loaded, uint32_t chunk, std::vector<StandIn>& found) {
    const char* name = GuestText(R32(chunk + kChunkName));
    for (uint32_t i = 0; i < R32(always_loaded + kChunkStandInCount); i++) {
        uint32_t list = R32(always_loaded + kChunkStandIns) + i * kStandInBytes;
        if (_stricmp(GuestText(list), name) != 0) continue;
        for (uint32_t o = 0; o < R32(list + kStandInObjectCount); o++) {
            uint32_t object = ChunkObject(always_loaded, R32(R32(list + kStandInObjects) + o * 4));
            found.push_back({object, ReadBox(object), {}});
        }
    }
}

// The game stops drawing a chunk's own always loaded chunk whole while the chunk draws (82128848), so some of what is
// in there is in no list at all, the first crib's low detail building for one. Those stand in for the chunk too.
void AddUnlisted(uint32_t chunk, std::vector<StandIn>& found) {
    uint32_t id = R8(chunk + kChunkStandInChunk);
    uint32_t own = id != 0xFF ? R32(SYM_ChunksById + id * 4) : 0;
    if (!own) return;
    std::vector<bool> listed(R32(own + kChunkObjectCount));
    for (uint32_t i = 0; i < R32(own + kChunkStandInCount); i++) {
        uint32_t list = R32(own + kChunkStandIns) + i * kStandInBytes;
        for (uint32_t o = 0; o < R32(list + kStandInObjectCount); o++) {
            uint32_t index = R32(R32(list + kStandInObjects) + o * 4);
            if (index < listed.size()) listed[index] = true;
        }
    }
    for (uint32_t i = 0; i < listed.size(); i++) {
        uint32_t object = ChunkObject(own, i);
        if (listed[i] || (R32(object + kObjectFlags) & kNeverDrawn)) continue;
        found.push_back({object, ReadBox(object), {}});
    }
}

std::vector<uint32_t> AlwaysLoaded() {
    std::vector<uint32_t> chunks;
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        if (R8(ChunkAt(c) + kChunkFlags) & kAlwaysLoaded) chunks.push_back(ChunkAt(c));
    }
    return chunks;
}

// An object goes to every stand in it shares space with, so a hidden one never leaves a hole. False gives it to the
// nearest, which does not show it.
bool Cover(std::vector<StandIn>& stand_ins, uint32_t index, const Box& box) {
    float volume = Volume(box);
    bool covered = false;
    for (StandIn& s : stand_ins) {
        if (SharedVolume(box, s.box) <= kCovered * std::min(volume, Volume(s.box))) continue;
        s.covers.push_back(index);
        covered = true;
    }
    if (covered) return true;
    auto nearest = std::min_element(stand_ins.begin(), stand_ins.end(), [&](const StandIn& a, const StandIn& b) {
        return GapSquared(box, a.box) < GapSquared(box, b.box);
    });
    nearest->covers.push_back(index);
    return false;
}

void IndexPlaces() {
    g_places.clear();
    for (size_t d = 0; d < g_details.size(); d++) {
        const std::vector<StandIn>& stand_ins = g_details[d].stand_ins;
        for (size_t s = 0; s < stand_ins.size(); s++) g_places.insert({stand_ins[s].object, {d, s}});
    }
}

void Attach(uint32_t chunk) {
    Detail detail{chunk, {}, {}};
    for (uint32_t other : AlwaysLoaded()) AddStandIns(other, chunk, detail.stand_ins);
    AddUnlisted(chunk, detail.stand_ins);
    if (detail.stand_ins.empty()) return;
    uint32_t count = R32(chunk + kChunkObjectCount);
    detail.objects.resize(count);
    for (uint32_t i = 0; i < count; i++) {
        bool covered = Cover(detail.stand_ins, i, ReadBox(ChunkObject(chunk, i)));
        if (!covered) detail.objects[i].shown_by = 1;  // poles and columns have no low detail
    }
    for (StandIn& s : detail.stand_ins) Set(detail, s, false, true);
    SwapByDistance(detail);
    g_cell = 0;
    g_details.push_back(std::move(detail));
}

auto Find(uint32_t chunk) {
    return std::find_if(g_details.begin(), g_details.end(), [chunk](const Detail& d) { return d.chunk == chunk; });
}

void Detach(uint32_t chunk) {
    auto it = Find(chunk);
    if (it == g_details.end()) return;
    for (StandIn& s : it->stand_ins) Set(*it, s, false, false);
    g_details.erase(it);
}

// shown false only takes it out
void Renew(uint32_t chunk, bool shown) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Detach(chunk);
    if (shown) Attach(chunk);
    IndexPlaces();
}

bool StandsIn(uint32_t object) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_places.count(object) != 0;
}

void SetFloat(uint32_t address, float value) { W32(address, std::bit_cast<uint32_t>(value)); }

bool Attached(uint32_t chunk) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return Find(chunk) != g_details.end();
}

// a loaded chunk of that name whose detail shows, other than except
bool DetailShown(const char* name, uint32_t except) {
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        bool shown = (R8(chunk + kChunkFlags) & (kReady | kStandInsShown)) == kReady;
        bool named = _stricmp(GuestText(R32(chunk + kChunkName)), name) == 0;
        if (chunk != except && shown && named) return true;
    }
    return false;
}

// the objects chunk holds in place of others: all of them, or with shown_only those for chunks whose detail shows
template <typename Visit>
void EachHeldStandIn(uint32_t chunk, bool shown_only, Visit visit) {
    for (uint32_t i = 0; i < R32(chunk + kChunkStandInCount); i++) {
        uint32_t list = R32(chunk + kChunkStandIns) + i * kStandInBytes;
        if (shown_only && !DetailShown(GuestText(list), chunk)) continue;
        for (uint32_t o = 0; o < R32(list + kStandInObjectCount); o++) {
            visit(ChunkObject(chunk, R32(R32(list + kStandInObjects) + o * 4)));
        }
    }
}

// The game hides what a chunk holds in place of another only as that other loads (8211D568). One already in was
// missed, so its low detail came back once it left. A chunk fresh in hides those itself.
void HideForLoaded(uint32_t chunk) {
    EachHeldStandIn(chunk, true, [](uint32_t object) { Hide(object, true); });
}

uint32_t PlaceOf(uint32_t chunk) {
    uint32_t place = 0;
    while (place < R32(SYM_ChunkCount) && ChunkAt(place) != chunk) place++;
    return place;
}

}  // namespace

namespace sr::city {

// as 82128848
bool CellShows(uint32_t chunk) {
    uint32_t cell = R32(SYM_CityCell);
    if (!cell) return false;
    uint32_t id = R8(chunk + kChunkId);
    uint32_t pvs = R32(SYM_CityPvs + R32(SYM_CityPvsChunk) * kPvsBytes);
    uint32_t names = R8(SYM_CityCellOwnIds) ? 0 : R32(pvs + kPvsNames);
    if (names) id = R8(names + kNamesIds + id);
    return id != 0xFF && R8(cell + (id >> 3)) >> (id & 7) & 1;
}

void ForgetHeldStandIns() {
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        if ((R8(chunk + kChunkFlags) & (kAlwaysLoaded | kReady)) != kReady) continue;
        EachHeldStandIn(chunk, false, [](uint32_t object) { W16(object + kObjectHidden, 0); });
    }
}

const std::vector<CityObject>& DetailBehind(uint32_t stand_in, uint32_t frustum, uint32_t walk) {
    static std::vector<CityObject> found;
    std::lock_guard<std::mutex> lock(g_mutex);
    found.clear();
    auto [first, last] = g_places.equal_range(stand_in);
    for (auto it = first; it != last; ++it) {
        Detail& detail = g_details[it->second.detail];
        const StandIn& s = detail.stand_ins[it->second.stand_in];
        if (!s.hidden || CellShows(detail.chunk)) continue;
        uint32_t place = PlaceOf(detail.chunk);
        for (uint32_t index : s.covers) {
            if (std::exchange(detail.objects[index].queued, walk) == walk) continue;
            uint32_t object = ChunkObject(detail.chunk, index);
            if (!R16(object + kObjectHidden) && InView(frustum, object, object + kBoxMax)) {
                found.push_back({place, index});
            }
        }
    }
    return found;
}

}  // namespace sr::city

PPC_EXTERN_FUNC(GUEST_ORIG(City_ShowChunks));

// (frustum, u8 1 to take the camera cell) once a frame for the view: which chunks draw
PPC_FUNC(GUEST(City_ShowChunks)) {
    if (uint8_t(ctx.r[4]) && Streaming()) {
        uint32_t eye = uint32_t(ctx.r[3]) - kEyeToFrustum;
        std::lock_guard<std::mutex> lock(g_mutex);
        for (uint32_t i = 0; i < 3; i++) g_eye[i] = GF(eye + i * 4);
        for (Detail& d : g_details) SwapByDistance(d);
        ListStandIns();
    }
    GUEST_ORIG(City_ShowChunks)(ctx, base);
}

// r11 the camera cell shows the chunk r31. A loaded chunk always draws, its detail swapped by distance.
void ChunkShown(PPCContext& ctx, uint8_t*) {
    if (Streamed(uint32_t(ctx.r[31]))) ctx.r[11] = 1;
}

// before the drawn chunk r31 turns off the whole chunk its stand ins are in
bool StandInsStay(PPCContext& ctx, uint8_t*) { return Streaming() && !SwapsWhole(uint32_t(ctx.r[31])); }

// r31 the entry 82129550 queued for object r25 of the chunk r24, r19 its list, 0 the view's. An object shows as soon
// as one of its stand ins gives way, while the others still draw around it, so those go behind it.
void StandInBehind(PPCContext& ctx, uint8_t*) {
    uint32_t chunk = uint32_t(ctx.r[24]);
    if (uint32_t(ctx.r[19]) || !Streaming() || !(R8(chunk + kChunkFlags) & kAlwaysLoaded)) return;
    if (!StandsIn(ChunkObject(chunk, ctx.r[25]))) return;
    uint32_t item = R32(uint32_t(ctx.r[31]));
    uint32_t eye = ViewFrustum(ctx) - kEyeToFrustum;
    for (uint32_t i = 0; i < 12; i += 4) {
        uint32_t at = item + kItemPosition + i;
        SetFloat(at, GF(eye + i) + (GF(at) - GF(eye + i)) * kBehind);
    }
    for (uint32_t i = 0; i < kRotationBytes; i += 4) {
        uint32_t at = item + kItemRotation + i;
        SetFloat(at, GF(at) * kBehind);
    }
}

PPC_EXTERN_FUNC(GUEST_ORIG(City_SwapDetail));

// (chunk, u8 1 its detail shows) once it loaded and before it unloads: swaps all that other chunks hold in its place
PPC_FUNC(GUEST(City_SwapDetail)) {
    uint32_t chunk = uint32_t(ctx.r[3]);
    bool shown = uint8_t(ctx.r[4]);
    uint8_t flags = R8(chunk + kChunkFlags);
    bool by_distance = shown ? Streaming() && !(flags & (kAlwaysLoaded | kInterior)) : Attached(chunk);
    // not ready yet: loading, where a later swap finds every chunk in
    bool fresh = shown && Streaming() && !(flags & (kAlwaysLoaded | kReady));
    if (!by_distance) {
        GUEST_ORIG(City_SwapDetail)(ctx, base);
        if (fresh) HideForLoaded(chunk);
        if (!shown || !(flags & kAlwaysLoaded)) return;
        // its stand ins may be for chunks already in
        for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
            std::vector<StandIn> found;
            if (Streamed(ChunkAt(c))) AddStandIns(chunk, ChunkAt(c), found);
            if (!found.empty()) Renew(ChunkAt(c), true);
        }
        return;
    }
    // trees, and objects of chunks that also come and go, still swap whole
    std::vector<std::pair<uint32_t, uint32_t>> counts;
    for (uint32_t other : AlwaysLoaded()) counts.push_back({other + kChunkStandInCount, 0});
    for (auto& [count, kept] : counts) {
        kept = R32(count);
        W32(count, 0);
    }
    GUEST_ORIG(City_SwapDetail)(ctx, base);
    for (auto [count, kept] : counts) W32(count, kept);
    if (fresh) HideForLoaded(chunk);
    Renew(chunk, shown);
}
