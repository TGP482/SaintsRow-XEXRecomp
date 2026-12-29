// the options panel on F10
#include "common/menu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui.h>

#include "app/app.h"
#include "audio/xaudio2.h"
#include "common/gyro.h"
#include "common/keys.h"
#include "common/monitor.h"
#include "common/mouse.h"
#include "common/pad_binds.h"
#include "common/panel_colors.h"
#include "common/settings.h"
#include "common/translations.h"
#include "core/diag.h"
#include "core/input.h"
#include "d3d/fsr.h"
#include "d3d/occlusion.h"
#include "gpu/backend.h"

namespace sr {

namespace {

std::atomic<bool> g_open{false};

constexpr uint32_t kHostApplyDisplay = WM_APP + 1;  // main.cpp's kApplyDisplay

constexpr uint32_t kAnisoValues[] = {0, 2, 4, 8, 16};
const char* const kAnisoNames[] = {"OFF", "2x", "4x", "8x", "16x"};
constexpr uint32_t kMsaaValues[] = {0, 2, 4, 8};
const char* const kMsaaNames[] = {"OFF", "2x MSAA", "4x MSAA", "8x MSAA"};
constexpr uint32_t kAudioOutputs[] = {audio::kOutputAuto, audio::kOutputMono, audio::kOutputStereo,
                                      audio::kOutputSurround};
const char* const kAudioOutputNames[] = {"AUTOMATIC", "MONO", "2.0 STEREO", "5.1 SURROUND"};
constexpr uint32_t kDumpFormats[] = {0, 1};
const char* const kDumpFormatNames[] = {"PNG", "DDS"};
const char* const kColourBlindNames[] = {"OFF", "PROTANOPIA", "DEUTERANOPIA", "TRITANOPIA"};
const char* const kAmbientOcclusionNames[] = {"OFF", "SSAO", "GTAO", "RTAO"};
const char* const kShadowFilterNames[] = {"SHARP (DEFAULT)", "SOFT", "PCSS"};
const char* const kMinimapSizeNames[] = {"LARGE (DEFAULT)", "MEDIUM", "SMALL", "VERY SMALL"};
constexpr app::Renderer kRenderers[] = {app::Renderer::D3D12, app::Renderer::D3D11, app::Renderer::Vulkan};
const char* const kRendererNames[] = {"DIRECTX 12", "DIRECTX 11", "VULKAN"};
constexpr uint32_t kShadowSizes[] = {0, 960, 1024, 2048, 3072, 4096, 6144, 8192};
constexpr uint32_t kDistances[] = {1, 2, 4, 6, 8};
constexpr uint32_t kFpsCaps[] = {30, 60, 75, 90, 120, 144, 165, 240, 360, app::kFpsCapRefresh, 0};

const char* LanguageName(uint32_t language) {
    switch (language) {
        case app::kEnglish: return "ENGLISH";
        case app::kFrench: return "FRENCH";
        case app::kGerman: return "GERMAN";
        case app::kItalian: return "ITALIAN";
        case app::kSpanish: return "SPANISH";
        default: return "AUTOMATIC";
    }
}

int StepIndex(int index, int step, int count) {
    if (count <= 0) return 0;
    index = (index + step) % count;
    return index < 0 ? index + count : index;
}

int NearestIndex(const uint32_t* values, int count, uint32_t value) {
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < count; i++) {
        uint32_t d = values[i] > value ? values[i] - value : value - values[i];
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

template <size_t N>
int StepTable(const uint32_t (&values)[N], uint32_t& value, int step) {
    int i = NearestIndex(values, int(N), value);
    if (step) {
        i = StepIndex(i, step, int(N));
        value = values[i];
    }
    return i;
}

// value clamped to lo to hi, stepped by inc
int StepRange(int value, int lo, int hi, int inc, int step) {
    int count = (hi - lo) / inc + 1;
    return lo + inc * StepIndex((std::clamp(value, lo, hi) - lo) / inc, step, count);
}

const char* OnOff(bool on) { return on ? "ON" : "OFF"; }

void Flip(bool& on, int step) {
    if (step) on = StepIndex(on, step, 2) != 0;
}

enum class Kind : uint8_t { Heading, Value, Text, Bind, PadBind, Mission, Cutscene };

struct Row {
    Kind kind;
    int id;  // a bind row's action, a mission or cutscene row's index in g_missions or g_cutscenes
    const char* label;
};

enum RowId {
    kMonitor,
    kDisplayMode,
    kResolution,
    kRenderResolution,
    kFov,
    kFirstPersonFov,
    kVsync,
    kHdrOutput,
    kMaxFps,
    kFpsCounter,
    kColourBlind,
    kAmbientOcclusion,
    kVolumetricClouds,
    kAntiAliasing,
    kFrameGeneration,
    kSmaa,
    kAniso,
    kShadowResolution,
    kShadowFilter,
    kItemGlow,
    kDepthOfField,
    kMotionBlur,
    kHdrRendering,
    kShaderCompilation,
    kObjectDistance,
    kDetailDistance,
    kShadowDistance,
    kWorldCulling,
    kSkipIntros,
    kTutorials,
    kAchievementNotification,
    kMinimapSize,
    kSprintShake,
    kFineAim,
    kFirstPerson,
    kPauseOnFocusLoss,
    kLanguage,
    kAudioOutput,
    kJoinIp,
    kPlayer1,
    kTextureReplacement,
    kTextureDumping,
    kDumpFormat,
    kSensitivityX,
    kSensitivityY,
    kAimSensitivityX,
    kAimSensitivityY,
    kInvertX,
    kInvertY,
    kAimAssist,
    kVibration,
    kGyroAiming,
    kGyroSensitivity,
    kGyroAxis,
    kGyroButton,
    kGyroButtonMode,
    kGyroRecenter,
    kGyroCalibrate,
    kInvincible,
    kInfiniteAmmo,
    kMaxNotoriety,
    kMaxRespect,
    kInfiniteSprint,
    kTimeOfDay,
    kLoadout,
    kNoclip,
    kRenderer,
};

constexpr Row kSettingsRows[] = {
    {Kind::Heading, -1, "DISPLAY"},
    {Kind::Value, kMonitor, "MONITOR"},
    {Kind::Value, kDisplayMode, "DISPLAY MODE"},
    {Kind::Value, kResolution, "RESOLUTION"},
    {Kind::Value, kRenderResolution, "RENDER RESOLUTION"},
    {Kind::Value, kFov, "FIELD OF VIEW"},
    {Kind::Value, kFirstPersonFov, "FIRST PERSON FOV"},
    {Kind::Value, kVsync, "VERTICAL SYNC"},
    {Kind::Value, kHdrOutput, "HDR OUTPUT"},
    {Kind::Value, kMaxFps, "MAX FRAME RATE"},
    {Kind::Value, kFpsCounter, "FPS COUNTER"},
    {Kind::Value, kColourBlind, "COLOUR BLIND MODE"},
    {Kind::Heading, -1, "GRAPHICS"},
    {Kind::Value, kRenderer, "RENDERER"},
    {Kind::Value, kAmbientOcclusion, "AMBIENT OCCLUSION"},
    {Kind::Value, kVolumetricClouds, "VOLUMETRIC CLOUDS"},
    {Kind::Value, kAntiAliasing, "ANTI ALIASING"},
    {Kind::Value, kFrameGeneration, "FRAME GENERATION"},
    {Kind::Value, kSmaa, "SMAA"},
    {Kind::Value, kAniso, "ANISOTROPIC FILTERING"},
    {Kind::Value, kShadowResolution, "SHADOW RESOLUTION"},
    {Kind::Value, kShadowFilter, "SHADOW FILTERING"},
    {Kind::Value, kItemGlow, "ITEM GLOW"},
    {Kind::Value, kDepthOfField, "DEPTH OF FIELD"},
    {Kind::Value, kMotionBlur, "MOTION BLUR"},
    {Kind::Value, kHdrRendering, "HDR RENDERING"},
    {Kind::Value, kShaderCompilation, "SHADER COMPILATION"},
    {Kind::Heading, -1, "DRAW DISTANCE"},
    {Kind::Value, kObjectDistance, "OBJECTS"},
    {Kind::Value, kDetailDistance, "LEVEL OF DETAIL"},
    {Kind::Value, kShadowDistance, "SHADOWS"},
    {Kind::Value, kWorldCulling, "WORLD CULLING"},
    {Kind::Heading, -1, "GENERAL"},
    {Kind::Value, kSkipIntros, "SKIP INTROS"},
    {Kind::Value, kTutorials, "TUTORIALS"},
    {Kind::Value, kAchievementNotification, "ACHIEVEMENT NOTIFICATION"},
    {Kind::Value, kMinimapSize, "MINIMAP SIZE"},
    {Kind::Value, kSprintShake, "SPRINT CAMERA SHAKE"},
    {Kind::Value, kFineAim, "FINE AIM"},
    {Kind::Value, kFirstPerson, "FIRST PERSON"},
    {Kind::Value, kPauseOnFocusLoss, "PAUSE ON FOCUS LOSS"},
    {Kind::Value, kLanguage, "LANGUAGE"},
    {Kind::Value, kAudioOutput, "AUDIO OUTPUT"},
    {Kind::Text, kJoinIp, "SYSTEM LINK JOIN IP"},
    {Kind::Heading, -1, "INPUT DEVICES"},
    {Kind::Value, kPlayer1, "PLAYER 1"},
    {Kind::Heading, -1, "TEXTURES"},
    {Kind::Value, kTextureReplacement, "TEXTURE REPLACEMENT"},
    {Kind::Value, kTextureDumping, "TEXTURE DUMPING"},
    {Kind::Value, kDumpFormat, "DUMP FORMAT"},
};

// mouse, then a bind row per action
const std::vector<Row>& InputRows() {
    static const std::vector<Row> rows = [] {
        std::vector<Row> out = {{Kind::Heading, -1, "MOUSE"},
                                {Kind::Value, kSensitivityX, "HORIZONTAL SENSITIVITY"},
                                {Kind::Value, kSensitivityY, "VERTICAL SENSITIVITY"},
                                {Kind::Value, kAimSensitivityX, "AIM HORIZONTAL SENSITIVITY"},
                                {Kind::Value, kAimSensitivityY, "AIM VERTICAL SENSITIVITY"},
                                {Kind::Value, kInvertX, "INVERT X-AXIS"},
                                {Kind::Value, kInvertY, "INVERT Y-AXIS"},
                                {Kind::Heading, -1, "ON FOOT"}};
        for (int i = 0; i < keys::kActionCount; i++) {
            if (i == keys::kFirstVehicleAction) out.push_back({Kind::Heading, -1, "VEHICLE"});
            if (i == keys::kFirstGeneralAction) out.push_back({Kind::Heading, -1, "GENERAL"});
            if (i == keys::kNoclip) continue;  // on the debug page
            out.push_back({Kind::Bind, i, keys::Label(i)});
        }
        return out;
    }();
    return rows;
}

constexpr Row kControllerSettings[] = {
    {Kind::Heading, -1, "GENERAL"},
    {Kind::Value, kAimAssist, "AIM ASSIST"},
    {Kind::Value, kVibration, "VIBRATION STRENGTH"},
    {Kind::Heading, -1, "GYRO"},
    {Kind::Value, kGyroAiming, "GYRO AIMING"},
    {Kind::Value, kGyroSensitivity, "GYRO SENSITIVITY"},
    {Kind::Value, kGyroAxis, "GYRO AXIS"},
    {Kind::Value, kGyroButton, "GYRO BUTTON"},
    {Kind::Value, kGyroButtonMode, "GYRO BUTTON MODE"},
    {Kind::Value, kGyroRecenter, "RECENTER BUTTON"},
    {Kind::Value, kGyroCalibrate, "CALIBRATE GYRO"},
};

// the settings, then a bind row per action of the game's Custom control scheme
const std::vector<Row>& ControllerRows() {
    static const std::vector<Row> rows = [] {
        std::vector<Row> out(std::begin(kControllerSettings), std::end(kControllerSettings));
        out.push_back({Kind::Heading, -1, "CUSTOM SCHEME ON FOOT"});
        for (int i = 0; i < pad::ActionCount(); i++) {
            bool vehicle = pad::ActionAt(i).group == pad::kVehicle;
            if (vehicle && (i == 0 || pad::ActionAt(i - 1).group != pad::kVehicle)) {
                out.push_back({Kind::Heading, -1, "CUSTOM SCHEME VEHICLE"});
            }
            out.push_back({Kind::PadBind, i, pad::ActionAt(i).label});
        }
        return out;
    }();
    return rows;
}

const char* const kPages[] = {"RECOMP SETTINGS", "MOUSE AND KEYBOARD", "CONTROLLER", "DEBUG"};
constexpr int kSettingsPage = 0;
constexpr int kKeyboardPage = 1;
constexpr int kControllerPage = 2;
constexpr int kDebugPage = 3;  // F10 only, debug builds only

std::vector<MissionEntry> g_missions;  // the debug page's, read again each frame it is drawn
std::vector<CutsceneEntry> g_cutscenes;  // read with g_missions

const std::vector<Row>& DebugRows() {
    static std::vector<Row> rows;
    g_missions = Missions();
    g_cutscenes = Cutscenes();
    rows = {
        {Kind::Heading, -1, "CHEATS"},
        {Kind::Value, kInvincible, "INVINCIBILITY"},
        {Kind::Value, kInfiniteAmmo, "INFINITE AMMO"},
        {Kind::Value, kMaxNotoriety, "MAX POLICE NOTORIETY"},
        {Kind::Value, kMaxRespect, "MAX RESPECT"},
        {Kind::Value, kInfiniteSprint, "INFINITE SPRINT"},
        {Kind::Value, kTimeOfDay, "TIME OF DAY"},
        {Kind::Value, kLoadout, "LOADOUT"},
        {Kind::Value, kNoclip, "NOCLIP"},
        {Kind::Bind, keys::kNoclip, keys::Label(keys::kNoclip)},
        {Kind::Heading, -1, "MISSIONS"},
    };
    for (size_t i = 0; i < g_missions.size(); i++) rows.push_back({Kind::Mission, int(i), g_missions[i].label.c_str()});
    rows.push_back({Kind::Heading, -1, "CUTSCENES"});
    for (size_t i = 0; i < g_cutscenes.size(); i++) {
        rows.push_back({Kind::Cutscene, int(i), g_cutscenes[i].label.c_str()});
    }
    return rows;
}

bool DisplayRow(int id) { return id == kMonitor || id == kDisplayMode || id == kResolution; }

std::string g_display_monitor;  // the held monitor, beside the held display settings

// the monitor setting beside s: the held one beside the held display settings
std::string& MonitorSetting(const app::Settings& s) {
    if (&s == &app::Get()) return Get().monitor;
    return g_display_monitor;
}

// the setting's monitor in the list, the primary's index when it is not connected
int MonitorIndex(const std::vector<Display>& list, const std::string& monitor) {
    int primary = 0;
    for (size_t i = 0; i < list.size(); i++) {
        if (list[i].device == monitor) return int(i);
        if (list[i].primary) primary = int(i);
    }
    return primary;
}

// the monitor's modes smallest first, so Left steps down; the primary's for empty
std::vector<app::Mode> Modes(const std::string& monitor) {
    std::vector<app::Mode> out;
    std::wstring device(monitor.begin(), monitor.end());
    const wchar_t* name = device.empty() ? nullptr : device.c_str();
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(name, i, &dm); i++) {
        if (dm.dmBitsPerPel < 32 || dm.dmPelsWidth < 640) continue;
        app::Mode m{dm.dmPelsWidth, dm.dmPelsHeight};
        auto same = [&](const app::Mode& o) { return o.width == m.width && o.height == m.height; };
        if (std::none_of(out.begin(), out.end(), same)) out.push_back(m);
    }
    std::sort(out.begin(), out.end(), [](const app::Mode& a, const app::Mode& b) {
        return a.width != b.width ? a.width < b.width : a.height < b.height;
    });
    return out;
}

// the mode shown on the setting's monitor, stepped first; its desktop mode is kept as 0, which follows the desktop
app::Mode StepResolution(app::Settings& s, int step) {
    static std::map<std::string, std::vector<app::Mode>> cache;
    std::vector<Display> monitors = Displays();
    std::string device;  // the primary when the setting's monitor is not connected
    app::Mode desktop = app::Desktop();
    if (!monitors.empty()) {
        const Display& d = monitors[size_t(MonitorIndex(monitors, MonitorSetting(s)))];
        device = d.device;
        desktop = d.desktop;
    }
    auto [it, fresh] = cache.try_emplace(device);
    if (fresh) it->second = Modes(device);
    const std::vector<app::Mode>& modes = it->second;
    app::Mode m = s.width && s.height ? app::Mode{s.width, s.height} : desktop;
    int i = 0;
    for (size_t k = 0; k < modes.size(); k++) {
        if (modes[k].width == m.width && modes[k].height == m.height) i = int(k);
    }
    if (step && !modes.empty()) {
        m = modes[size_t(StepIndex(i, step, int(modes.size())))];
        bool native = m.width == desktop.width && m.height == desktop.height;
        s.width = native ? 0 : m.width;
        s.height = native ? 0 : m.height;
    }
    return m;
}

// shown five times the stored value, 0.1 to 20.0 in steps of 0.1
void StepSensitivity(float& stored, int step, char (&text)[64]) {
    int tenths = int(std::lround(stored * 50.0f));
    if (step) {
        tenths = StepRange(tenths, 1, 200, 1, step);
        stored = float(tenths) / 50.0f;
    }
    std::snprintf(text, sizeof(text), "%.1f", float(tenths) / 10.0f);
}

// Players: the game has no local multiplayer, so only player 1 picks its devices

constexpr app::Port kPlayerChoices[] = {{true, 0},  {true, 1},  {true, 2},  {true, 3}, {true, -1},
                                        {false, 0}, {false, 1}, {false, 2}, {false, 3}};

std::string PortText(const app::Port& p) {
    if (p.keyboard && p.pad >= 0) return "KEYBOARD + CONTROLLER " + std::to_string(p.pad + 1);
    if (p.keyboard) return "KEYBOARD";
    if (p.pad >= 0) return "CONTROLLER " + std::to_string(p.pad + 1);
    return "NOT CONNECTED";
}

bool SamePort(const app::Port& a, const app::Port& b) { return a.keyboard == b.keyboard && a.pad == b.pad; }

// a port's devices without those a choice takes
app::Port Without(app::Port p, const app::Port& choice) {
    if (choice.keyboard) p.keyboard = false;
    if (choice.pad >= 0 && choice.pad == p.pad) p.pad = -1;
    return p;
}

// player 1's choice takes its devices from the other ports
void SetPlayer1(app::Settings& s, const app::Port& choice) {
    s.players[0] = choice;
    for (int i = 1; i < app::kPorts; i++) s.players[i] = Without(s.players[i], choice);
}

// an unplugged controller is left out unless player 1 has it now
void StepPlayer1(app::Settings& s, int step, char (&text)[64]) {
    std::vector<app::Port> list;
    int i = 0;
    for (const app::Port& c : kPlayerChoices) {
        bool current = SamePort(c, s.players[0]);
        if (current) i = int(list.size());
        if (current || c.pad < 0 || input::PadConnected(c.pad)) list.push_back(c);
    }
    if (step) SetPlayer1(s, list[size_t(StepIndex(i, step, int(list.size())))]);
    const app::Port& now = s.players[0];
    bool unplugged = now.pad >= 0 && !input::PadConnected(now.pad);
    std::snprintf(text, sizeof(text), unplugged ? "%s (UNPLUGGED)" : "%s", PortText(now).c_str());
}

// automatic, then the languages the game ships; the game reads it at boot
void StepLanguage(app::Settings& s, int step, char (&text)[64]) {
    std::vector<uint32_t> list = {0};
    list.insert(list.end(), app::kGame.languages.begin(), app::kGame.languages.end());
    int i = 0;
    for (int k = 0; k < int(list.size()); k++) {
        if (list[size_t(k)] == s.language) i = k;
    }
    if (step) s.language = list[size_t(StepIndex(i, step, int(list.size())))];
    bool restart = app::ResolveLanguage(s.language) != app::BootLanguage();
    std::snprintf(text, sizeof(text), restart ? "%s (RESTART)" : "%s", LanguageName(s.language));
}

// the monitor shown, stepped first; another monitor starts on its own desktop mode
void StepMonitor(int step, app::Settings& s, char (&text)[64]) {
    std::vector<Display> list = Displays();
    if (list.empty()) {
        std::snprintf(text, sizeof(text), "PRIMARY");
        return;
    }
    int current = MonitorIndex(list, MonitorSetting(s));
    int i = StepIndex(current, step, int(list.size()));
    const Display& d = list[size_t(i)];
    if (step && i != current) {
        MonitorSetting(s) = d.device;
        s.width = 0;
        s.height = 0;
    }
    const char* format = d.primary ? "%d: %ux%u (PRIMARY)" : "%d: %ux%u";
    std::snprintf(text, sizeof(text), format, d.number, d.desktop.width, d.desktop.height);
}

template <size_t N>
void StepName(uint32_t& value, const char* const (&names)[N], int step, char (&text)[64]) {
    value = uint32_t(StepIndex(int(std::min<size_t>(value, N - 1)), step, int(N)));
    std::snprintf(text, sizeof(text), "%s", names[value]);
}

void StepDistance(uint32_t& value, int step, char (&text)[64]) {
    uint32_t v = kDistances[StepTable(kDistances, value, step)];
    std::snprintf(text, sizeof(text), v == 1 ? "GAME DEFAULT" : "%ux", v);
}

void StepGyroRow(int id, int step, char (&text)[64]) {
    gyro::Settings& g = Get().gyro;
    switch (id) {
        case kGyroAiming:
            Flip(g.enabled, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(g.enabled));
            break;
        case kGyroSensitivity: {
            // 0.1 to 5.0 in steps of 0.1
            int tenths = StepRange(int(std::lround(g.sensitivity * 10.0f)), 1, 50, 1, step);
            if (step) g.sensitivity = float(tenths) / 10.0f;
            std::snprintf(text, sizeof(text), "%.1f", float(tenths) / 10.0f);
            break;
        }
        case kGyroAxis: StepName(g.axis, gyro::kAxisNames, step, text); break;
        case kGyroButton: StepName(g.button, gyro::kButtonNames, step, text); break;
        case kGyroButtonMode: StepName(g.button_mode, gyro::kButtonModeNames, step, text); break;
        case kGyroRecenter: StepName(g.recenter_button, gyro::kButtonNames, step, text); break;
        case kGyroCalibrate:
            if (step) gyro::StartCalibration();
            std::snprintf(text, sizeof(text), "%s", gyro::Calibrating() ? "KEEP STILL" : "START");
            break;
    }
}

// MSAA's sample counts, then TAA and FSR
void StepAntiAliasing(app::Settings& s, int step, char (&text)[64]) {
    constexpr int kTaa = int(std::size(kMsaaValues));
    constexpr int kFsr = kTaa + 1;
    int i = NearestIndex(kMsaaValues, kTaa, s.msaa);
    if (Get().taa) i = kTaa;
    if (Get().fsr) i = kFsr;
    if (step) {
        i = StepIndex(i, step, kFsr + 1);
        Get().taa = i == kTaa;
        Get().fsr = i == kFsr;
        s.msaa = i < kTaa ? kMsaaValues[i] : 0;
    }
    if (i < kTaa) std::snprintf(text, sizeof(text), "%s", kMsaaNames[i]);
    else if (i == kTaa) std::snprintf(text, sizeof(text), "TAA");
    else std::snprintf(text, sizeof(text), "FSR3%s", fsr::StatusNote(fsr::UpscalingStatus()));
}

// AMD FSR's frames generated between each two rendered
void StepFrameGeneration(int step, char (&text)[64]) {
    constexpr const char* kNames[] = {"OFF", "2X", "3X", "4X"};
    uint32_t& frames = Get().frame_generation;
    if (step) frames = uint32_t(StepIndex(int(std::min(frames, fsr::kMaxGenerated)), step, int(std::size(kNames))));
    std::snprintf(text, sizeof(text), "%s%s", kNames[std::min(frames, fsr::kMaxGenerated)],
                  frames ? fsr::StatusNote(fsr::GenerationStatus()) : "");
}

// with FSR, its range in fives and its modes' percentages, named
constexpr uint32_t kFsrPercents[] = {33, 35, 40, 45, 50, 55, 59, 60, 65, 67, 70, 75, 80, 85, 90, 95, 100};

void StepRenderResolution(app::Settings& s, int step, char (&text)[64]) {
    uint32_t percent = s.render_percent;
    if (Get().fsr) {
        percent = kFsrPercents[StepTable(kFsrPercents, s.render_percent, step)];
        for (const fsr::ModePoint& m : fsr::kModes) {
            if (m.percent != percent) continue;
            std::snprintf(text, sizeof(text), "%u%% %s", percent, m.name);
            return;
        }
    } else if (step) {
        s.render_percent = uint32_t(StepRange(int(s.render_percent), 20, 200, 5, step));
        percent = s.render_percent;
    }
    app::Mode out = StepResolution(s, 0);
    std::snprintf(text, sizeof(text), "%u%% (%ux%u)", percent, out.width * percent / 100, out.height * percent / 100);
}

// one the PC can't start reads (NOT SUPPORTED); the next frame draws with the one picked
void StepRenderer(app::Settings& s, int step, char (&text)[64]) {
    int count = int(std::size(kRenderers));
    int i = int(std::find(std::begin(kRenderers), std::end(kRenderers), s.renderer) - std::begin(kRenderers));
    i = std::min(i, count - 1);
    if (step) {
        i = StepIndex(i, step, count);
        s.renderer = kRenderers[i];
    }
    const char* note = gpu::Supported(kRenderers[i]) ? "" : " (NOT SUPPORTED)";
    std::snprintf(text, sizeof(text), "%s%s", kRendererNames[i], note);
}

// the game's own clock, not a setting: a step moves it to the next or last whole hour
void StepTimeOfDay(int step, char (&text)[64]) {
    constexpr int kMinutesPerHour = 60;
    constexpr int kHoursPerDay = 24;
    int time = GameTime();
    if (time < 0) {
        std::snprintf(text, sizeof(text), "--:--");
        return;
    }
    if (step) {
        int hour = StepIndex(time / kMinutesPerHour, step, kHoursPerDay);
        SetGameHour(hour);
        time = hour * kMinutesPerHour;
    }
    std::snprintf(text, sizeof(text), "%02d:%02d", time / kMinutesPerHour, time % kMinutesPerHour);
}

void StepRow(int id, int step, app::Settings& s, char (&text)[64]) {
    switch (id) {
        case kMonitor:
            StepMonitor(step, s, text);
            break;
        case kDisplayMode: {
            static const char* const kModes[] = {"FULLSCREEN", "BORDERLESS", "WINDOWED"};
            int count = int(std::size(kModes));
            if (step) s.display_mode = app::DisplayMode(StepIndex(int(s.display_mode), step, count));
            std::snprintf(text, sizeof(text), "%s", kModes[std::min(int(s.display_mode), count - 1)]);
            break;
        }
        case kResolution: {
            app::Mode m = StepResolution(s, step);
            std::snprintf(text, sizeof(text), "%ux%u", m.width, m.height);
            break;
        }
        case kRenderResolution:
            StepRenderResolution(s, step, text);
            break;
        case kFov:
        case kFirstPersonFov: {
            uint32_t& fov = id == kFov ? Get().fov : Get().first_person_fov;
            if (step) fov = uint32_t(StepRange(int(fov), 45, 140, 1, step));
            std::snprintf(text, sizeof(text), fov == 75 ? "%u (DEFAULT)" : "%u", fov);
            break;
        }
        case kVsync:
            Flip(s.vsync, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(s.vsync));
            break;
        case kHdrOutput:
            if (!HdrDisplay()) {
                std::snprintf(text, sizeof(text), "NOT SUPPORTED");
                break;
            }
            Flip(Get().hdr_output, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().hdr_output));
            break;
        case kMaxFps: {
            uint32_t cap = kFpsCaps[StepTable(kFpsCaps, s.fps_cap, step)];
            if (cap == app::kFpsCapRefresh) std::snprintf(text, sizeof(text), "REFRESH RATE");
            else if (cap) std::snprintf(text, sizeof(text), "%u", cap);
            else std::snprintf(text, sizeof(text), "UNLIMITED");
            break;
        }
        case kFpsCounter:
            Flip(Get().fps_counter, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().fps_counter));
            break;
        case kColourBlind: {
            uint32_t& mode = Get().colour_blind;
            if (step) mode = uint32_t(StepIndex(int(std::min(mode, 3u)), step, 4));
            std::snprintf(text, sizeof(text), "%s", kColourBlindNames[std::min(mode, 3u)]);
            break;
        }
        case kRenderer:
            StepRenderer(s, step, text);
            break;
        case kAmbientOcclusion:
            StepName(Get().ambient_occlusion, kAmbientOcclusionNames, step, text);
            if (Get().ambient_occlusion == gpu::kAoRtao && !RayTracing()) {
                std::snprintf(text, sizeof(text), "RTAO (NOT SUPPORTED)");
            }
            break;
        case kVolumetricClouds:
            Flip(Get().volumetric_clouds, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().volumetric_clouds));
            break;
        case kShadowResolution: {
            uint32_t size = kShadowSizes[StepTable(kShadowSizes, Get().shadow_resolution, step)];
            if (size) std::snprintf(text, sizeof(text), size == 960 ? "%ux%u (DEFAULT)" : "%ux%u", size, size);
            else std::snprintf(text, sizeof(text), "OFF");
            break;
        }
        case kShadowFilter:
            StepName(Get().shadow_filter, kShadowFilterNames, step, text);
            break;
        case kObjectDistance:
            StepDistance(Get().object_distance, step, text);
            break;
        case kDetailDistance:
            StepDistance(Get().detail_distance, step, text);
            break;
        case kShadowDistance:
            StepDistance(Get().shadow_distance, step, text);
            break;
        case kWorldCulling:
            Flip(Get().city_streaming, step);
            std::snprintf(text, sizeof(text), "%s", Get().city_streaming ? "STREAMING" : "CHUNKS (DEFAULT)");
            break;
        case kItemGlow:
            Flip(Get().item_glow, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().item_glow));
            break;
        case kDepthOfField:
            Flip(Get().depth_of_field, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().depth_of_field));
            break;
        case kMotionBlur:
            Flip(Get().motion_blur, step);
            std::snprintf(text, sizeof(text), "%s", Get().motion_blur ? "ON" : "OFF (DEFAULT)");
            break;
        case kHdrRendering:
            Flip(Get().hdr_rendering, step);
            std::snprintf(text, sizeof(text), "%s", Get().hdr_rendering ? "ON" : "OFF (DEFAULT)");
            break;
        case kShaderCompilation:
            Flip(Get().loading_shaders, step);
            std::snprintf(text, sizeof(text), "%s", Get().loading_shaders ? "LOADING SCREENS" : "ASYNC");
            break;
        case kAntiAliasing:
            StepAntiAliasing(s, step, text);
            break;
        case kFrameGeneration:
            StepFrameGeneration(step, text);
            break;
        case kSmaa:
            Flip(Get().smaa, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().smaa));
            break;
        case kAniso:
            std::snprintf(text, sizeof(text), "%s", kAnisoNames[StepTable(kAnisoValues, s.aniso, step)]);
            break;
        case kSkipIntros:
            Flip(Get().skip_intros, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().skip_intros));
            break;
        case kTutorials:
            Flip(Get().tutorials, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().tutorials));
            break;
        case kAchievementNotification:
            Flip(Get().achievement_notification, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().achievement_notification));
            break;
        case kMinimapSize:
            StepName(Get().minimap_size, kMinimapSizeNames, step, text);
            break;
        case kSprintShake:
            Flip(Get().sprint_shake, step);
            std::snprintf(text, sizeof(text), "%s", Get().sprint_shake ? "ON" : "OFF (DEFAULT)");
            break;
        case kFineAim:
            Flip(Get().fine_aim, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().fine_aim));
            break;
        case kFirstPerson:
            Flip(Get().first_person, step);
            std::snprintf(text, sizeof(text), "%s", Get().first_person ? "ON" : "OFF (DEFAULT)");
            break;
        case kPauseOnFocusLoss:
            Flip(s.pause_on_focus_loss, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(s.pause_on_focus_loss));
            break;
        case kLanguage:
            StepLanguage(s, step, text);
            break;
        case kAudioOutput: {
            int i = StepTable(kAudioOutputs, s.audio_output, step);
            if (step && &s == &app::Get()) audio::SetOutputMode(s.audio_output);
            std::snprintf(text, sizeof(text), "%s", kAudioOutputNames[i]);
            break;
        }
        case kPlayer1:
            StepPlayer1(s, step, text);
            break;
        case kTextureReplacement:
            Flip(s.custom_textures, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(s.custom_textures));
            break;
        case kTextureDumping:
            Flip(s.dump_textures, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(s.dump_textures));
            break;
        case kDumpFormat: {
            int i = StepTable(kDumpFormats, s.texture_dump_format, step);
            std::snprintf(text, sizeof(text), "%s", kDumpFormatNames[i]);
            break;
        }
        case kSensitivityX:
            StepSensitivity(Get().mouse_sensitivity_x, step, text);
            break;
        case kSensitivityY:
            StepSensitivity(Get().mouse_sensitivity_y, step, text);
            break;
        case kAimSensitivityX:
            StepSensitivity(Get().aim_sensitivity_x, step, text);
            break;
        case kAimSensitivityY:
            StepSensitivity(Get().aim_sensitivity_y, step, text);
            break;
        case kInvertX:
            Flip(Get().invert_mouse_x, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().invert_mouse_x));
            break;
        case kInvertY:
            Flip(Get().invert_mouse_y, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().invert_mouse_y));
            break;
        case kAimAssist:
            Flip(Get().aim_assist, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().aim_assist));
            break;
        case kVibration: {
            uint32_t& v = Get().vibration_strength;
            if (step) v = uint32_t(StepRange(int(v), 10, 200, 10, step));
            std::snprintf(text, sizeof(text), v == 100 ? "%u%% (DEFAULT)" : "%u%%", v);
            break;
        }
        case kGyroAiming:
        case kGyroSensitivity:
        case kGyroAxis:
        case kGyroButton:
        case kGyroButtonMode:
        case kGyroRecenter:
        case kGyroCalibrate:
            StepGyroRow(id, step, text);
            break;
        case kInvincible:
            Flip(Get().invincible, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().invincible));
            break;
        case kInfiniteAmmo:
            Flip(Get().infinite_ammo, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().infinite_ammo));
            break;
        case kMaxNotoriety:
            Flip(Get().max_notoriety, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().max_notoriety));
            break;
        case kMaxRespect:
            Flip(Get().max_respect, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().max_respect));
            break;
        case kInfiniteSprint:
            Flip(Get().infinite_sprint, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().infinite_sprint));
            break;
        case kTimeOfDay:
            StepTimeOfDay(step, text);
            break;
        case kLoadout:
            Flip(Get().loadout, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().loadout));
            break;
        case kNoclip:
            Flip(Get().noclip, step);
            std::snprintf(text, sizeof(text), "%s", OnOff(Get().noclip));
            break;
    }
}

