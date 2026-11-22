// the F10 panel's colours, the main menu's silver and gold
#pragma once
#include <utility>

#include <imgui.h>

namespace sr {

inline constexpr ImVec4 kPanelBg{0.063f, 0.043f, 0.035f, 0.94f};
inline constexpr ImVec4 kBorder{0.808f, 0.808f, 0.808f, 0.80f};
inline constexpr ImVec4 kText{0.808f, 0.808f, 0.808f, 1.0f};
inline constexpr ImVec4 kLitText{0.0f, 0.0f, 0.0f, 1.0f};  // a label on the gold highlight, as the main menu has it
inline constexpr ImVec4 kHighlight{0.612f, 0.490f, 0.173f, 1.0f};
inline constexpr ImVec4 kHeading{0.612f, 0.490f, 0.173f, 1.0f};
inline constexpr ImVec4 kDim{0.361f, 0.353f, 0.349f, 1.0f};
inline constexpr ImVec4 kTab{0.204f, 0.165f, 0.059f, 1.0f};
inline constexpr ImVec4 kTabHovered{0.369f, 0.294f, 0.102f, 1.0f};
inline constexpr ImVec4 kButton{0.204f, 0.165f, 0.059f, 1.0f};
inline constexpr ImVec4 kButtonHovered{0.369f, 0.294f, 0.102f, 1.0f};  // darker than the highlight, so silver stays legible
inline constexpr ImVec4 kLine{0.612f, 0.490f, 0.173f, 0.35f};

inline constexpr std::pair<ImGuiCol, ImVec4> kPanelColors[] = {
    {ImGuiCol_WindowBg, kPanelBg}, {ImGuiCol_Border, kBorder}, {ImGuiCol_Text, kText},
    {ImGuiCol_Header, kHighlight}, {ImGuiCol_HeaderHovered, kHighlight}, {ImGuiCol_HeaderActive, kHighlight},
    {ImGuiCol_Button, kButton}, {ImGuiCol_ButtonHovered, kButtonHovered}, {ImGuiCol_ButtonActive, kButtonHovered},
    {ImGuiCol_FrameBg, kTab}, {ImGuiCol_FrameBgHovered, kTabHovered}, {ImGuiCol_FrameBgActive, kHighlight},
    {ImGuiCol_ScrollbarGrab, kHighlight}, {ImGuiCol_ScrollbarGrabHovered, kButtonHovered},
    {ImGuiCol_ScrollbarGrabActive, kHeading}, {ImGuiCol_Separator, kLine}, {ImGuiCol_NavHighlight, kText},
    {ImGuiCol_TextSelectedBg, kButtonHovered}, {ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0)},
};

}  // namespace sr
