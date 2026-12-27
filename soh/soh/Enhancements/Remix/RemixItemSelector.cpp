#include "RemixItemSelector.h"
#include "RemixUi.h"
#include "soh/Enhancements/Remix/RemixMasks.h"
#include "RemixPauseMenu.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <ship/Context.h>
#include <ship/controller/controldeck/ControlDeck.h>
#include <imgui.h>
#include <libultraship/bridge/consolevariablebridge.h>

#include "soh/cvar_prefixes.h"
#include "soh/util.h"
#include "soh/OTRGlobals.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "functions.h"
#include "variables.h"
#include "seqcmd.h"
#include "sequence.h"
extern SaveContext gSaveContext;
extern PlayState* gPlayState;
void Player_UseItem(PlayState* play, Player* player, s32 item);
}

namespace {

struct WheelItem {
    int slot;
    int item;
};

enum Page { PAGE_ITEMS, PAGE_MASKS, PAGE_COUNT };

bool sOpen = false;
int sPage = PAGE_ITEMS;
int sSelected = 0;
std::vector<WheelItem> sItems;

// Equipment table: 1 = the item button (C-Left), 4 = D-pad up, 5 = down, 6 = left, 7 = right
constexpr int kItemButton = 1;
constexpr int kDpadUp = 4;
constexpr int kDpadDown = 5;
constexpr int kDpadLeft = 6;
constexpr int kDpadRight = 7;

int sStickHold = 0; // frames the stick has been held to one side, for the repeat
bool sStickUpDown = false;

bool Enabled() {
    return CVarGetInteger(CVAR_ENHANCEMENT("RemixItemSelector"), 1) != 0;
}

bool IsMask(int item) {
    return item >= ITEM_MASK_KEATON && item <= ITEM_MASK_TRUTH;
}

// The arrows are used through the bow, so the button holds "bow + arrow"; this gives back the arrow of the inventory
int PlainItem(int item) {
    switch (item) {
        case ITEM_BOW_ARROW_FIRE:
            return ITEM_ARROW_FIRE;
        case ITEM_BOW_ARROW_ICE:
            return ITEM_ARROW_ICE;
        case ITEM_BOW_ARROW_LIGHT:
            return ITEM_ARROW_LIGHT;
        default:
            return item;
    }
}

int BoxItem() {
    return PlainItem(gSaveContext.equips.buttonItems[kItemButton]);
}

bool SortByName() {
    return CVarGetInteger(CVAR_ENHANCEMENT("RemixItemSelectorSort"), 0) != 0;
}

// What the selector can offer: every item in the inventory that the current age can use
void BuildItems() {
    sItems.clear();
    for (int slot = 0; slot < 24; slot++) {
        const int item = gSaveContext.inventory.items[slot];
        if (item == ITEM_NONE || item == ITEM_SOLD_OUT) {
            continue;
        }
        // The ocarina lives on the D-pad and the masks have their own page
        if (slot == SLOT_OCARINA || (slot == SLOT_TRADE_CHILD && IsMask(item))) {
            continue;
        }
        if (gSlotAgeReqs[slot] != 9 && gSlotAgeReqs[slot] != gSaveContext.linkAge) {
            continue;
        }
        sItems.push_back({ slot, item });
    }
}

// The masks are for child Link. Once the Happy Mask Shop is paid off he can pick any of them, before that only the one
// he is carrying.
void BuildMasks() {
    sItems.clear();
    if (!LINK_IS_CHILD) {
        return;
    }
    const int carried = gSaveContext.inventory.items[SLOT_TRADE_CHILD];
    if (!IS_RANDO && Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_BUNNY_HOOD_FEE)) {
        for (int mask = ITEM_MASK_KEATON; mask <= ITEM_MASK_TRUTH; mask++) {
            sItems.push_back({ SLOT_TRADE_CHILD, mask });
        }
    } else if (RemixMasks_Enabled()) {
        for (int mask = ITEM_MASK_KEATON; mask <= ITEM_MASK_TRUTH; mask++) {
            if (RemixMasks_Has(mask)) {
                sItems.push_back({ SLOT_TRADE_CHILD, mask });
            }
        }
    } else if (IsMask(carried)) {
        sItems.push_back({ SLOT_TRADE_CHILD, carried });
    }
}