void Changed(bool display) {
    if (display) app::ApplyDisplay();
    app::Save();
}

// on a copy of the settings a step is only shown, not saved
std::string RowText(int id, int step, app::Settings& s = app::Get()) {
    char text[64] = "";
    StepRow(id, step, s, text);
    if (step && &s == &app::Get()) Changed(DisplayRow(id));
    return text;
}

void RestoreDefaults(int page) {
    const Settings defaults;
    if (page == kKeyboardPage) {
        Get().mouse_sensitivity_x = defaults.mouse_sensitivity_x;
        Get().mouse_sensitivity_y = defaults.mouse_sensitivity_y;
        Get().aim_sensitivity_x = defaults.aim_sensitivity_x;
        Get().aim_sensitivity_y = defaults.aim_sensitivity_y;
        Get().invert_mouse_x = defaults.invert_mouse_x;
        Get().invert_mouse_y = defaults.invert_mouse_y;
        keys::ResetBinds();
        Changed(false);
        return;
    }
    if (page == kDebugPage) {
        Get().invincible = defaults.invincible;
        Get().infinite_ammo = defaults.infinite_ammo;
        Get().max_notoriety = defaults.max_notoriety;
        Get().max_respect = defaults.max_respect;
        Get().infinite_sprint = defaults.infinite_sprint;
        Get().loadout = defaults.loadout;
        Get().noclip = defaults.noclip;
        Changed(false);
        return;
    }
    if (page == kControllerPage) {
        Get().aim_assist = defaults.aim_assist;
        Get().vibration_strength = defaults.vibration_strength;
        Get().gyro = defaults.gyro;
        pad::ResetBinds();
        Changed(false);
        return;
    }
    const app::Settings def;
    app::Settings& s = app::Get();
    Get().monitor.clear();
    s.display_mode = def.display_mode;
    s.width = def.width;
    s.height = def.height;
    s.render_percent = def.render_percent;
    Get().fov = Settings{}.fov;
    Get().first_person_fov = Settings{}.first_person_fov;
    s.vsync = def.vsync;
    Get().hdr_output = Settings{}.hdr_output;
    Get().colour_blind = Settings{}.colour_blind;
    Get().smaa = Settings{}.smaa;
    Get().taa = Settings{}.taa;
    Get().fsr = Settings{}.fsr;
    Get().frame_generation = Settings{}.frame_generation;
    s.renderer = def.renderer;
    Get().ambient_occlusion = Settings{}.ambient_occlusion;
    Get().volumetric_clouds = Settings{}.volumetric_clouds;
    Get().shadow_resolution = Settings{}.shadow_resolution;
    Get().shadow_filter = Settings{}.shadow_filter;
    Get().object_distance = Settings{}.object_distance;
    Get().detail_distance = Settings{}.detail_distance;
    Get().shadow_distance = Settings{}.shadow_distance;
    Get().city_streaming = Settings{}.city_streaming;
    Get().item_glow = Settings{}.item_glow;
    Get().depth_of_field = Settings{}.depth_of_field;
    Get().motion_blur = Settings{}.motion_blur;
    Get().hdr_rendering = Settings{}.hdr_rendering;
    Get().loading_shaders = Settings{}.loading_shaders;
    s.fps_cap = def.fps_cap;
    Get().fps_counter = Settings{}.fps_counter;
    s.msaa = def.msaa;
    s.aniso = def.aniso;
    Get().skip_intros = Settings{}.skip_intros;
    Get().tutorials = Settings{}.tutorials;
    Get().achievement_notification = Settings{}.achievement_notification;
    Get().minimap_size = Settings{}.minimap_size;
    Get().sprint_shake = Settings{}.sprint_shake;
    Get().fine_aim = Settings{}.fine_aim;
    Get().first_person = Settings{}.first_person;
    s.pause_on_focus_loss = def.pause_on_focus_loss;
    s.language = def.language;
    s.audio_output = def.audio_output;
    audio::SetOutputMode(s.audio_output);
    std::copy(std::begin(def.players), std::end(def.players), s.players);
    s.custom_textures = def.custom_textures;
    s.dump_textures = def.dump_textures;
    s.texture_dump_format = def.texture_dump_format;
    Changed(true);
}

