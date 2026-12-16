// City streaming. The game held the two chunks around the player and traded one for another at the border. Here as many
// as fit in memory stay loaded, the nearest ones, each read before the player gets to it, and what comes and goes with
// them is made room for. WORLD CULLING picks between the two. Multiplayer maps are one chunk and always load as the
// game does.
#include <cmath>
#include <iterator>
#include <string_view>

#include "core/log.h"
#include "game/city.h"
#include "kernel/memory.h"

using namespace sr::city;

namespace {

constexpr uint32_t kGameSlots = 2;
constexpr uint32_t kMostExtraSlots = 2;
constexpr uint32_t kFreeMemory = 0x1000000;  // physical memory left for everything else
constexpr float kKeepLoaded = 30;  // metres a loaded chunk counts as nearer, so two never trade back and forth

// the city
constexpr uint32_t kCityNameCount = 0x08;
constexpr uint32_t kCityNames = 0x0C;
constexpr uint32_t kCityMapAreas = 0x88;  // what each chunk's minimap covers: min x, min z, max x, max z
constexpr uint32_t kMapAreaBytes = 16;
constexpr uint32_t kCityTriggerCount = 0x94;
constexpr uint32_t kCityTriggers = 0x98;
constexpr uint8_t kNoChunk = 0xFF;

// the volumes that ask for a chunk while the player is inside
constexpr uint32_t kTriggerBytes = 0x2C;
constexpr uint32_t kTriggerMin = 0x08;
constexpr uint32_t kTriggerMax = 0x14;
constexpr uint32_t kTriggerChunk = 0x20;
constexpr uint32_t kTriggerShape = 0x24;
constexpr uint32_t kTriggerFlags = 0x28;
constexpr uint32_t kForInterior = 1;
constexpr uint32_t kByCamera = 2;

// City_FindChunks's two lists, the loaded chunks not asked for then the ones to load
constexpr uint32_t kToLoad = 0x18;
constexpr uint32_t kListData = 0x04;
constexpr uint32_t kListMost = 0x08;
constexpr uint32_t kListCount = 0x0C;

// a memory pool
constexpr uint32_t kPoolBytes = 0x44;
constexpr uint32_t kPoolMemory = 0x04;
constexpr uint32_t kPoolUsed = 0x28;
constexpr uint32_t kPoolMark = 0x2C;
constexpr uint32_t kPoolFlags = 0x36;
constexpr uint32_t kPoolSize = 0x38;
constexpr uint32_t kPoolMarkEnd = 0x3C;
constexpr uint32_t kPoolEnd = 0x40;
constexpr uint32_t kPoolProtect = 0x20000004;  // read write, 64 KB pages

// vertex and index buffer headers: the always loaded chunks take 5060 of the game's 10240, others up to 1520
constexpr uint32_t kBufferBytes = 0x28;
constexpr uint32_t kBufferNext = 0x20;
constexpr uint32_t kBufferPrevious = 0x24;
constexpr uint32_t kMoreBuffers = 4096;

// the triggers of the last chunks loaded, 32 for each
constexpr uint32_t kTriggerSlotBytes = 0x3108;
constexpr uint32_t kTriggerSlots = 8;

constexpr uint32_t kMostLinked = 64;

// trees' collision around the player, in metres
constexpr float kTreeSolid = 150;
constexpr float kTreeFree = 200;
constexpr uint32_t kTreeFrames = 8;  // frames to go over every tree
constexpr uint32_t kNone = 0xFFFFFFFF;
constexpr uint32_t kAddingBodies = 1;
constexpr uint32_t kRemovingBodies = 2;

struct Trigger {
    uint32_t address;
    uint8_t chunk;
};

struct Candidate {
    uint8_t id;
    float distance;  // below 0 inside its trigger
    bool loaded;
};

struct FrameChunks {
    uint32_t count;
    uint32_t chunks[16];
    bool ready[16];
};

std::vector<uint32_t> g_extra_pools;
thread_local bool g_ahead = false;  // the player's frame asks, not a teleport that waits for the chunks
FrameChunks g_frame_chunks;
bool g_streaming = false;  // WORLD CULLING once the loaded chunks follow it

const char* GuestText(uint32_t text) { return static_cast<const char*>(HostPtr(text)); }

bool StreamedCity() {
    if (!SYM_City) return false;  // the demo
    uint32_t city = R32(SYM_City);
    return city && R32(city + kCityTriggerCount) && !R8(SYM_Multiplayer);
}

uint32_t Slots() { return kGameSlots + uint32_t(g_extra_pools.size()); }

void AddBuffers(PPCContext& ctx, uint32_t pool, uint32_t free) {
    uint32_t buffers = mem::AllocSystem(kBufferBytes * kMoreBuffers);
    for (uint32_t i = 0; i < kMoreBuffers; i++) {
        uint32_t buffer = buffers + i * kBufferBytes;
        W32(buffer + kBufferNext, buffer);
        W32(buffer + kBufferPrevious, buffer);
        CallGuest(ctx, free, {pool, buffer});
    }
}

// another chunk pool, empty
void AddPool() {
    uint32_t size = R32(SYM_ChunkPool0 + kPoolSize);
    uint32_t used = mem::Query().physical_used * mem::kPage;
    if (used + size + kFreeMemory > mem::kPhysicalSize) return;
    uint32_t memory = mem::AllocPhysical(size, kPoolProtect, 0, kNone, mem::kLargePage);
    if (!memory) return;
    uint32_t pool = mem::AllocSystem(kPoolBytes);
    std::memcpy(HostPtr(pool), HostPtr(SYM_ChunkPool0), kPoolBytes);
    W32(pool + kPoolMemory, memory);
    W32(pool + kPoolUsed, 0);
    W32(pool + kPoolMark, 0);
    W16(pool + kPoolFlags, 0);
    W32(pool + kPoolMarkEnd, size);
    W32(pool + kPoolEnd, size);
    g_extra_pools.push_back(pool);
}

bool Empty(uint32_t pool) {
    return R32(pool + kPoolEnd) - R32(pool + kPoolUsed) == R32(pool + kPoolSize);
}

// room for more than the game's two chunks, once
void MakeRoom(PPCContext& ctx) {
    static bool made = false;
    if (made) return;
    made = true;
    for (uint32_t i = 0; i < kMostExtraSlots; i++) AddPool();
    AddBuffers(ctx, SYM_VertexBuffers, SYM_VertexBuffer_Free);
    AddBuffers(ctx, SYM_IndexBuffers, SYM_IndexBuffer_Free);
    LOGR("streaming: %u city chunks at once, %u MB of physical memory left", Slots(),
         (mem::kPhysicalSize - mem::Query().physical_used * mem::kPage) >> 20);
}

uint8_t ChunkId(const char* name) {
    uint32_t city = R32(SYM_City);
    for (uint32_t i = 0; i < R32(city + kCityNameCount); i++) {
        if (_stricmp(GuestText(R32(R32(city + kCityNames) + i * 4)), name) == 0) return uint8_t(i);
    }
    return kNoChunk;
}

// the chunk a trigger asks for now: missions put their own in the place of one, and open another
uint8_t AskedChunk(uint32_t trigger) {
    static const char* const kVariants[] = {"sr_chunk32_ms", "sr_chunk32_ms2", "sr_chunk32_ms3"};
    const char* name = GuestText(R32(trigger + kTriggerChunk));
    uint32_t variant = R32(SYM_CityVariant);
    if (_stricmp(name, kVariants[0]) == 0 && variant < std::size(kVariants)) name = kVariants[variant];
    if (_stricmp(name, "sr_chunk32_yacht") == 0 && !R32(SYM_CityYacht)) return kNoChunk;
    return ChunkId(name);
}

// every trigger and its chunk, names looked up again once the city or its missions change
const std::vector<Trigger>& Triggers() {
    static std::vector<Trigger> triggers;
    static uint32_t state[4];
    uint32_t city = R32(SYM_City);
    uint32_t list = R32(city + kCityTriggers);
    uint32_t now[] = {city, list, R32(SYM_CityVariant), R32(SYM_CityYacht)};
    if (std::equal(now, now + 4, state)) return triggers;
    std::copy(now, now + 4, state);
    triggers.clear();
    for (uint32_t i = 0; i < R32(city + kCityTriggerCount); i++) {
        uint32_t trigger = list + i * kTriggerBytes;
        triggers.push_back({trigger, AskedChunk(trigger)});
    }
    return triggers;
}

float BoxDistance(uint32_t trigger, uint32_t position) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float at = GF(position + i);
        float away = std::max({GF(trigger + kTriggerMin + i) - at, at - GF(trigger + kTriggerMax + i), 0.0f});
        sum += away * away;
    }
    return std::sqrt(sum);
}