// Fills the current page and puts the cursor on what Link has in hand
void OpenPage(int page) {
    sPage = page;
    if (page == PAGE_ITEMS) {
        BuildItems();
        if (SortByName()) {
            std::stable_sort(sItems.begin(), sItems.end(), [](const WheelItem& a, const WheelItem& b) {
                return SohUtils::GetItemName(a.item) < SohUtils::GetItemName(b.item);
            });
        }
    } else {
        BuildMasks();
    }
    sSelected = 0;
    const int held = page == PAGE_ITEMS ? BoxItem() : gSaveContext.inventory.items[SLOT_TRADE_CHILD];
    for (size_t i = 0; i < sItems.size(); i++) {
        if (sItems[i].item == held) {
            sSelected = static_cast<int>(i);
        }
    }
}

void ClearButton(int button) {
    gSaveContext.equips.buttonItems[button] = ITEM_NONE;
    gSaveContext.equips.cButtonSlots[button - 1] = SLOT_NONE;
    gSaveContext.buttonStatus[button <= 3 ? button : button + 1] = BTN_DISABLED;
}

void SetButton(PlayState* play, int button, int item, int slot) {
    gSaveContext.equips.buttonItems[button] = static_cast<u8>(item);
    gSaveContext.equips.cButtonSlots[button - 1] = static_cast<u8>(slot);
    // buttonStatus: 0 = B, 1..3 = C buttons, 4 = A, 5..8 = D-pad
    gSaveContext.buttonStatus[button <= 3 ? button : button + 1] = (item == ITEM_NONE) ? BTN_DISABLED : BTN_ENABLED;
    if (item != ITEM_NONE) {
        Interface_LoadItemIcon1(play, static_cast<u16>(button));
    }
}

// There is one item button (the box). The C buttons are gone, and the D-pad is fixed as in the remake:
// Up = accessory (mask), Left = ocarina, Right = Navi, Down = boots.
void SetupButtons(PlayState* play) {
    for (int button = 2; button <= 3; button++) {
        if (gSaveContext.equips.buttonItems[button] != ITEM_NONE) {
            ClearButton(button);
        }
    }
    for (int button : { kDpadDown, kDpadRight }) {
        if (gSaveContext.equips.buttonItems[button] != ITEM_NONE) {
            ClearButton(button);
        }
    }

    const int ocarina = gSaveContext.inventory.items[SLOT_OCARINA];
    if (ocarina != ITEM_NONE && gSaveContext.equips.buttonItems[kDpadLeft] != ocarina) {
        SetButton(play, kDpadLeft, ocarina, SLOT_OCARINA);
    } else if (ocarina == ITEM_NONE && gSaveContext.equips.buttonItems[kDpadLeft] != ITEM_NONE) {
        ClearButton(kDpadLeft);
    }

    const int mask = gSaveContext.inventory.items[SLOT_TRADE_CHILD];
    const bool wearable = LINK_IS_CHILD && IsMask(mask);
    if (wearable && gSaveContext.equips.buttonItems[kDpadUp] != mask) {
        SetButton(play, kDpadUp, mask, SLOT_TRADE_CHILD);
    } else if (!wearable && gSaveContext.equips.buttonItems[kDpadUp] != ITEM_NONE) {
        ClearButton(kDpadUp);
    }
}

// Puts an inventory item in the box
void PutInBox(PlayState* play, int item, int slot) {
    if (item == ITEM_ARROW_FIRE || item == ITEM_ARROW_ICE || item == ITEM_ARROW_LIGHT) {
        item = item == ITEM_ARROW_FIRE   ? ITEM_BOW_ARROW_FIRE
               : item == ITEM_ARROW_ICE ? ITEM_BOW_ARROW_ICE
                                        : ITEM_BOW_ARROW_LIGHT;
        slot = SLOT_BOW;
    }
    SetButton(play, kItemButton, item, slot);
    Audio_PlaySfxGeneral(NA_SE_SY_DECIDE, &gSfxDefaultPos, 4, &gSfxDefaultFreqAndVolScale,
                         &gSfxDefaultFreqAndVolScale, &gSfxDefaultReverb);
}

