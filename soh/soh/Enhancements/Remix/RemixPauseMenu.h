#pragma once

// Remix of Harkinian: the pause menu in the style of the remake, with the tabs Collection, Equipment, Inventory, Map
// and System. START opens it instead of the original pause screen and the game stays frozen while it is open. The
// original screen is still there for the dungeon and world maps (Map tab), and for everything when the option is off.

#ifdef __cplusplus
extern "C" {
#endif

struct PlayState;

// Opens the menu. 0 when the option is off, so the original pause screen should open.
int RemixPauseMenu_TryOpen(struct PlayState* play);
// 1 once after the player asked for the original map screen
int RemixPauseMenu_TakeClassicMap(void);
// Input for this frame. Returns 1 while the game must stay frozen.
int RemixPauseMenu_Update(struct PlayState* play);
int RemixPauseMenu_IsOpen(void);

#ifdef __cplusplus
}

void RemixPauseMenu_Draw();
#endif