// Panel

void Section(const char* title) {
    float em = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, em * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, kHeading);
    ImGui::TextUnformatted(Translate(title).c_str());
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, em * 0.2f));
}

constexpr float kValueEms = 12.0f;  // the value column's width

// label left, arrows and value right, the row is the only nav stop; a focused row's text is black on the gold
int OptionRow(const char* label, const char* english_value) {
    const ImGuiStyle& style = ImGui::GetStyle();
    std::string value = Translate(english_value);
    float em = ImGui::GetFontSize();
    float row_w = ImGui::GetContentRegionAvail().x;
    float row_h = ImGui::GetFrameHeight();
    float value_w = em * kValueEms;
    float block_w = row_h * 2 + value_w + style.ItemSpacing.x * 2;
    float row_x = ImGui::GetCursorPosX();
    float row_y = ImGui::GetCursorPosY();
    ImGui::PushID(label);
    int step = 0;
    ImGui::Selectable("##row", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(row_w, row_h));
    bool lit = ImGui::IsItemFocused();
    if (lit) {
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                  ImGui::GetColorU32(ImGuiCol_Header));
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) step = 1;
    }
    ImU32 text_colour = ImGui::GetColorU32(lit ? kLitText : kText);
    ImGui::SetCursorPos(ImVec2(row_x + style.ItemInnerSpacing.x, row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, text_colour);
    ImGui::TextUnformatted(Translate(label).c_str());
    ImGui::PopStyleColor();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_ButtonRepeat, true);  // held arrows keep stepping
    float block_x = row_x + row_w - block_w;
    ImGui::SetCursorPos(ImVec2(block_x, row_y));
    if (ImGui::ArrowButton("##dec", ImGuiDir_Left)) step = -1;
    float value_x = block_x + row_h + style.ItemSpacing.x;
    float pad = (value_w - ImGui::CalcTextSize(value.c_str()).x) * 0.5f;
    ImGui::SetCursorPos(ImVec2(value_x + std::max(pad, 0.0f), row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, text_colour);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
    ImGui::SetCursorPos(ImVec2(value_x + value_w + style.ItemSpacing.x, row_y));
    if (ImGui::ArrowButton("##inc", ImGuiDir_Right)) step = 1;
    ImGui::PopItemFlag();
    ImGui::PopID();
    // an item, not a cursor move, so the child window grows to the row
    ImGui::SetCursorPos(ImVec2(row_x, row_y));
    ImGui::Dummy(ImVec2(row_w, row_h));
    return step;
}