// D-pad Down: next pair of boots Link owns and can wear
void CycleBoots(PlayState* play) {
    Player* player = GET_PLAYER(play);
    if (player == nullptr || (player->stateFlags1 & (PLAYER_STATE1_IN_CUTSCENE | PLAYER_STATE1_DEAD |
                                                     PLAYER_STATE1_ON_HORSE | PLAYER_STATE1_TALKING))) {
        return;
    }
    const int current = CUR_EQUIP_VALUE(EQUIP_TYPE_BOOTS);
    for (int step = 1; step <= 2; step++) {
        const int value = (current - 1 + step) % 3 + 1; // 1 = Kokiri, 2 = Iron, 3 = Hover
        const bool owned = value == 1 || CHECK_OWNED_EQUIP(EQUIP_TYPE_BOOTS, value - 1);
        const bool ageOk = value == 1 || LINK_IS_ADULT || CVarGetInteger(CVAR_CHEAT("TimelessEquipment"), 0);
        if (owned && ageOk) {
            Inventory_ChangeEquipment(EQUIP_TYPE_BOOTS, value);
            Player_SetEquipmentData(play, player);
            Audio_PlaySfxGeneral(NA_SE_SY_DECIDE, &gSfxDefaultPos, 4, &gSfxDefaultFreqAndVolScale,
                                 &gSfxDefaultFreqAndVolScale, &gSfxDefaultReverb);
            return;
        }
    }
}

// Takes the C buttons away from the pad and turns D-pad Right (Navi) and Down (boots) into their actions
void FilterInput(PlayState* play, Input* in) {
    const u16 gone = BTN_CUP | BTN_CDOWN | BTN_CRIGHT;
    in->cur.button &= ~gone;
    in->press.button &= ~gone;
    in->rel.button &= ~gone;

    // While the selector is open the D-pad moves its cursor
    if (sOpen || play->pauseCtx.state != 0 || play->msgCtx.msgMode != 0 || play->csCtx.state != CS_STATE_IDLE) {
        return;
    }
    // Talking to Navi is what the game does with C-Up
    if (CHECK_BTN_ALL(in->press.button, BTN_DRIGHT)) {
        in->press.button |= BTN_CUP;
    }
    if (CHECK_BTN_ALL(in->cur.button, BTN_DRIGHT)) {
        in->cur.button |= BTN_CUP;
    }
    if (CHECK_BTN_ALL(in->press.button, BTN_DDOWN)) {
        CycleBoots(play);
    }
    in->press.button &= ~(BTN_DRIGHT | BTN_DDOWN);
    in->cur.button &= ~(BTN_DRIGHT | BTN_DDOWN);
}

void SetMusicLow(bool low) {
    SEQCMD_SET_SEQPLAYER_VOLUME(SEQ_PLAYER_BGM_MAIN, 8, low ? 0x30 : 0x7F);
}

bool CanOpen(PlayState* play) {
    Player* player = GET_PLAYER(play);
    if (player == nullptr || play->pauseCtx.state != 0 || play->csCtx.state != CS_STATE_IDLE ||
        play->transitionMode != TRANS_MODE_OFF || play->transitionTrigger != TRANS_TRIGGER_OFF ||
        play->msgCtx.msgMode != 0 || play->gameOverCtx.state != GAMEOVER_INACTIVE || gSaveContext.gameMode != 0 ||
        Player_InCsMode(play)) {
        return false;
    }
    if (player->stateFlags1 & (PLAYER_STATE1_DEAD | PLAYER_STATE1_IN_CUTSCENE | PLAYER_STATE1_TALKING)) {
        return false;
    }
    if (player->stateFlags2 & PLAYER_STATE2_OCARINA_PLAYING) {
        return false;
    }
    return true;
}

} // namespace

extern "C" int RemixItemSelector_IsOpen(void) {
    return sOpen ? 1 : 0;
}

