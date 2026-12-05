// the main menu's list as the port changes it
#pragma once

namespace sr {

// guest thread, at the end of the main menu's build: takes the XBOX LIVE item off the list, the items below move up
void HideLiveItem();

}  // namespace sr
