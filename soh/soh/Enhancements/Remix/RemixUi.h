#pragma once

// Remix of Harkinian: drawing pieces shared by the pause menu and the save cards, in the style of the remake.

#include <cstdint>
#include <string>

#include <imgui.h>

namespace RemixUi {

// Colors of the parchment and wood panels
constexpr ImU32 kWood = IM_COL32(48, 34, 22, 255);
constexpr ImU32 kWoodDark = IM_COL32(30, 21, 14, 250);
constexpr ImU32 kCard = IM_COL32(100, 76, 44, 255);
constexpr ImU32 kCardEdge = IM_COL32(176, 146, 90, 255);
constexpr ImU32 kGold = IM_COL32(236, 202, 118, 255);
constexpr ImU32 kCream = IM_COL32(247, 239, 214, 255);
constexpr ImU32 kDim = IM_COL32(170, 154, 122, 255);

// Textures of the game. nullptr when there is none for that id.
ImTextureID ItemIcon(int item);
ImTextureID QuestIcon(int questItem);

// The font of the Remix menus, the game's default one until it is set
void SetFont(ImFont* font);
ImFont* Font();

float TextWidth(float size, const char* text);
void Text(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const std::string& text);
void TextCentered(ImDrawList* dl, float size, ImVec2 center, ImU32 color, const std::string& text);
// Text wrapped to `width`, each line centered on x. Returns the y under the last line.
float TextWrapped(ImDrawList* dl, float size, float centerX, float y, float width, ImU32 color, const std::string& text);

void Heart(ImDrawList* dl, ImVec2 center, float radius, float fill);
// Rows of ten hearts. health and capacity are in the game's units (16 per heart).
void Hearts(ImDrawList* dl, ImVec2 pos, float radius, int health, int capacity);
// The hexagon with the six medallions around the three spiritual stones. What is missing is dark.
void Medallions(ImDrawList* dl, ImVec2 center, float radius, uint32_t questItems);
void Triforce(ImDrawList* dl, ImVec2 center, float size, ImU32 color);
// A panel with cut corners and a double edge
void Panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 fill, ImU32 edge, float thickness);

} // namespace RemixUi
