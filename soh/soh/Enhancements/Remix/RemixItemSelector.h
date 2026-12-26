#pragma once

// Remix of Harkinian: the item box and its selector, in the style of the remake.
//  - There is one item box. The button that uses it is written under it.
//  - L opens a row of square slots with the items Link has and freezes the game; A puts the chosen one in the box.
//    Up and down switch to the masks page, Y changes the order.
//  - The C buttons do nothing. The D-pad is fixed: Up = mask, Left = ocarina, Right = Navi, Down = boots.

#ifdef __cplusplus
extern "C" {
#endif

struct PlayState;

// Called every game frame from Play_Update. Returns 1 while the selector is open: the game must not advance then.
int RemixItemSelector_Update(struct PlayState* play);

// 1 while the selector is open
int RemixItemSelector_IsOpen(void);

// Puts the item of an inventory slot in the box. The pause menu uses it too.
void RemixItemSelector_PutInBox(struct PlayState* play, int item, int slot);

#ifdef __cplusplus
}

// Drawn from the same GUI window as the ocarina HUD
void RemixItemSelector_Draw();
#endif
