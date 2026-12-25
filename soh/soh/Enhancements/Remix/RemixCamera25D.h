#pragma once

// Remix of Harkinian: the 2.5D camera, a tilted top-down view like in A Link Between Worlds.
//  - The camera follows Link from above; the right stick turns it around him.
//  - While aiming, the right stick points where to shoot (the camera stays still), the left stick walks, and the jump
//    and Y buttons raise and lower the aim. With neither, the aim looks for a target at another height by itself.

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

// 1 while the 2.5D view is the one on screen
int RemixCamera25D_IsActive(void);

// Called by Camera_Update after the game's own camera has run: replaces the main camera with the 2.5D one
void RemixCamera25D_Apply(Camera* camera);

#ifdef __cplusplus
}
#endif