void AddAsked(uint32_t trigger) {
    uint32_t count = R32(SYM_CityAskedCount);
    W32(SYM_CityAsked + count * 8, R32(trigger + kTriggerChunk));
    W32(SYM_CityAsked + count * 8 + 4, trigger);
    W32(SYM_CityAskedCount, count + 1);
}

void Put(uint32_t list, uint8_t chunk) {
    uint32_t count = R32(list + kListCount);
    if (count == R32(list + kListMost)) return;
    W32(R32(list + kListData) + count * 4, chunk);
    W32(list + kListCount, count + 1);
}

std::vector<uint8_t> Loaded(uint8_t kind) {
    std::vector<uint8_t> ids;
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        uint8_t flags = R8(chunk + kChunkFlags);
        if (kind == kInterior && !(flags & kReady)) continue;
        if ((flags & (kAlwaysLoaded | kInterior)) == kind) ids.push_back(R8(chunk + kChunkId));
    }
    return ids;
}

bool Has(const std::vector<uint8_t>& ids, uint8_t id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

// The nearest chunks, as many as there is room for, in front of the others. Each one's nearest trigger counts.
std::vector<Candidate> Nearest(const std::vector<Candidate>& asked, const std::vector<uint8_t>& loaded) {
    std::vector<Candidate> chunks;
    for (uint8_t id : loaded) chunks.push_back({id, HUGE_VALF, true});
    for (const Candidate& a : asked) {
        auto it = std::find_if(chunks.begin(), chunks.end(), [&](const Candidate& c) { return c.id == a.id; });
        if (it == chunks.end()) it = chunks.insert(it, {a.id, HUGE_VALF, false});
        float distance = it->loaded && a.distance > 0 ? std::max(a.distance - kKeepLoaded, 0.0f) : a.distance;
        it->distance = std::min(it->distance, distance);
    }
    std::stable_sort(chunks.begin(), chunks.end(),
                     [](const Candidate& a, const Candidate& b) { return a.distance < b.distance; });
    return chunks;
}

bool LoadsNow() {
    constexpr uint32_t kDone = 3;
    constexpr uint32_t kCancelled = 4;
    uint32_t state = R32(SYM_ChunkLoadState);
    return state != 0 && state != kDone && state != kCancelled;
}

// what to load and what may go for it, best first
void Choose(const std::vector<Candidate>& chunks, uint8_t keep, uint32_t lists) {
    size_t loaded = std::count_if(chunks.begin(), chunks.end(), [](const Candidate& c) { return c.loaded; });
    size_t room = std::min(chunks.size(), size_t(Slots()));
    bool asked = false;
    for (size_t i = 0; i < room; i++) {
        if (chunks[i].loaded || chunks[i].distance >= 0) continue;
        Put(lists + kToLoad, chunks[i].id);
        asked = true;
    }
    // ahead of the player one at a time, a load under way is never dropped for another
    for (size_t i = 0; i < room && g_ahead && !asked && !LoadsNow(); i++) {
        if (chunks[i].loaded) continue;
        Put(lists + kToLoad, chunks[i].id);
        asked = true;
    }
    size_t over = loaded + R32(lists + kToLoad + kListCount);
    for (size_t i = chunks.size(); i-- > room && over > Slots();) {
        if (!chunks[i].loaded || chunks[i].id == keep) continue;
        Put(lists, chunks[i].id);
        over--;
    }
}

struct Wanted {
    std::vector<Candidate> chunks;
    std::vector<uint8_t> interiors;
};

// what the triggers ask for, those the player is in and how far the others are
Wanted AskTriggers(PPCContext& ctx, uint32_t camera, uint32_t position) {
    Wanted wanted;
    W32(SYM_CityAskedCount, 0);
    for (const Trigger& t : Triggers()) {
        uint32_t flags = R32(t.address + kTriggerFlags);
        uint32_t at = flags & kByCamera ? camera : position;
        float distance = BoxDistance(t.address, at);
        if (distance == 0 && CallGuest(ctx, SYM_Shape_Holds, {R32(t.address + kTriggerShape), at}) & 0xFF) {
            AddAsked(t.address);
            distance = -1;
        }
        if (t.chunk == kNoChunk) continue;
        if (!(flags & kForInterior)) wanted.chunks.push_back({t.chunk, distance, false});
        else if (distance < 0 && !Has(wanted.interiors, t.chunk)) wanted.interiors.push_back(t.chunk);
    }
    return wanted;
}

uint8_t PlayerChunk(PPCContext& ctx) {
    constexpr uint32_t kMethod = 0x20;  // in its vtable
    uint32_t player = R32(SYM_Player);
    return player ? uint8_t(CallGuest(ctx, R32(R32(player) + kMethod), {player})) : kNoChunk;
}

void Unload(PPCContext& ctx, uint8_t id) {
    uint32_t place = 0;
    while (R8(ChunkAt(place) + kChunkId) != id) place++;
    CallGuest(ctx, SYM_City_Unload, {place});
}

// the farthest go, as many as the game has no room for
void UnloadExtra(PPCContext& ctx, uint32_t camera, uint32_t position) {
    std::vector<uint8_t> loaded = Loaded(0);
    std::vector<Candidate> chunks = Nearest(AskTriggers(ctx, camera, position).chunks, loaded);
    uint8_t keep = PlayerChunk(ctx);
    size_t count = loaded.size();
    for (size_t i = chunks.size(); i-- && count > kGameSlots;) {
        if (!chunks[i].loaded || chunks[i].id == keep) continue;
        Unload(ctx, chunks[i].id);
        count--;
    }
}

bool TreeNear(uint32_t tree, uint32_t position, float distance) {
    float sum = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        float away = GF(tree + kTreePosition + i) - GF(position + i);
        sum += away * away;
    }
    return sum < distance * distance;
}