namespace {

void Sfx(u16 id) {
    Audio_PlaySfxGeneral(id, &gSfxDefaultPos, 4, &gSfxDefaultFreqAndVolScale, &gSfxDefaultFreqAndVolScale,
                         &gSfxDefaultReverb);
}

// One step per push of a stick or the D-pad, then it repeats while held. Writes -1, 0 or 1 to each axis.
void ReadDirection(Input* in, int& dx, int& dy) {
    const int sx = std::abs(in->cur.stick_x) > std::abs(in->cur.right_stick_x) ? in->cur.stick_x : in->cur.right_stick_x;
    const int sy = std::abs(in->cur.stick_y) > std::abs(in->cur.right_stick_y) ? in->cur.stick_y : in->cur.right_stick_y;
    int x = std::abs(sx) > 40 && std::abs(sx) >= std::abs(sy) ? (sx > 0 ? 1 : -1) : 0;
    int y = std::abs(sy) > 40 && std::abs(sy) > std::abs(sx) ? (sy > 0 ? 1 : -1) : 0;
    if (CHECK_BTN_ALL(in->cur.button, BTN_DLEFT)) {
        x = -1;
    } else if (CHECK_BTN_ALL(in->cur.button, BTN_DRIGHT)) {
        x = 1;
    } else if (CHECK_BTN_ALL(in->cur.button, BTN_DUP)) {
        y = 1;
    } else if (CHECK_BTN_ALL(in->cur.button, BTN_DDOWN)) {
        y = -1;
    }

    dx = dy = 0;
    if (x == 0 && y == 0) {
        sStickHold = 0;
        return;
    }
    const bool upDown = y != 0;
    if (upDown != sStickUpDown) {
        sStickUpDown = upDown;
        sStickHold = 0;
    }
    if (sStickHold == 0 || (!upDown && sStickHold > 14 && sStickHold % 5 == 0)) {
        dx = x;
        dy = y;
    }
    sStickHold++;
}

} // namespace

extern "C" void RemixItemSelector_PutInBox(PlayState* play, int item, int slot) {
    PutInBox(play, item, slot);
}

extern "C" int RemixItemSelector_Update(PlayState* play) {
    if (!Enabled()) {
        if (sOpen) {
            SetMusicLow(false);
        }
        sOpen = false;
        return 0;
    }
    Input* in = &play->state.input[0];
    // The selector reads the D-pad as it was before FilterInput turns it into the game's actions
    Input raw = *in;

    if (play->csCtx.state == CS_STATE_IDLE && gSaveContext.gameMode == 0) {
        SetupButtons(play);
        FilterInput(play, in);
    }

    if (!sOpen) {
        if (CHECK_BTN_ALL(in->press.button, BTN_L) && CanOpen(play)) {
            OpenPage(PAGE_ITEMS);
            if (sItems.empty()) {
                OpenPage(PAGE_MASKS);
            }
            if (!sItems.empty()) {
                sOpen = true;
                sStickHold = 1; // a stick that is already tilted does not move the cursor
                sStickUpDown = false;
                SetMusicLow(true);
                Sfx(NA_SE_SY_CAMERA_ZOOM_UP);
            }
        }
        return sOpen ? 1 : 0;
    }

    int dx, dy;
    ReadDirection(&raw, dx, dy);
    const int n = static_cast<int>(sItems.size());
    if (dy != 0) {
        OpenPage((sPage + 1) % PAGE_COUNT);
        Sfx(NA_SE_SY_CURSOR);
        return 1;
    }
    if (dx != 0 && n > 1) {
        sSelected = (sSelected + dx + n) % n;
        Sfx(NA_SE_SY_CURSOR);
    }
    if (CHECK_BTN_ANY(in->press.button, BTN_CUSTOM_REMIX_Y) && sPage == PAGE_ITEMS) {
        CVarSetInteger(CVAR_ENHANCEMENT("RemixItemSelectorSort"), SortByName() ? 0 : 1);
        CVarSave();
        OpenPage(PAGE_ITEMS);
        Sfx(NA_SE_SY_DECIDE);
        return 1;
    }

    bool close = false;
    if (CHECK_BTN_ALL(in->press.button, BTN_A) && n > 0) {
        const WheelItem chosen = sItems[std::clamp(sSelected, 0, n - 1)];
        if (sPage == PAGE_MASKS) {
            // The mask goes on the D-pad (Up), which SetupButtons keeps in step with the trade slot
            gSaveContext.inventory.items[SLOT_TRADE_CHILD] = static_cast<u8>(chosen.item);
            SetupButtons(play);
            Sfx(NA_SE_SY_DECIDE);
        } else {
            PutInBox(play, chosen.item, chosen.slot);
        }
        close = true;
    } else if (CHECK_BTN_ALL(in->press.button, BTN_L) || CHECK_BTN_ALL(in->press.button, BTN_B) ||
               CHECK_BTN_ALL(in->press.button, BTN_START)) {
        close = true;
    }
    if (close) {
        sOpen = false;
        SetMusicLow(false);
        Sfx(NA_SE_SY_CAMERA_ZOOM_DOWN);
    }
    return sOpen ? 1 : 0;
}

