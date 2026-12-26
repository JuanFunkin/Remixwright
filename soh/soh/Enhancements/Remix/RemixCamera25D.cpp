#include "RemixCamera25D.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <libultraship/bridge/consolevariablebridge.h>

#include "soh/cvar_prefixes.h"
#include "soh/Enhancements/controls/Mouse.h"

extern "C" {
#include "z64.h"
#include "functions.h"
#include "macros.h"
#include "variables.h"
}

#include "RemixThirdPersonAim.h"

namespace {

PlayState* sPlay = nullptr;
int sLastFrame = -100; // last frame the 2.5D camera was applied
s16 sYaw = 0;          // direction the camera looks along
float sTilt = 0.0f;    // degrees the camera comes down to see what Link aims at overhead
Vec3f sAt = { 0.0f, 0.0f, 0.0f };

bool Wanted(Camera* camera) {
    PlayState* play = camera->play;
    if (!CVarGetInteger(CVAR_ENHANCEMENT("Remix25D.Enabled"), 0) || camera->thisIdx != CAM_ID_MAIN ||
        play->activeCamera != CAM_ID_MAIN || gSaveContext.gameMode != 0 || play->csCtx.state != CS_STATE_IDLE ||
        play->shootingGalleryStatus > 0 || play->roomCtx.curRoom.meshHeader == nullptr) {
        return false;
    }
    // Rooms painted as a flat picture (market, many houses) only look right from their own camera
    if (play->roomCtx.curRoom.meshHeader->base.type == 1) {
        return false;
    }
    Player* player = GET_PLAYER(play);
    if (player == nullptr || (player->stateFlags1 & PLAYER_STATE1_IN_CUTSCENE) ||
        (player->stateFlags2 & PLAYER_STATE2_CRAWLING)) {
        return false;
    }
    return true;
}

} // namespace

extern "C" int RemixCamera25D_IsActive(void) {
    return (sPlay != nullptr && CVarGetInteger(CVAR_ENHANCEMENT("Remix25D.Enabled"), 0) &&
            static_cast<int>(sPlay->state.frames) - sLastFrame >= 0 &&
            static_cast<int>(sPlay->state.frames) - sLastFrame <= 1)
               ? 1
               : 0;
}

extern "C" void RemixCamera25D_Apply(Camera* camera) {
    if (!Wanted(camera)) {
        return;
    }
    PlayState* play = camera->play;
    Player* player = GET_PLAYER(play);
    const bool resumed = sPlay != play || static_cast<int>(play->state.frames) - sLastFrame > 1 ||
                         static_cast<int>(play->state.frames) < sLastFrame;

    Vec3f target = player->actor.world.pos;
    target.y += Player_GetHeight(player) * 0.6f;

    if (resumed) {
        // Start behind Link, on the nearest eighth of a turn
        sYaw = static_cast<s16>(((player->actor.shape.rot.y + 0x1000) & 0xE000));
        sAt = target;
        sTilt = 0.0f;
    } else {
        sAt.x += (target.x - sAt.x) * 0.5f;
        sAt.y += (target.y - sAt.y) * 0.25f;
        sAt.z += (target.z - sAt.z) * 0.5f;
    }
    // A warp or a void out moves Link far in one frame: do not glide there
    if (std::fabs(target.x - sAt.x) + std::fabs(target.z - sAt.z) > 600.0f) {
        sAt = target;
    }

    // The right stick and the mouse turn the camera. While aiming they point the shot instead, and the camera turns
    // on its own to stay behind where Link aims, so every direction is in view.
    float tilt = 0.0f;
    if (RemixThirdPersonAim_IsActive()) {
        const s16 diff = static_cast<s16>(player->actor.shape.rot.y - sYaw);
        sYaw = static_cast<s16>(sYaw + static_cast<s16>(diff * 0.25f));
        // Looking up: bring the camera down so the target is on screen
        const float up = -player->actor.focus.rot.x * (180.0f / 32768.0f);
        tilt = up > 0.0f ? up * 0.9f : 0.0f;
    } else {
        s16 mouseYaw;
        s16 mousePitch;
        Mouse_GetAimDelta(&mouseYaw, &mousePitch);
        sYaw = static_cast<s16>(sYaw + mouseYaw);
        const int x = play->state.input[0].cur.right_stick_x;
        if (std::abs(x) > 15) {
            const int invert = CVarGetInteger(CVAR_SETTING("FreeLook.InvertXAxis"), 0) ? -1 : 1;
            const float speed = CVarGetFloat(CVAR_ENHANCEMENT("Remix25D.RotateSpeed"), 1.0f);
            sYaw = static_cast<s16>(sYaw - static_cast<int>(x * 11.0f * speed) * invert);
        }
    }

    sTilt += (tilt - sTilt) * 0.3f;
    const float degrees = CVarGetInteger(CVAR_ENHANCEMENT("Remix25D.Angle"), 55) - sTilt;
    const float pitch = std::max(8.0f, degrees) * (M_PI / 180.0f);
    const float dist = static_cast<float>(CVarGetInteger(CVAR_ENHANCEMENT("Remix25D.Distance"), 750));
    const float yaw = sYaw * (M_PI / 32768.0f);

    camera->at = sAt;
    camera->eye.x = sAt.x - std::sin(yaw) * std::cos(pitch) * dist;
    camera->eye.y = sAt.y + std::sin(pitch) * dist;
    camera->eye.z = sAt.z - std::cos(yaw) * std::cos(pitch) * dist;
    camera->eyeNext = camera->eye;
    // A narrow field of view from far away flattens the perspective: that is what gives the 2.5D look
    camera->fov = 34.0f;
    camera->roll = 0;

    sPlay = play;
    sLastFrame = play->state.frames;
}