std::span<const Row> PageRows(int page) {
    if (page == kSettingsPage) return kSettingsRows;
    if (page == kKeyboardPage) return InputRows();
    if (page == kControllerPage) return ControllerRows();
    if (page == kDebugPage) return DebugRows();
    return {};
}

int g_page = kSettingsPage;

// the bind row being set, -1 when idle; the keys that started it must be released before a press binds
std::atomic<int> g_capture{-1};
int g_capture_slot = 0;  // its box: 0 the key, 1 the alternate
bool g_capture_pad = false;  // a controller button's row, which takes a button instead
bool g_capture_armed = false;
int g_capture_done = 0;  // frame of the last bind, so the key that bound starts no other
int g_hovered_box = -1;  // a box holding a key under the mouse or focused, this frame

bool CaptureSettled() { return g_capture < 0 && ImGui::GetFrameCount() > g_capture_done + 1; }

std::string KeyText(uint8_t vk) {
    std::string name = keys::KeyLabel(vk);
    for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
    return name;
}

// the action's key and its alternate as their boxes show them, the alternate blank when there is none
std::array<std::string, 2> KeyBoxes(int action) {
    std::string first = KeyText(keys::Key(action, 0));
    return {first.empty() ? "UNBOUND" : first, KeyText(keys::Key(action, 1))};
}

