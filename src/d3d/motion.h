// Motion vectors of the scene, for TAA and FSR. The title marks the scene's start, the base pass's start with the
// camera and the scene's end with clears no D3DCLEAR value uses; the render thread matches each draw to last
// frame's, whose vertex constants it runs again
#pragma once
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gpu {

constexpr uint32_t kClearMotionBegin = 0x400;  // the camera in the MotionCameraAt slot its occlusion method names
constexpr uint32_t kClearHudBegin = 0x800;  // the post effects done, frame generation keeps the frame
constexpr uint32_t kClearSceneBegin = 0x1000;  // the camera's pass, for FSR
constexpr uint32_t kClearSceneEnd = 0x2000;

// a camera's matrices as the render state keeps them (826306A8 +0x50 and +0x90), row major for row vectors
struct MotionCamera {
    float view[16] = {};
    float proj[16] = {};
};
// render thread: the camera a kClearMotionBegin marker names
MotionCamera MotionCameraAt(uint32_t slot);

// MOTION BLUR as the scene ends, in uv: how far a pixel smears for each unit of its motion, and the farthest; 0 none
struct MotionBlur {
    float scale = 0;
    float most = 0;
};

// HDR RENDERING as the scene ends: its glow's blur tap step in uv of the screen's height, 0 none, then its colour grade
struct HdrLook {
    float spread = 0;
    float saturation = 1;
    float contrast = 1;  // about mid grey
    float brightness = 0;  // added
    uint32_t tint = 0xFFFFFF;  // 0xRRGGBB, multiplied
};

// the title's clip space of a camera: its view times projection
void ClipMatrix(const MotionCamera& c, float out[16]);
// row major; false when singular
bool InvertMatrix(const double m[4][4], double out[4][4]);
bool InvertMatrix(const float m[16], double out[4][4]);
bool InvertMatrix(const float m[16], float out[16]);
// a clip position this frame to last frame's, for what stood still
bool Reprojection(const float now[16], const float last[16], float out[16]);

// last frame's world draws by signature and object position, with the vertex constant blocks their shaders read
class MotionHistory {
public:
    struct Draw {
        uint64_t signature = 0;
        float pos[3] = {};
        bool placed = false;
        bool taken = false;
        bool matched = false;
        bool moving = false;  // seen at another position, so a match may lie near it rather than on it
        uint32_t at = 0;  // first block in blocks
        uint64_t read[2] = {};
        uint32_t next = UINT32_MAX;  // the next draw of its signature
        uint32_t next_here = UINT32_MAX;  // the next of its signature at its position
    };

    void Begin();
    // the blocks read marks, from the title's big endian bank; pos null for a draw without an object position
    Draw& Record(uint64_t signature, const float* pos, const uint64_t (&read)[2], const uint8_t* be);
    // last frame's draw for a placed one, null when none: of its signature, at its position or, for one that moves,
    // near it, the one whose constants are nearest, since instances of one mesh share both and differ only in their
    // constants. A copy that only came into view must not take a still neighbour's place
    const Draw* Match(Draw& now);
    // a draw's blocks at their places in a 4 KB bank
    void Copy(const Draw& d, uint8_t* bank) const;

private:
    // a signature's draws in draw order; kept across frames, so only a frame's own count
    struct Chain {
        uint32_t first = 0;
        uint32_t last = 0;
        uint32_t frame = 0;
        uint64_t varying[2] = {};  // a bit per block of the draws' own, set where they differ
        // kept across frames: two draws at one position (terrain sectors), so it names no object; ever two in a frame
        bool shared = false;
        bool multi = false;
    };
    // a signature at one position, so draws there are found without walking its chain
    struct Spot {
        uint64_t signature = 0;
        uint32_t pos[3] = {};
        bool operator==(const Spot&) const = default;
    };
    struct SpotHash {
        size_t operator()(const Spot& s) const;
    };
    struct SpotDraws {
        uint32_t first = 0;
        uint32_t last = 0;
    };
    // false for a position that is not finite, which equals no other
    static bool SpotOf(uint64_t signature, const float (&pos)[3], Spot& out);
    static void MarkVarying(Chain& c, const uint8_t* first, const uint8_t* draw, size_t blocks);
    Draw* Nearest(const Draw& now, const Chain& c, bool here);
    void MarkStarted();
    struct Frame {
        std::vector<Draw> draws;
        std::vector<uint8_t> blocks;
        std::unordered_map<uint64_t, Chain> by_signature;
        std::unordered_map<Spot, SpotDraws, SpotHash> at_spot;
        uint32_t frame = 0;
    };
    Frame frames_[2];
    int now_ = 0;
};

}  // namespace gpu

namespace d3d {
// on the title's thread before the scene's first draw, at the base pass's start, and before the scene's last resolve
void SceneBegin(uint32_t dev);
void MotionBegin(uint32_t dev, const gpu::MotionCamera& c);
void SceneEnd(uint32_t dev, const gpu::MotionBlur& blur, const gpu::HdrLook& hdr);
// on the render thread once the scene's post effects are done, before the 2D the game queued draws
void HudBegin(uint32_t dev);
}  // namespace d3d