// a batch of bodies in or out of the physics at once, as 8251A6E0 and 8251A868
void BeginBodies(uint32_t mode) {
    W32(SYM_PhysicsBatchCount, 0);
    W8(SYM_PhysicsBatchActive, 1);
    W32(SYM_PhysicsBatch, mode);
}

void EndBodies(PPCContext& ctx) {
    CallGuest(ctx, SYM_Physics_EndBatch, {});
    W32(SYM_PhysicsBatch, 0);
}

void MakeTreeSolid(PPCContext& ctx, uint32_t chunk, uint32_t tree, uint32_t runtime) {
    uint32_t model = R32(SYM_TreeModels + R32(runtime + kRuntimeModel) * 4);
    ctx.f[1] = GF(tree + kTreeSize);
    uint32_t shape = uint32_t(CallGuest(ctx, SYM_Tree_MakeShape, {model}));
    W32(runtime + kRuntimeShape, shape);
    if (shape != kNone) CallGuest(ctx, SYM_Tree_MakeBody, {chunk, tree});
}

void FreeTree(PPCContext& ctx, uint32_t runtime) {
    if (R32(runtime + kRuntimeBody) != kNone) CallGuest(ctx, SYM_Physics_FreeBody, {R32(runtime + kRuntimeBody)});
    CallGuest(ctx, SYM_Physics_FreeShape, {R32(runtime + kRuntimeShape)});
    W32(runtime + kRuntimeBody, kNone);
    W32(runtime + kRuntimeShape, kNone);
}