constexpr float kKeyBoxEms = 10.0f;  // a key box's width, two to a row

// label left, the key and its alternate (count 2) in boxes ending where the other rows' values do; Enter or a click on
// a box returns it, a right click or Delete on it sets cleared
int BindRow(const char* label, const std::array<std::string, 2>& keys, int count, int capturing, int& cleared,
            const char* prompt) {
    const ImGuiStyle& style = ImGui::GetStyle();
    float em = ImGui::GetFontSize();
    float row_w = ImGui::GetContentRegionAvail().x;
    float row_h = ImGui::GetFrameHeight();
    float row_x = ImGui::GetCursorPosX();
    float row_y = ImGui::GetCursorPosY();
    float value_end = row_x + row_w - row_h - style.ItemSpacing.x;  // left of OptionRow's right arrow
    float box_w = em * kKeyBoxEms;
    int pressed = -1;
    ImGui::PushID(label);
    ImGui::SetCursorPos(ImVec2(row_x + style.ItemInnerSpacing.x, row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(Translate(label).c_str());
    for (int i = 0; i < count; i++) {
        float x = value_end - float(count - i) * box_w - float(count - 1 - i) * style.ItemSpacing.x;
        ImGui::SetCursorPos(ImVec2(x, row_y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##key", ImVec2(box_w, row_h))) pressed = i;
        bool focused = ImGui::IsItemFocused();
        bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (focused && ImGui::IsKeyPressed(ImGuiKey_Delete, false)))
            cleared = i;
        if ((hovered || focused) && !keys[i].empty() && keys[i] != "UNBOUND") g_hovered_box = i;
        bool lit = capturing == i || focused || hovered;
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                  ImGui::GetColorU32(lit ? ImGuiCol_Header : ImGuiCol_FrameBg));
        std::string text = Translate(capturing == i ? prompt : keys[i].c_str());
        const char* value = text.c_str();
        float pad = (box_w - ImGui::CalcTextSize(value).x) * 0.5f;
        ImGui::SetCursorPos(ImVec2(x + std::max(pad, 0.0f), row_y));
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, lit ? kLitText : kText);
        ImGui::TextUnformatted(value);
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::PopID();
    ImGui::SetCursorPos(ImVec2(row_x, row_y));
    ImGui::Dummy(ImVec2(row_w, row_h));
    return pressed;
}

// Escape cancels, any other bindable key, mouse button or wheel notch binds; notches scrolling the panel reach no
// bind and not the game
void PollCapture() {
    int notches = TakeWheel();
    int action = g_capture;
    if (action < 0) return;
    uint8_t vk = keys::PressedKey();
    if (notches) vk = notches > 0 ? keys::kWheelUp : keys::kWheelDown;
    if (!g_capture_armed) {
        g_capture_armed = vk == 0;
        return;
    }
    if (!vk) return;
    if (vk != VK_ESCAPE) {
        keys::Bind(action, vk, g_capture_slot);
        app::Save();
    }
    g_capture = -1;
    g_capture_done = ImGui::GetFrameCount();
}

void DrawBind(const Row& r) {
    int cleared = -1;
    ImGui::PushID(r.id);  // labels repeat across the sections
    int capturing = g_capture == r.id && !g_capture_pad ? g_capture_slot : -1;
    int box = BindRow(r.label, KeyBoxes(r.id), 2, capturing, cleared, "PRESS A KEY");
    ImGui::PopID();
    // a Delete that answered a capture is no clear
    if (!CaptureSettled()) return;
    if (box >= 0) {
        g_capture_slot = box;
        g_capture_armed = false;
        g_capture_pad = false;
        g_capture = r.id;
    } else if (cleared >= 0) {
        keys::Bind(r.id, 0, cleared);
        app::Save();
    }
}

// one box; a button moves between actions, so none is cleared
void DrawPadBind(const Row& r) {
    int cleared = -1;
    int hovered = g_hovered_box;
    std::array<std::string, 2> boxes = {pad::ButtonName(pad::Bound(r.id)), ""};
    int capturing = g_capture == r.id && g_capture_pad ? 0 : -1;
    ImGui::PushID(keys::kActionCount + r.id);  // apart from the key rows' ids
    int box = BindRow(r.label, boxes, 1, capturing, cleared, "PRESS A BUTTON");
    ImGui::PopID();
    g_hovered_box = hovered;
    if (box < 0 || !CaptureSettled()) return;
    g_capture_slot = 0;
    g_capture_armed = false;
    g_capture_pad = true;
    g_capture = r.id;
}

// on F10 the monitor, display mode and resolution wait for Apply, as Windows' display settings do; closing drops them
bool g_display_held = false;
app::Settings g_display;

void HoldDisplay(int id, int step) {
    const app::Settings& s = app::Get();
    if (!g_display_held) {
        g_display_monitor = Get().monitor;
        g_display.display_mode = s.display_mode;
        g_display.width = s.width;
        g_display.height = s.height;
    }
    RowText(id, step, g_display);
    g_display_held = g_display_monitor != Get().monitor || g_display.display_mode != s.display_mode ||
                     g_display.width != s.width || g_display.height != s.height;
}

void Apply() {
    app::Settings& s = app::Get();
    Get().monitor = g_display_monitor;
    s.display_mode = g_display.display_mode;
    s.width = g_display.width;
    s.height = g_display.height;
    g_display_held = false;
    Changed(true);
}

// typed where the arrows and value sit, saved as each key changes it
void JoinRow(const Row& r) {
    static char join[64] = {};
    static std::string shown;
    if (shown != app::Get().join_ip) {
        shown = app::Get().join_ip;
        std::snprintf(join, sizeof(join), "%s", shown.c_str());
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    float row_w = ImGui::GetContentRegionAvail().x;
    float row_h = ImGui::GetFrameHeight();
    float block_w = row_h * 2 + ImGui::GetFontSize() * kValueEms + style.ItemSpacing.x * 2;
    float row_x = ImGui::GetCursorPosX();
    float row_y = ImGui::GetCursorPosY();
    ImGui::PushID(r.label);
    ImGui::SetCursorPos(ImVec2(row_x + style.ItemInnerSpacing.x, row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(kText));
    ImGui::TextUnformatted(Translate(r.label).c_str());
    ImGui::PopStyleColor();
    ImGui::SetCursorPos(ImVec2(row_x + row_w - block_w, row_y));
    ImGui::SetNextItemWidth(block_w);
    if (ImGui::InputText("##text", join, sizeof(join))) {
        app::Get().join_ip = join;
        shown = join;
        Changed(false);
    }
    ImGui::PopID();
    ImGui::SetCursorPos(ImVec2(row_x, row_y));
    ImGui::Dummy(ImVec2(row_w, row_h));
}

// label left, the row is the nav stop; true for Enter or a click
bool ActionRow(const Row& r, bool enabled) {
    float row_w = ImGui::GetContentRegionAvail().x;
    float row_h = ImGui::GetFrameHeight();
    float row_x = ImGui::GetCursorPosX();
    float row_y = ImGui::GetCursorPosY();
    ImGui::PushID(r.label);
    ImGui::BeginDisabled(!enabled);
    bool start = ImGui::Selectable("##row", false, 0, ImVec2(row_w, row_h));
    bool lit = ImGui::IsItemFocused();
    if (lit) {
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                  ImGui::GetColorU32(ImGuiCol_Header));
    }
    ImGui::SetCursorPos(ImVec2(row_x + ImGui::GetStyle().ItemInnerSpacing.x, row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(lit ? kLitText : kText));
    ImGui::TextUnformatted(r.label);
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::SetCursorPos(ImVec2(row_x, row_y));
    ImGui::Dummy(ImVec2(row_w, row_h));
    return start;
}

void DrawRows(int page) {
    for (const Row& r : PageRows(page)) {
        if (r.kind == Kind::Heading) {
            Section(r.label);
            continue;
        }
        if (r.kind == Kind::Text) {
            JoinRow(r);
            continue;
        }
        if (r.kind == Kind::Bind) {
            DrawBind(r);
            continue;
        }
        if (r.kind == Kind::PadBind) {
            DrawPadBind(r);
            continue;
        }
        if (r.kind == Kind::Mission) {
            if (!ActionRow(r, CanStartMission())) continue;
            StartMission(g_missions[size_t(r.id)].hash);
            ToggleMenu();
            continue;
        }
        if (r.kind == Kind::Cutscene) {
            if (!ActionRow(r, CanPlayCutscene())) continue;
            PlayCutscene(g_cutscenes[size_t(r.id)].record);
            ToggleMenu();
            continue;
        }
        bool held = g_display_held && DisplayRow(r.id);
        bool unsupported = r.id == kHdrOutput && !HdrDisplay();
        ImGui::BeginDisabled(unsupported);
        int step = OptionRow(r.label, RowText(r.id, 0, held ? g_display : app::Get()).c_str());
        ImGui::EndDisabled();
        if (step && DisplayRow(r.id)) HoldDisplay(r.id, step);
        else if (step) RowText(r.id, step);
    }
}

// one tab a page, as wide as they share the line; LB / RB step them as the game's menus do
void DrawTabs() {
    int count = int(std::size(kPages)) - (diag::kDebug ? 0 : 1);
    int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) - ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false);
    bool set = step != 0 && CaptureSettled();
    if (set) g_page = StepIndex(g_page, step, count);
    ImGui::PushStyleColor(ImGuiCol_Tab, kTab);
    ImGui::PushStyleColor(ImGuiCol_TabHovered, kTabHovered);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, kHighlight);
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, kHeading);
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0.0f);
    if (ImGui::BeginTabBar("##pages")) {
        float gaps = ImGui::GetStyle().ItemInnerSpacing.x * float(count - 1);
        float w = (ImGui::GetContentRegionAvail().x - gaps) / float(count);
        for (int i = 0; i < count; i++) {
            ImGui::SetNextItemWidth(w);
            ImGui::PushStyleColor(ImGuiCol_Text, i == g_page ? kLitText : kText);
            std::string tab = Translate(kPages[i]) + "###" + kPages[i];
            ImGuiTabItemFlags flags = set && i == g_page ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(tab.c_str(), nullptr, flags)) {
                if (!set && i != g_page) {
                    g_page = i;
                    g_capture = -1;
                }
                ImGui::EndTabItem();
            }
            ImGui::PopStyleColor();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
}