namespace {

bool HasAmmo(int item) {
    return item == ITEM_STICK || item == ITEM_NUT || item == ITEM_BOMB || item == ITEM_BOW || item == ITEM_SLINGSHOT ||
           item == ITEM_BOMBCHU || item == ITEM_BEAN;
}

// A square slot with the item inside and, for items that run out, how many are left
void DrawSlot(ImDrawList* dl, ImVec2 c, float size, int item, bool selected, int alpha, bool usable = true) {
    const float h = size * 0.5f;
    const float unit = size / 106.0f;
    const ImVec2 a(c.x - h, c.y - h);
    const ImVec2 b(c.x + h, c.y + h);
    const float fade = alpha / 255.0f;
    auto col = [fade](int r, int g, int bl, int al) { return IM_COL32(r, g, bl, static_cast<int>(al * fade)); };

    if (selected) {
        dl->AddRectFilled(ImVec2(a.x - 6 * unit, a.y - 6 * unit), ImVec2(b.x + 6 * unit, b.y + 6 * unit),
                          col(255, 255, 255, 60), 6 * unit);
        dl->AddRectFilledMultiColor(a, b, col(214, 170, 82, 255), col(196, 148, 62, 255), col(140, 96, 36, 255),
                                    col(166, 118, 44, 255));
        dl->AddRect(a, b, col(255, 250, 235, 255), 3 * unit, 0, 4 * unit);
    } else {
        dl->AddRectFilled(a, b, col(18, 14, 10, 205), 3 * unit);
        dl->AddRect(a, b, col(92, 76, 50, 230), 3 * unit, 0, 2 * unit);
        // The little corner marks of the frames
        const float in = 6 * unit;
        const float len = 11 * unit;
        const ImU32 mark = col(150, 124, 76, 230);
        const float xs[2] = { a.x + in, b.x - in };
        const float ys[2] = { a.y + in, b.y - in };
        for (int ix = 0; ix < 2; ix++) {
            for (int iy = 0; iy < 2; iy++) {
                dl->AddLine(ImVec2(xs[ix], ys[iy]), ImVec2(xs[ix] + (ix ? -len : len), ys[iy]), mark, 1.5f * unit);
                dl->AddLine(ImVec2(xs[ix], ys[iy]), ImVec2(xs[ix], ys[iy] + (iy ? -len : len)), mark, 1.5f * unit);
            }
        }
    }
    if (item == ITEM_NONE) {
        return;
    }
    ImTextureID tex = RemixUi::ItemIcon(PlainItem(item));
    const float pad = 9 * unit;
    if (tex != nullptr) {
        dl->AddImage(tex, ImVec2(a.x + pad, a.y + pad), ImVec2(b.x - pad, b.y - pad), ImVec2(0, 0), ImVec2(1, 1),
                     usable ? col(255, 255, 255, 255) : col(120, 120, 120, 255));
    }
    const int counted = item >= ITEM_BOW_ARROW_FIRE && item <= ITEM_BOW_ARROW_LIGHT ? ITEM_BOW : item;
    if (HasAmmo(counted)) {
        const std::string ammo = std::to_string(gSaveContext.inventory.ammo[gItemSlots[counted]]);
        const float ts = 21 * unit;
        RemixUi::Text(dl, ts, ImVec2(b.x - 8 * unit - RemixUi::TextWidth(ts, ammo.c_str()), b.y - ts - 6 * unit),
                      col(255, 255, 255, 255), ammo);
    }
}

// A round button glyph, as in the remake's hints
void DrawButtonGlyph(ImDrawList* dl, ImVec2 c, float r, const char* letter) {
    dl->AddCircleFilled(c, r, IM_COL32(240, 240, 240, 255), 24);
    const float ts = r * 1.45f;
    dl->AddText(RemixUi::Font(), ts, ImVec2(c.x - RemixUi::TextWidth(ts, letter) * 0.5f, c.y - ts * 0.5f),
                IM_COL32(20, 20, 20, 255), letter);
}

// dir: 0 left, 1 right, 2 up, 3 down
void DrawArrow(ImDrawList* dl, ImVec2 c, float r, int dir) {
    const float d = (dir == 0 || dir == 2) ? -1.0f : 1.0f;
    if (dir < 2) {
        dl->AddTriangleFilled(ImVec2(c.x + d * r, c.y), ImVec2(c.x - d * r * 0.6f, c.y - r),
                              ImVec2(c.x - d * r * 0.6f, c.y + r), IM_COL32(255, 255, 255, 255));
    } else {
        dl->AddTriangleFilled(ImVec2(c.x, c.y + d * r), ImVec2(c.x - r, c.y - d * r * 0.3f),
                              ImVec2(c.x + r, c.y - d * r * 0.3f), IM_COL32(255, 255, 255, 255));
    }
}

} // namespace

