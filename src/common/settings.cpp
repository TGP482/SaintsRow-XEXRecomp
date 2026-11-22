#include "common/settings.h"

#include <algorithm>
#include <cmath>

#include <toml++/toml.hpp>

#include "common/keys.h"

namespace sr {

namespace {

constexpr float kMinSensitivity = 0.02f;
constexpr float kMaxSensitivity = 4.0f;

float LoadSensitivity(const toml::table& t, const char* key, float value) {
    return std::clamp(t[key].value_or(value), kMinSensitivity, kMaxSensitivity);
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
    s.skip_intros = t["skip_intros"].value_or(s.skip_intros);
    s.fps_counter = t["fps_counter"].value_or(s.fps_counter);
    s.hdr_output = t["hdr_output"].value_or(s.hdr_output);
    s.colour_blind = std::min(t["colour_blind"].value_or(s.colour_blind), 3u);
    s.smaa = t["smaa"].value_or(s.smaa);
    s.mouse_sensitivity_x = LoadSensitivity(t, "mouse_sensitivity_x", s.mouse_sensitivity_x);
    s.mouse_sensitivity_y = LoadSensitivity(t, "mouse_sensitivity_y", s.mouse_sensitivity_y);
    s.invert_mouse_x = t["invert_mouse_x"].value_or(s.invert_mouse_x);
    s.invert_mouse_y = t["invert_mouse_y"].value_or(s.invert_mouse_y);
    keys::Load(table);
}

void SaveSettings(void* table) {
    auto& t = *static_cast<toml::table*>(table);
    const Settings& s = Get();
    t.insert_or_assign("monitor", s.monitor);
    t.insert_or_assign("skip_intros", s.skip_intros);
    t.insert_or_assign("fps_counter", s.fps_counter);
    t.insert_or_assign("hdr_output", s.hdr_output);
    t.insert_or_assign("colour_blind", int64_t(s.colour_blind));
    t.insert_or_assign("smaa", s.smaa);
    t.insert_or_assign("mouse_sensitivity_x", Rounded(s.mouse_sensitivity_x));
    t.insert_or_assign("mouse_sensitivity_y", Rounded(s.mouse_sensitivity_y));
    t.insert_or_assign("invert_mouse_x", s.invert_mouse_x);
    t.insert_or_assign("invert_mouse_y", s.invert_mouse_y);
    keys::Save(table);
}

}  // namespace sr