// The game gave every loaded tree a body and a shape of the 5000 there are, 3620 of them always loaded.
void StreamTrees(PPCContext& ctx, uint32_t position) {
    static uint32_t turn = 0;
    turn = (turn + 1) % kTreeFrames;
    for (uint32_t mode : {kRemovingBodies, kAddingBodies}) {
        BeginBodies(mode);
        for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
            uint32_t chunk = ChunkAt(c);
            if (!(R8(chunk + kChunkFlags) & kReady)) continue;
            for (uint32_t i = turn; i < R32(chunk + kChunkTreeCount); i += kTreeFrames) {
                uint32_t tree = R32(chunk + kChunkTrees) + i * kTreeBytes;
                uint32_t runtime = R32(chunk + kChunkTreeRuntimes) + i * kRuntimeBytes;
                if (int32_t(R32(runtime + kRuntimeModel)) < 0) continue;
                bool solid = R32(runtime + kRuntimeShape) != kNone;
                if (mode == kRemovingBodies && solid && !TreeNear(tree, position, kTreeFree)) FreeTree(ctx, runtime);
                if (mode == kAddingBodies && !solid && TreeNear(tree, position, kTreeSolid)) {
                    MakeTreeSolid(ctx, chunk, tree, runtime);
                }
            }
        }
        EndBodies(ctx);
    }
}

// every loaded tree at once, as the game has them
void MakeTreesSolid(PPCContext& ctx) {
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        if (!(R8(chunk + kChunkFlags) & kReady)) continue;
        BeginBodies(kAddingBodies);
        for (uint32_t i = 0; i < R32(chunk + kChunkTreeCount); i++) {
            uint32_t runtime = R32(chunk + kChunkTreeRuntimes) + i * kRuntimeBytes;
            if (int32_t(R32(runtime + kRuntimeModel)) < 0 || R32(runtime + kRuntimeShape) != kNone) continue;
            MakeTreeSolid(ctx, chunk, R32(chunk + kChunkTrees) + i * kTreeBytes, runtime);
        }
        EndBodies(ctx);
    }
}