void DrawFooter() {
    float em = ImGui::GetFontSize();
    ImGui::Separator();
    const char* hint = "Up and Down select, Left and Right change, Escape closes";
    if (g_capture >= 0 && g_capture_pad) hint = "Press a controller button to bind, Escape or Back cancels";
    else if (g_capture >= 0) hint = "Press a key or mouse button to bind, Escape cancels";
    else if (g_page != kSettingsPage && g_hovered_box >= 0) hint = "Right click or Delete clears the key";
    else if (g_page == kDebugPage) hint = "Enter or a click plays it in game, a mission only outside a mission";
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted(Translate(hint).c_str());
    ImGui::PopStyleColor();
    float bw = em * 8;
    float buttons_pad = ImGui::GetContentRegionAvail().x - bw * 3 - ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(buttons_pad, 0.0f));
    if (ImGui::Button(Translate("Back").c_str(), ImVec2(bw, 0))) ToggleMenu();
    ImGui::SameLine();
    if (ImGui::Button(Translate("Defaults").c_str(), ImVec2(bw, 0))) {
        g_capture = -1;
        if (g_page == kSettingsPage) g_display_held = false;
        RestoreDefaults(g_page);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!g_display_held);
    if (ImGui::Button(Translate("Apply").c_str(), ImVec2(bw, 0))) Apply();
    ImGui::EndDisabled();
}

