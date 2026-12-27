#ifndef REMIX_LINK_MODEL_H
#define REMIX_LINK_MODEL_H

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

// Call before drawing Link's skeleton. When the new model applies, the two callbacks are swapped for wrappers that
// hide the original body and remember where every limb ended up; returns non-zero in that case.
s32 RemixLinkModel_Begin(PlayState* play, OverrideLimbDrawOpa* overrideLimbDraw, PostLimbDrawOpa* postLimbDraw);

// Call right after the skeleton was drawn, only if Begin returned non-zero.
void RemixLinkModel_End(PlayState* play, s32 eyeIndex, s32 mouthIndex);

#ifdef __cplusplus
}
#endif

#endif