// The name of the physical button that uses the item, read from the controller mapping
static std::string UseButtonName() {
    auto controller = Ship::Context::GetRawInstance()->GetControlDeck()->GetControllerByPort(0);
    std::string keyboard;
    if (controller != nullptr) {
        auto button = controller->GetButton(BTN_CLEFT);
        if (button != nullptr) {
            for (auto [id, mapping] : button->GetAllButtonMappings()) {
                std::string name = mapping->GetPhysicalInputName();
                if (name == "RT") {
                    name = "ZR / RT";
                } else if (name == "LT") {
                    name = "ZL / LT";
                }
                if (mapping->GetPhysicalDeviceName() != "Keyboard") {
                    return name;
                }
                keyboard = name;
            }
        }
    }
    return keyboard.empty() ? "Not mapped" : keyboard;
}

// The item box: the item inside and, under it, the button that uses it. It lives on the C-Left slot of the game, which
// is the only one of the four left.
static void DrawItemBox() {
    if (RemixPauseMenu_IsOpen()) {
        return;
    }
    if (gPlayState == nullptr || !Enabled()) {
        return;
    }
    PlayState* play = gPlayState;
    if (play->pauseCtx.state != 0 || play->csCtx.state != CS_STATE_IDLE || gSaveContext.gameMode != 0 ||
        play->gameOverCtx.state != GAMEOVER_INACTIVE) {
        return;
    }
    const float hud = std::min(1.0f, play->interfaceCtx.healthAlpha / 255.0f);
    if (hud <= 0.01f) {
        return;
    }
    const int item = gSaveContext.equips.buttonItems[kItemButton];
    const bool usable = gSaveContext.buttonStatus[kItemButton] != BTN_DISABLED;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList(vp);
    const float unit = vp->Size.y / 720.0f;
    const float size = 80.0f * unit;
    const ImVec2 min(vp->Pos.x + vp->Size.x - size - 52.0f * unit, vp->Pos.y + 28.0f * unit);
    const ImVec2 max(min.x + size, min.y + size);
    const int a = static_cast<int>(255 * hud);

    DrawSlot(dl, ImVec2(min.x + size * 0.5f, min.y + size * 0.5f), size, item, false, a, usable);
    const float ts = 17.0f * unit;
    const std::string label = "Use: " + UseButtonName();
    RemixUi::Text(dl, ts,
                  ImVec2(min.x + (size - RemixUi::TextWidth(ts, label.c_str())) * 0.5f, max.y + 5.0f * unit),
                  IM_COL32(255, 255, 255, a), label);
}