void DrawPanel() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(em * 50, em * 32), ImGuiCond_Always);
    for (const auto& [col, color] : kPanelColors) ImGui::PushStyleColor(col, color);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.6f, em * 1.2f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar;
    if (ImGui::Begin("##settings", nullptr, kFlags)) {
        std::string title = Translate("SETTINGS");
        float title_pad = (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(title.c_str()).x) * 0.5f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(title_pad, 0.0f));
        ImGui::TextUnformatted(title.c_str());
        DrawTabs();
        float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() + em;
        ImGui::BeginChild("##rows", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
        g_hovered_box = -1;
        DrawRows(g_page);
        ImGui::EndChild();
        DrawFooter();
    }
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(int(std::size(kPanelColors)));
}

}  // namespace

int options::PageCount() { return kDebugPage; }

const char* options::PageTitle(int page) { return kPages[page]; }

std::vector<options::Row> options::Rows(int page) {
    std::vector<options::Row> out;
    for (const auto& r : PageRows(page)) {
        if (r.kind == Kind::Text) continue;  // nothing to type with in the game's menus
        options::Row::Kind kind = options::Row::Value;
        if (r.kind == Kind::Heading) kind = options::Row::Heading;
        if (r.kind == Kind::Bind) kind = options::Row::Bind;
        if (r.kind == Kind::PadBind) kind = options::Row::PadBind;
        out.push_back({kind, r.id, r.label});
    }
    return out;
}