void SwapDrawnChunks(PPCContext& ctx, bool shown) {
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        uint8_t kind = R8(chunk + kChunkFlags) & (kAlwaysLoaded | kInterior | kReady | kStandInsShown);
        if (kind == kReady) CallGuest(ctx, SYM_City_SwapDetail, {chunk, shown});
    }
}

// WORLD CULLING changed: the loaded chunks go over to the other way between two loads
void FollowSetting(PPCContext& ctx, uint32_t camera, uint32_t position) {
    bool streaming = sr::Get().city_streaming;
    if (streaming == g_streaming || !StreamedCity() || !R8(SYM_CityLoads) || LoadsNow()) return;
    CallGuest(ctx, SYM_Render_Wait, {});
    if (!streaming) UnloadExtra(ctx, camera, position);
    SwapDrawnChunks(ctx, false);
    g_streaming = streaming;
    SwapDrawnChunks(ctx, true);
    if (!streaming) MakeTreesSolid(ctx);
    LOGR("streaming: %s, %zu city chunks in", streaming ? "on" : "off", Loaded(0).size());
}

// sr_chunk05 comes with its piece of the minimap, sr_chunk05_mec01 has none
bool HasMap(uint32_t chunk) {
    if ((R8(chunk + kChunkFlags) & (kAlwaysLoaded | kInterior | kReady)) != kReady) return false;
    std::string_view name = GuestText(R32(chunk + kChunkName));
    return name.find('_') == name.rfind('_');
}

// metres to the nearest edge of the chunk's minimap, below 0 outside it
float InsideMap(uint32_t chunk, uint32_t position) {
    uint32_t area = R32(R32(SYM_City) + kCityMapAreas) + R8(chunk + kChunkId) * kMapAreaBytes;
    float x = GF(position);
    float z = GF(position + 8);
    return std::min({x - GF(area), z - GF(area + 4), GF(area + 8) - x, GF(area + 12) - z});
}

uint32_t LinkedChunks() {
    static const uint32_t chunks = mem::AllocSystem(kMostLinked * 4);
    return chunks;
}

}  // namespace

namespace sr::city {

bool Streaming() { return g_streaming && StreamedCity(); }

bool Streamed(uint32_t chunk) {
    return Streaming() && (R8(chunk + kChunkFlags) & (kAlwaysLoaded | kInterior | kReady)) == kReady;
}

}  // namespace sr::city

PPC_EXTERN_FUNC(GUEST_ORIG(City_Stream));

// (camera, player position, u8 keep the player's chunk) once a frame
PPC_FUNC(GUEST(City_Stream)) {
    uint32_t position = uint32_t(ctx.r[4]);
    FollowSetting(ctx, uint32_t(ctx.r[3]), position);
    g_ahead = true;
    GUEST_ORIG(City_Stream)(ctx, base);
    g_ahead = false;
    if (Streaming()) StreamTrees(ctx, position);
}

PPC_EXTERN_FUNC(GUEST_ORIG(City_FindChunks));

// (camera, player position, the streamed chunks' lists, the interiors' lists, u8 keep the player's chunk)
PPC_FUNC(GUEST(City_FindChunks)) {
    if (!Streaming()) {
        GUEST_ORIG(City_FindChunks)(ctx, base);
        return;
    }
    uint32_t camera = uint32_t(ctx.r[3]);
    uint32_t position = uint32_t(ctx.r[4]);
    uint32_t lists = uint32_t(ctx.r[5]);
    uint32_t interior_lists = uint32_t(ctx.r[6]);
    bool keeps = uint8_t(ctx.r[7]);
    MakeRoom(ctx);
    Wanted wanted = AskTriggers(ctx, camera, position);
    uint8_t keep = keeps ? PlayerChunk(ctx) : kNoChunk;
    Choose(Nearest(wanted.chunks, Loaded(0)), keep, lists);
    std::vector<uint8_t> loaded = Loaded(kInterior);
    for (uint8_t id : loaded) {
        if (!Has(wanted.interiors, id) && id != keep) Put(interior_lists, id);
    }
    for (uint8_t id : wanted.interiors) {
        if (!Has(loaded, id)) Put(interior_lists + kToLoad, id);
    }
}