void RemixItemSelector_Draw() {
    DrawItemBox();
    if (!sOpen) {
        return;
    }
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList(vp);
    const float unit = vp->Size.y / 720.0f;
    const float cx = vp->Pos.x + vp->Size.x * 0.5f;
    const auto y = [&](float fraction) { return vp->Pos.y + vp->Size.y * fraction; };
    const ImU32 white = IM_COL32(255, 255, 255, 255);

    // The game stays behind, dimmed
    dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(8, 4, 8, 165));

    // Title, one dot per page and the sort hint
    dl->AddRectFilled(ImVec2(cx - 90 * unit, y(0.185f)), ImVec2(cx + 90 * unit, y(0.248f)), IM_COL32(0, 0, 0, 110),
                      4 * unit);
    RemixUi::TextCentered(dl, 23 * unit, ImVec2(cx, y(0.208f)), white, sPage == PAGE_ITEMS ? "Items" : "Masks");
    for (int page = 0; page < PAGE_COUNT; page++) {
        const ImVec2 dot(cx + (page == 0 ? -8 : 8) * unit, y(0.234f));
        if (page == sPage) {
            dl->AddCircleFilled(dot, 4 * unit, white, 12);
        } else {
            dl->AddCircle(dot, 4 * unit, white, 12, 1.5f * unit);
        }
    }
    if (sPage == PAGE_ITEMS) {
        const char* sort = SortByName() ? "Sort: A-Z" : "Sort";
        const float ts = 20 * unit;
        const float w = RemixUi::TextWidth(ts, sort) + 30 * unit;
        RemixUi::Text(dl, ts, ImVec2(cx - w * 0.5f, y(0.277f) - ts * 0.5f), white, sort);
        DrawButtonGlyph(dl, ImVec2(cx + w * 0.5f - 10 * unit, y(0.277f)), 10 * unit, "Y");
    }

    // The row of slots, the chosen one in the middle
    const int n = static_cast<int>(sItems.size());
    const float rowY = y(0.465f);
    const float gap = 150 * unit;
    if (n == 0) {
        RemixUi::TextCentered(dl, 24 * unit, ImVec2(cx, rowY), white,
                              sPage == PAGE_MASKS ? "You have no masks" : "You have no items");
    } else {
        const int half = static_cast<int>(vp->Size.x * 0.5f / gap) + 1;
        const bool wraps = n > 2 * half;
        for (int k = -half; k <= half; k++) {
            int i = sSelected + k;
            if (wraps) {
                i = (i % n + n) % n;
            } else if (i < 0 || i >= n) {
                continue;
            }
            const bool sel = k == 0;
            const float edge = std::abs(k * gap) / (vp->Size.x * 0.5f);
            const int alpha = static_cast<int>(255 * std::clamp(1.6f - edge * 1.2f, 0.25f, 1.0f));
            DrawSlot(dl, ImVec2(cx + k * gap, rowY), (sel ? 108 : 96) * unit, sItems[i].item, sel, alpha);
        }
        DrawArrow(dl, ImVec2(cx - 74 * unit, rowY), 13 * unit, 0);
        DrawArrow(dl, ImVec2(cx + 74 * unit, rowY), 13 * unit, 1);

        // Name of the chosen item and where the cursor is in the row
        RemixUi::TextCentered(dl, 30 * unit, ImVec2(cx, y(0.674f)), white,
                              SohUtils::GetItemName(sItems[std::clamp(sSelected, 0, n - 1)].item));
        const float barW = 110 * unit;
        const float thumb = std::max(barW / n, 10 * unit);
        const float at = n > 1 ? static_cast<float>(sSelected) / (n - 1) : 0.0f;
        dl->AddRectFilled(ImVec2(cx - barW * 0.5f, y(0.726f)), ImVec2(cx + barW * 0.5f, y(0.726f) + 4 * unit),
                          IM_COL32(0, 0, 0, 200), 2 * unit);
        const float tx = cx - barW * 0.5f + (barW - thumb) * at;
        dl->AddRectFilled(ImVec2(tx, y(0.726f) - 1 * unit), ImVec2(tx + thumb, y(0.726f) + 5 * unit), white, 2 * unit);

        const float ts = 20 * unit;
        const float w = RemixUi::TextWidth(ts, "Select");
        RemixUi::Text(dl, ts, ImVec2(cx - w * 0.5f - 26 * unit, y(0.776f) - ts * 0.5f), white, "Select");
        const ImVec2 stick(cx + w * 0.5f + 6 * unit, y(0.776f));
        DrawArrow(dl, ImVec2(stick.x - 16 * unit, stick.y), 5 * unit, 0);
        DrawButtonGlyph(dl, stick, 10 * unit, "L");
        DrawArrow(dl, ImVec2(stick.x + 16 * unit, stick.y), 5 * unit, 1);
    }

    // Bottom corners: the other page, choose and back
    const float ts = 20 * unit;
    const float bottom = y(0.95f);
    const float left = vp->Pos.x + 45 * unit;
    DrawArrow(dl, ImVec2(left, bottom - 7 * unit), 7 * unit, 2);
    DrawArrow(dl, ImVec2(left, bottom + 7 * unit), 7 * unit, 3);
    RemixUi::Text(dl, ts, ImVec2(left + 17 * unit, bottom - ts * 0.5f), white,
                  sPage == PAGE_ITEMS ? "Masks" : "Items");

    float right = vp->Pos.x + vp->Size.x - 45 * unit;
    const auto hint = [&](const char* label, const char* letter) {
        DrawButtonGlyph(dl, ImVec2(right, bottom), 11 * unit, letter);
        right -= 20 * unit + RemixUi::TextWidth(ts, label);
        RemixUi::Text(dl, ts, ImVec2(right, bottom - ts * 0.5f), white, label);
        right -= 32 * unit;
    };
    hint("Back", "B");
    hint(sPage == PAGE_ITEMS ? "Put in box" : "Choose", "A");
}
