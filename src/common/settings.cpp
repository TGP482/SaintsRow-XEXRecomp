#include "common/settings.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <toml++/toml.hpp>

#include "common/keys.h"
#include "common/pad_binds.h"
#include "core/diag.h"
#include "d3d/fsr.h"

namespace sr {

namespace {

constexpr float kMinSensitivity = 0.02f;
constexpr float kMaxSensitivity = 4.0f;

float LoadSensitivity(const toml::table& t, const char* key, float value) {
    return std::clamp(t[key].value_or(value), kMinSensitivity, kMaxSensitivity);
}

uint32_t LoadDistance(const toml::table& t, const char* key) {
    uint32_t shared = t["draw_distance"].value_or(1u);  // the one setting saved before they were split
    return std::clamp(t[key].value_or(shared), 1u, 8u);
}

double Rounded(float v) { return std::round(v * 100.0) / 100.0; }

}  // namespace

Settings& Get() {
    static Settings s;
    return s;
}

void LoadSettings(const void* table) {
    auto& t = *static_cast<const toml::table*>(table);
    Settings& s = Get();
    s.monitor = t["monitor"].value_or(s.monitor);
    s.fov = std::clamp(t["fov"].value_or(s.fov), 45u, 140u);
    s.first_person_fov = std::clamp(t["first_person_fov"].value_or(s.first_person_fov), 45u, 140u);
    s.skip_intros = t["skip_intros"].value_or(s.skip_intros);
    s.tutorials = t["tutorials"].value_or(s.tutorials);
    s.achievement_notification = t["achievement_notification"].value_or(s.achievement_notification);
    s.minimap_size = std::min(t["minimap_size"].value_or(s.minimap_size), 3u);
    s.sprint_shake = t["sprint_shake"].value_or(s.sprint_shake);
    s.fine_aim = t["fine_aim"].value_or(s.fine_aim);
    s.first_person = t["first_person"].value_or(s.first_person);
    s.fps_counter = t["fps_counter"].value_or(s.fps_counter);
    s.hdr_output = t["hdr_output"].value_or(s.hdr_output);
    s.colour_blind = std::min(t["colour_blind"].value_or(s.colour_blind), 3u);
    s.smaa = t["smaa"].value_or(s.smaa);
    s.taa = t["taa"].value_or(s.taa);
    s.fsr = t["fsr"].value_or(s.fsr);
    s.frame_generation = std::min(t["frame_generation"].value_or(s.frame_generation), fsr::kMaxGenerated);
    s.ambient_occlusion = std::min(t["ambient_occlusion"].value_or(s.ambient_occlusion), 3u);
    s.volumetric_clouds = t["volumetric_clouds"].value_or(s.volumetric_clouds);
    s.shadow_resolution = std::min(t["shadow_resolution"].value_or(s.shadow_resolution), 8192u);
    if (s.shadow_resolution) s.shadow_resolution = std::max(s.shadow_resolution, 960u);
    s.shadow_filter = std::min(t["shadow_filter"].value_or(s.shadow_filter), uint32_t(kFilterPcss));
    s.object_distance = LoadDistance(t, "draw_distance_objects");
    s.detail_distance = LoadDistance(t, "draw_distance_detail");
    s.shadow_distance = LoadDistance(t, "draw_distance_shadows");
    s.city_streaming = t["city_streaming"].value_or(s.city_streaming);
    s.item_glow = t["item_glow"].value_or(s.item_glow);
    s.depth_of_field = t["depth_of_field"].value_or(s.depth_of_field);
    s.motion_blur = t["motion_blur"].value_or(s.motion_blur);
    s.hdr_rendering = t["hdr_rendering"].value_or(s.hdr_rendering);
    s.loading_shaders = t["loading_shaders"].value_or(s.loading_shaders);
    s.mouse_sensitivity_x = LoadSensitivity(t, "mouse_sensitivity_x", s.mouse_sensitivity_x);
    s.mouse_sensitivity_y = LoadSensitivity(t, "mouse_sensitivity_y", s.mouse_sensitivity_y);
    s.aim_sensitivity_x = LoadSensitivity(t, "aim_sensitivity_x", s.aim_sensitivity_x);
    s.aim_sensitivity_y = LoadSensitivity(t, "aim_sensitivity_y", s.aim_sensitivity_y);
    s.invert_mouse_x = t["invert_mouse_x"].value_or(s.invert_mouse_x);
    s.invert_mouse_y = t["invert_mouse_y"].value_or(s.invert_mouse_y);
    s.aim_assist = t["aim_assist"].value_or(s.aim_assist);
    s.vibration_strength = std::clamp(t["vibration_strength"].value_or(s.vibration_strength), 10u, 200u);
    s.custom_foot_scheme = t["custom_foot_scheme"].value_or(s.custom_foot_scheme);
    s.custom_vehicle_scheme = t["custom_vehicle_scheme"].value_or(s.custom_vehicle_scheme);
    uint32_t last_button = uint32_t(std::size(gyro::kButtonNames) - 1);
    s.gyro.enabled = t["gyro_aiming"].value_or(s.gyro.enabled);
    s.gyro.sensitivity = std::clamp(t["gyro_sensitivity"].value_or(s.gyro.sensitivity), 0.1f, 5.0f);
    s.gyro.axis = std::min(t["gyro_axis"].value_or(s.gyro.axis), uint32_t(gyro::kWorld));
    s.gyro.button = std::min(t["gyro_button"].value_or(s.gyro.button), last_button);
    s.gyro.button_mode = std::min(t["gyro_button_mode"].value_or(s.gyro.button_mode), uint32_t(gyro::kToggle));
    s.gyro.recenter_button = std::min(t["gyro_recenter_button"].value_or(s.gyro.recenter_button), last_button);
    // the debug page's cheats stay off in a release build, whatever a debug build saved
    if (diag::kDebug) {
        s.invincible = t["invincibility"].value_or(s.invincible);
        s.infinite_ammo = t["infinite_ammo"].value_or(s.infinite_ammo);
        s.max_notoriety = t["max_police_notoriety"].value_or(s.max_notoriety);
        s.max_respect = t["max_respect"].value_or(s.max_respect);
        s.infinite_sprint = t["infinite_sprint"].value_or(s.infinite_sprint);
        s.loadout = t["loadout"].value_or(s.loadout);
        s.noclip = t["noclip"].value_or(s.noclip);
    }
    keys::Load(table);
    pad::Load(table);
}

void SaveSettings(void* table) {
    auto& t = *static_cast<toml::table*>(table);
    const Settings& s = Get();
    t.insert_or_assign("monitor", s.monitor);
    t.insert_or_assign("fov", int64_t(s.fov));
    t.insert_or_assign("first_person_fov", int64_t(s.first_person_fov));
    t.insert_or_assign("skip_intros", s.skip_intros);
    t.insert_or_assign("tutorials", s.tutorials);
    t.insert_or_assign("achievement_notification", s.achievement_notification);
    t.insert_or_assign("minimap_size", int64_t(s.minimap_size));
    t.insert_or_assign("sprint_shake", s.sprint_shake);
    t.insert_or_assign("fine_aim", s.fine_aim);
    t.insert_or_assign("first_person", s.first_person);
    t.insert_or_assign("fps_counter", s.fps_counter);
    t.insert_or_assign("hdr_output", s.hdr_output);
    t.insert_or_assign("colour_blind", int64_t(s.colour_blind));
    t.insert_or_assign("smaa", s.smaa);
    t.insert_or_assign("taa", s.taa);
    t.insert_or_assign("fsr", s.fsr);
    t.insert_or_assign("frame_generation", int64_t(s.frame_generation));
    t.insert_or_assign("ambient_occlusion", int64_t(s.ambient_occlusion));
    t.insert_or_assign("volumetric_clouds", s.volumetric_clouds);
    t.insert_or_assign("shadow_resolution", int64_t(s.shadow_resolution));
    t.insert_or_assign("shadow_filter", int64_t(s.shadow_filter));
    t.insert_or_assign("draw_distance_objects", int64_t(s.object_distance));
    t.insert_or_assign("draw_distance_detail", int64_t(s.detail_distance));
    t.insert_or_assign("draw_distance_shadows", int64_t(s.shadow_distance));
    t.insert_or_assign("city_streaming", s.city_streaming);
    t.insert_or_assign("item_glow", s.item_glow);
    t.insert_or_assign("depth_of_field", s.depth_of_field);
    t.insert_or_assign("motion_blur", s.motion_blur);
    t.insert_or_assign("hdr_rendering", s.hdr_rendering);
    t.insert_or_assign("loading_shaders", s.loading_shaders);
    t.insert_or_assign("mouse_sensitivity_x", Rounded(s.mouse_sensitivity_x));
    t.insert_or_assign("mouse_sensitivity_y", Rounded(s.mouse_sensitivity_y));
    t.insert_or_assign("aim_sensitivity_x", Rounded(s.aim_sensitivity_x));
    t.insert_or_assign("aim_sensitivity_y", Rounded(s.aim_sensitivity_y));
    t.insert_or_assign("invert_mouse_x", s.invert_mouse_x);
    t.insert_or_assign("invert_mouse_y", s.invert_mouse_y);
    t.insert_or_assign("aim_assist", s.aim_assist);
    t.insert_or_assign("vibration_strength", int64_t(s.vibration_strength));
    t.insert_or_assign("custom_foot_scheme", s.custom_foot_scheme);
    t.insert_or_assign("custom_vehicle_scheme", s.custom_vehicle_scheme);
    t.insert_or_assign("gyro_aiming", s.gyro.enabled);
    t.insert_or_assign("gyro_sensitivity", Rounded(s.gyro.sensitivity));
    t.insert_or_assign("gyro_axis", int64_t(s.gyro.axis));
    t.insert_or_assign("gyro_button", int64_t(s.gyro.button));
    t.insert_or_assign("gyro_button_mode", int64_t(s.gyro.button_mode));
    t.insert_or_assign("gyro_recenter_button", int64_t(s.gyro.recenter_button));
    t.insert_or_assign("invincibility", s.invincible);
    t.insert_or_assign("infinite_ammo", s.infinite_ammo);
    t.insert_or_assign("max_police_notoriety", s.max_notoriety);
    t.insert_or_assign("max_respect", s.max_respect);
    t.insert_or_assign("infinite_sprint", s.infinite_sprint);
    t.insert_or_assign("loadout", s.loadout);
    t.insert_or_assign("noclip", s.noclip);
    keys::Save(table);
    pad::Save(table);
}

}  // namespace sr
