#pragma once

// Remix of Harkinian: the dungeon map and the world map drawn inside the remake style pause menu, from the game's own
// map textures and data, so that the original pause screen is not needed for them.

#include <imgui.h>

struct PlayState;

// The Map tab comes into view: choose the floor or the place where Link is
void RemixMap_Open(PlayState* play);
// Moves the selection (another floor, or another place). True if it changed.
bool RemixMap_Move(PlayState* play, int dx, int dy);
// Draws the map on the 1600 x 900 layout that starts at `origin` with pixels of size `u`
void RemixMap_Draw(PlayState* play, ImDrawList* dl, ImVec2 origin, float u);
// Whether the current scene has floor maps
bool RemixMap_InDungeon(PlayState* play);
