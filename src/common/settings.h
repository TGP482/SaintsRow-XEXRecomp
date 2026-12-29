// the game's own settings, beside the runtime's in the settings file
#pragma once
#include <string>

#include "app/app.h"
#include "common/gyro.h"

namespace sr {

struct Settings {
    bool skip_intros = false;  // the THQ and Volition logo movies and the legal screen at boot
    bool tutorials = true;  // the help boxes that explain the game as it goes
    uint32_t minimap_size = 0;  // 0 large as the game, 1 medium, 2 small, 3 very small
    bool sprint_shake = false;  // the camera bobs and sways while sprinting on foot
    bool fine_aim = true;  // the shoulder camera on its bind
    bool first_person = false;  // the player's eyes as the camera on foot, its bind turns it on and off
    bool fps_counter = false;  // the frame rate at the top left
    bool hdr_output = true;  // HDR10 on a display with Windows HDR on
    uint32_t colour_blind = 0;  // 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia
    bool smaa = false;
    bool taa = false;  // temporal anti aliasing in place of MSAA, sharpened by AMD CAS
    bool fsr = false;  // AMD FSR in place of MSAA, the render resolution its input
    uint32_t frame_generation = 0;  // AMD FSR frames generated between each two rendered, 0 off to 3 (4X)
    uint32_t ambient_occlusion = 0;  // 0 off, 1 SSAO, 2 GTAO, 3 RTAO
    bool volumetric_clouds = false;  // cumulus over the sky, lit by the sun or the moon
    uint32_t shadow_resolution = 960;  // the sun shadow map's side at the render scale, 960 as the game, 0 no shadows
    uint32_t shadow_filter = 0;  // the sun shadow map's edges, kFilterSharp as the game
    // draw distance multipliers, 1 as the game to 8
    uint32_t object_distance = 1;  // the city's buildings, props and clutter
    uint32_t detail_distance = 1;  // every model's and tree's LODs, trees and small vehicle parts
    uint32_t shadow_distance = 1;
    bool city_streaming = false;  // the nearest chunks stay loaded, LODs by distance; else two chunks as the game
    bool item_glow = true;  // the glow on dropped cash and weapons
    bool depth_of_field = true;  // the cutscenes' blur on what is out of focus
    bool motion_blur = false;  // the scene smeared along its motion, more when sprinting, falling or driving
    bool hdr_rendering = false;  // a soft glow and a warm colour grade, by the time of day
    bool loading_shaders = true;  // the recorded shaders and pipelines compile while loading screens hold, else async
    bool achievement_notification = true;  // the popup when an achievement unlocks
    std::string monitor;  // its device name, \\.\DISPLAY2; empty the primary
    uint32_t fov = 75;  // horizontal degrees at 16:9, 45 to 140; 75 is the game's on foot
    uint32_t first_person_fov = 75;  // the same in first person, its arms and gun stay at 75
    float mouse_sensitivity_x = 1.0f;
    float mouse_sensitivity_y = 1.0f;
    float aim_sensitivity_x = 1.0f;  // in place of the two above while zoomed in to aim
    float aim_sensitivity_y = 1.0f;
    bool invert_mouse_x = false;
    bool invert_mouse_y = false;
    bool aim_assist = true;  // the controller's; never on keyboard and mouse
    uint32_t vibration_strength = 100;  // percent of the game's rumble, 10 to 200
    bool custom_foot_scheme = false;  // Custom picked as the on foot control scheme, after Scheme C
    bool custom_vehicle_scheme = false;  // Custom picked as the driving control scheme
    gyro::Settings gyro;  // the controller's gyro turns the view, beside the right stick
    bool invincible = false;  // the player takes no damage
    bool infinite_ammo = false;  // weapons fire without taking rounds
    bool max_notoriety = false;  // the police's notoriety held at its top level
    bool max_respect = false;  // respect held at the most bars the HUD counts
    bool infinite_sprint = false;  // sprinting never tires the player
    bool loadout = false;  // the best weapons and the most cash, given once in each game
    bool noclip = false;  // the noclip key flies the player
};

enum : uint32_t { kFilterSharp, kFilterSoft, kFilterPcss };

Settings& Get();
// without MSAA alpha to mask's dither is averaged back by its marks in the motion target; Direct3D 12 so far
inline bool SmoothDither() {
    return app::Get().msaa <= 1 && app::Get().renderer == app::Renderer::D3D12 && !Get().taa && !Get().fsr;
}
// the scene's motion vectors are wanted
inline bool Motion() {
    return Get().taa || Get().fsr || Get().frame_generation || Get().motion_blur || SmoothDither();
}

// the game window's display has Windows HDR on (d3d12.cpp); any thread
bool HdrDisplay();
// inline ray tracing for RTAO, known once the renderer made its device (d3d12.cpp)
bool RayTracing();

// GameInfo load and save
void LoadSettings(const void* table);
void SaveSettings(void* table);

}  // namespace sr
