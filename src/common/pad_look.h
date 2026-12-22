// the controller's look: the gyro turning the view beside the right stick
#pragma once

namespace sr {

// radians, yaw right and pitch down positive, as the follow camera turns
struct GyroLook {
    double yaw = 0;
    double pitch = 0;
    bool recenter = false;
};

// guest thread, each follow camera update: the gyro's turn since the last one, in the game's own invert
GyroLook TakeGyroLook();

// guest thread, each FINE AIM camera update: turns it by the right stick
void TurnFineAim(float seconds);

}  // namespace sr