// r11 the streamed chunks loaded, before the compare with the game's two
void ChunkRoom(PPCContext& ctx, uint8_t*) {
    if (Streaming()) ctx.r[11] = ctx.r[11] < Slots() ? 0 : kGameSlots;
}

PPC_EXTERN_FUNC(GUEST_ORIG(City_FreePool));

// the pool the next chunk loads into, 0 for none
PPC_FUNC(GUEST(City_FreePool)) {
    if (!Streaming()) {
        GUEST_ORIG(City_FreePool)(ctx, base);
        return;
    }
    std::vector<uint32_t> pools = {SYM_ChunkPool0, SYM_ChunkPool1};
    pools.insert(pools.end(), g_extra_pools.begin(), g_extra_pools.end());
    auto it = std::find_if(pools.begin(), pools.end(), Empty);
    ctx.r[3] = it == pools.end() ? 0 : *it;
}

// false leaves a tree without a body as its chunk loads, StreamTrees gives it one near the player
bool TreeLoadsSolid(PPCContext&, uint8_t*) { return !Streaming(); }

// the chunks whose traffic paths link to others', an array of 3 in the game
void LinkedChunksAppend(PPCContext& ctx, uint8_t*) { ctx.r[10] = LinkedChunks(); }
void LinkedChunksFind(PPCContext& ctx, uint8_t*) { ctx.r[11] = LinkedChunks(); }
void LinkedChunksRemove(PPCContext& ctx, uint8_t*) { ctx.r[8] = ctx.r[9] = LinkedChunks(); }
void LinkedChunksWalk(PPCContext& ctx, uint8_t*) { ctx.r[30] = LinkedChunks(); }

// r11 the trigger slots, 2 in the game, r10 their count up to 2 or r6 down to 0
void TriggerSlots(PPCContext& ctx, uint8_t*) {
    static const uint32_t slots = [&ctx] {
        uint32_t memory = mem::AllocSystem(kTriggerSlotBytes * kTriggerSlots);
        for (uint32_t i = 0; i < kTriggerSlots; i++) {
            CallGuest(ctx, SYM_TriggerSlot_Construct, {memory + i * kTriggerSlotBytes});
        }
        return memory;
    }();
    ctx.r[11] = slots;
    ctx.r[10] = uint64_t(int64_t(kGameSlots) - int64_t(kTriggerSlots));
    ctx.r[6] = kTriggerSlots;
}

// r3 the player's chunk, r31 the two the minimap can show. With more loaded the player's may be missing there, and the
// black past another's edge showed. Streaming shows the one that reaches farthest around the player.
void MinimapChunk(PPCContext& ctx, uint8_t*) {
    constexpr uint32_t kPosition = 0x14;
    if (!StreamedCity()) return;
    uint32_t shown = kNoChunk;
    float farthest = -HUGE_VALF;
    for (uint32_t c = 0; c < R32(SYM_ChunkCount); c++) {
        uint32_t chunk = ChunkAt(c);
        uint32_t id = R8(chunk + kChunkId);
        if (!HasMap(chunk) || (!Streaming() && id != uint32_t(ctx.r[3]))) continue;
        float inside = InsideMap(chunk, R32(SYM_Player) + kPosition);
        if (inside <= farthest) continue;
        farthest = inside;
        shown = id;
    }
    if (shown == kNoChunk) return;
    ctx.r[3] = shown;
    uint32_t list = uint32_t(ctx.r[31]);
    if (R32(list) != shown && R32(list + 4) != shown) W32(list, shown);
}

FrameChunks FrameChunksNow() {
    FrameChunks now{};
    for (uint32_t c = 0; c < R32(SYM_ChunkCount) && now.count < std::size(now.chunks); c++) {
        uint32_t chunk = ChunkAt(c);
        uint8_t flags = R8(chunk + kChunkFlags);
        if (flags & kAlwaysLoaded) continue;
        now.chunks[now.count] = chunk;
        now.ready[now.count++] = flags & kReady;
    }
    return now;
}

// the chunks this frame's lights were found for, 3 in the game
void FrameChunksFound(PPCContext&, uint8_t*) { g_frame_chunks = FrameChunksNow(); }

// r5 1 when they are still the loaded ones, so the frame keeps its lights
bool FrameChunksKept(PPCContext& ctx, uint8_t*) {
    FrameChunks now = FrameChunksNow();
    ctx.r[5] = std::memcmp(&now, &g_frame_chunks, sizeof(now)) == 0;
    return true;
}
