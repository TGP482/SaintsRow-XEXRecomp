// DEPTH OF FIELD: with it off the frame the renderer is handed has its depth of field effect cleared, so cutscenes
// draw sharp as the frames without it do; the game's own flag stays as its cutscenes set it
#include "common/settings.h"
#include "xdk/hle.h"

namespace {

// Fb_params: u8 per full screen effect from +0xB0, FB_DOF_BLUR's at +0xB2 (fb_dof 8217F360)
constexpr uint32_t kDofActive = 0xB2;

}  // namespace

void DepthOfFieldCopied(PPCContext& ctx, uint8_t*) {
    if (!sr::Get().depth_of_field) kernel::W8(SYM_FbParamsRender + kDofActive, 0);
}