std::string options::Value(const options::Row& row) {
    if (row.kind == options::Row::Heading) return {};
    if (row.kind == options::Row::Value) return RowText(row.id, 0);
    if (row.kind == options::Row::PadBind) return pad::ButtonName(pad::Bound(row.id));
    std::array<std::string, 2> keys = KeyBoxes(row.id);
    return keys[1].empty() ? keys[0] : keys[0] + " / " + keys[1];
}

void options::Step(const options::Row& row, int step) {
    if (row.kind == options::Row::Value) RowText(row.id, step);
}

void options::Reset(int page) { RestoreDefaults(page); }

bool MenuOpen() { return g_open.load(std::memory_order_relaxed); }

void ToggleMenu() {
    std::lock_guard lock(app::UiLock());
    g_open = !g_open;
    g_capture = -1;
    g_display_held = false;
}

void DrawUi(double) {
    ImGuiIO& io = ImGui::GetIO();
    if (MenuOpen()) io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.KeyRepeatRate = 0.1f;  // held arrows step ten times a second, ImGui's twenty is too fast for settings
    io.FontGlobalScale = std::max(1.0f, io.DisplaySize.y / 720.0f);
    if (MenuOpen()) {
        PollCapture();
        DrawPanel();
    }
}

// F10 opens and closes the panel, Escape closes it unless it cancels a bind
bool MenuMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    // onto the MONITOR setting's monitor first, the host then sizes the window on the monitor it is on
    if (msg == WM_CREATE) {
        UpdateSplashMonitor();
        UpdateWindowMonitor(hwnd);
        return false;
    }
    if (msg == kHostApplyDisplay) {
        UpdateWindowMonitor(hwnd);
        return false;
    }
    // a lone Alt or F10 would open the window menu and stall the window thread
    if (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_KEYMENU) {
        *result = 0;
        return true;
    }
    bool repeat = lp & (1 << 30);  // held down before this message
    bool key_down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !repeat;
    bool closes = wp == VK_ESCAPE && MenuOpen() && g_capture < 0;
    if (!key_down || (wp != VK_F10 && !closes)) return false;
    ToggleMenu();
    *result = 0;
    return true;
}

}  // namespace sr
