#include "RemixPauseMenu.h"
#include "RemixFileSelect.h"
#include "RemixItemSelector.h"
#include "RemixUi.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <libultraship/bridge/consolevariablebridge.h>
#include <ship/Context.h>
#include <ship/window/Window.h>
#include <ship/window/gui/Gui.h>

#include "soh/cvar_prefixes.h"
#include "soh/util.h"
#include "soh/Enhancements/game-interactor/GameInteractor.h"

extern "C" {
#include "z64.h"
#include "functions.h"
#include "macros.h"
#include "variables.h"
#include "z64item.h"
extern PlayState* gPlayState;
extern u8 gEquipAgeReqs[][4];
}

namespace {

enum Tab { TAB_COLLECTION, TAB_EQUIPMENT, TAB_INVENTORY, TAB_MAP, TAB_SYSTEM, TAB_COUNT };
const char* const kTabNames[TAB_COUNT] = { "Collection", "Equipment", "Inventory", "Map", "System" };

enum SystemEntry { SYS_SAVE, SYS_LOAD, SYS_OPTIONS, SYS_TITLE, SYS_COUNT };
const char* const kSystemNames[SYS_COUNT] = { "Save", "Load", "Options", "Return to Title" };

bool sOpen = false;
bool sClassicMap = false;
int sTab = TAB_INVENTORY;
int sItemCursor = 0;  // slot of the inventory, 6 per row
int sEquipCursor = 0; // row * 3 + column
int sSystemCursor = 0;
int sConfirm = -1;    // system entry waiting for a yes
bool sConfirmYes = false;
int sHoldFrames = 0;
std::string sNotice;
int sNoticeFrames = 0;

void Sfx(u16 id) {
    Audio_PlaySfxGeneral(id, &gSfxDefaultPos, 4, &gSfxDefaultFreqAndVolScale, &gSfxDefaultFreqAndVolScale,
                         &gSfxDefaultReverb);
}

void Notice(const std::string& text) {
    sNotice = text;
    sNoticeFrames = 50;
}

void Close(PlayState* play) {
    sOpen = false;
    sConfirm = -1;
    Audio_SetVolScale(0, 0x7F, 0x7F, 10);
    Sfx(NA_SE_SY_WIN_CLOSE);
}

// ---- What there is ----

int ItemInSlot(int slot) {
    const int item = gSaveContext.inventory.items[slot];
    return item == ITEM_NONE || item == ITEM_SOLD_OUT ? ITEM_NONE : item;
}

bool CanUseSlot(int slot) {
    return gSlotAgeReqs[slot] == 9 || gSlotAgeReqs[slot] == gSaveContext.linkAge;
}

int EquipItem(int row, int column) {
    static const int kFirst[4] = { ITEM_SWORD_KOKIRI, ITEM_SHIELD_DEKU, ITEM_TUNIC_KOKIRI, ITEM_BOOTS_KOKIRI };
    if (row == EQUIP_TYPE_SWORD && column == 2 && gSaveContext.bgsFlag == 0) {
        return ITEM_SWORD_KNIFE;
    }
    return kFirst[row] + column;
}

bool Owns(int row, int column) {
    return CHECK_OWNED_EQUIP(row, column) != 0;
}

bool CanWear(int row, int column) {
    return gEquipAgeReqs[row][column + 1] == 9 || gEquipAgeReqs[row][column + 1] == gSaveContext.linkAge;
}

// The same steps as the original equipment screen
void Equip(PlayState* play, int row, int column) {
    const int value = column + 1;
    Inventory_ChangeEquipment(row, value);
    if (row == EQUIP_TYPE_SWORD) {
        gSaveContext.infTable[29] = 0;
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_KOKIRI + column;
        if (value == 3 && gSaveContext.bgsFlag != 0) {
            gSaveContext.equips.buttonItems[0] = ITEM_SWORD_BGS;
            gSaveContext.swordHealth = 8;
        } else if (gSaveContext.equips.buttonItems[0] == ITEM_SWORD_BGS && gSaveContext.bgsFlag == 0 &&
                   CHECK_OWNED_EQUIP_ALT(EQUIP_TYPE_SWORD, EQUIP_INV_SWORD_BROKENGIANTKNIFE)) {
            gSaveContext.equips.buttonItems[0] = ITEM_SWORD_KNIFE;
        }
        Interface_LoadItemIcon1(play, 0);
    }
    Player_SetEquipmentData(play, GET_PLAYER(play));
}

std::string Describe(int item) {
    switch (item) {
        case ITEM_STICK:
            return "Swing it, or light it from a torch.";
        case ITEM_NUT:
            return "Throw it to stun enemies with a flash.";
        case ITEM_BOMB:
            return "Blows up cracked walls and enemies.";
        case ITEM_BOW:
            return "Hold to aim, release to shoot.";
        case ITEM_ARROW_FIRE:
            return "Arrows wrapped in fire. Uses magic.";
        case ITEM_ARROW_ICE:
            return "Arrows that freeze. Uses magic.";
        case ITEM_ARROW_LIGHT:
            return "Arrows of sacred light. Uses magic.";
        case ITEM_DINS_FIRE:
            return "A ring of fire around Link.";
        case ITEM_FARORES_WIND:
            return "Set a warp point inside a dungeon.";
        case ITEM_NAYRUS_LOVE:
            return "A barrier that blocks all damage for a while.";
        case ITEM_SLINGSHOT:
            return "Hold to aim, release to shoot seeds.";
        case ITEM_BOMBCHU:
            return "A bomb that runs along floors and walls.";
        case ITEM_HOOKSHOT:
            return "Pulls Link to wood and grabs distant things.";
        case ITEM_LONGSHOT:
            return "A hookshot with twice the reach.";
        case ITEM_BOOMERANG:
            return "Stuns enemies and fetches items.";
        case ITEM_LENS:
            return "Shows what is hidden. Uses magic.";
        case ITEM_BEAN:
            return "Plant it in soft soil and come back later.";
        case ITEM_HAMMER:
            return "Smashes rusty switches and boulders.";
        case ITEM_SWORD_KOKIRI:
            return "The treasure of the Kokiri.";
        case ITEM_SWORD_MASTER:
            return "The blade of evil's bane.";
        case ITEM_SWORD_BGS:
            return "A two-handed sword that never breaks.";
        case ITEM_SWORD_KNIFE:
            return "A two-handed sword, but a fragile one.";
        case ITEM_SHIELD_DEKU:
            return "A wooden shield. It burns.";
        case ITEM_SHIELD_HYLIAN:
            return "A sturdy shield that does not burn.";
        case ITEM_SHIELD_MIRROR:
            return "Reflects light and magic.";
        case ITEM_TUNIC_KOKIRI:
            return "The clothes of the forest.";
        case ITEM_TUNIC_GORON:
            return "Protects from intense heat.";
        case ITEM_TUNIC_ZORA:
            return "Lets you breathe underwater.";
        case ITEM_BOOTS_KOKIRI:
            return "Ordinary boots.";
        case ITEM_BOOTS_IRON:
            return "Heavy boots that sink in water.";
        case ITEM_BOOTS_HOVER:
            return "Walk on air for a moment.";
        default:
            if (item >= ITEM_BOTTLE && item <= ITEM_POE) {
                return "A bottle and what is inside it.";
            }
            return "";
    }
}

// ---- Input ----

void ReadDirection(Input* in, int& dx, int& dy) {
    int x = std::abs(in->cur.stick_x) > 40 ? (in->cur.stick_x > 0 ? 1 : -1) : 0;
    int y = std::abs(in->cur.stick_y) > 40 ? (in->cur.stick_y > 0 ? -1 : 1) : 0; // down is +1
    if (CHECK_BTN_ALL(in->cur.button, BTN_DLEFT)) {
        x = -1;
    } else if (CHECK_BTN_ALL(in->cur.button, BTN_DRIGHT)) {
        x = 1;
    }
    if (CHECK_BTN_ALL(in->cur.button, BTN_DUP)) {
        y = -1;
    } else if (CHECK_BTN_ALL(in->cur.button, BTN_DDOWN)) {
        y = 1;
    }
    dx = dy = 0;
    if (x == 0 && y == 0) {
        sHoldFrames = 0;
        return;
    }
    if (sHoldFrames == 0 || (sHoldFrames > 7 && sHoldFrames % 3 == 0)) {
        dx = x;
        dy = y;
    }
    sHoldFrames++;
}

void RunSystemEntry(PlayState* play, int entry) {
    switch (entry) {
        case SYS_SAVE:
            Play_PerformSave(play);
            Sfx(NA_SE_SY_PIECE_OF_HEART);
            Notice("Game saved.");
            break;
        case SYS_LOAD:
        case SYS_TITLE:
            if (entry == SYS_LOAD) {
                RemixFileSelect_PreselectContinue();
            }
            sOpen = false;
            sConfirm = -1;
            SET_NEXT_GAMESTATE(&play->state, TitleSetup_Init, GameState);
            play->state.running = false;
            GameInteractor::Instance->ExecuteHooks<GameInteractor::OnExitGame>(gSaveContext.fileNum);
            break;
    }
}

void UpdateSystem(PlayState* play, Input* in, int dy) {
    if (dy != 0) {
        sSystemCursor = (sSystemCursor + dy + SYS_COUNT) % SYS_COUNT;
        Sfx(NA_SE_SY_CURSOR);
    }
    if (!CHECK_BTN_ALL(in->press.button, BTN_A)) {
        return;
    }
    Sfx(NA_SE_SY_DECIDE);
    if (sSystemCursor == SYS_OPTIONS) {
        auto menu = Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenu();
        if (menu != nullptr) {
            menu->Show();
        }
        return;
    }
    sConfirm = sSystemCursor;
    sConfirmYes = sSystemCursor == SYS_SAVE;
}

// ---- Drawing ----

const ImU32 kWhite = IM_COL32(255, 255, 255, 255);
const ImU32 kSelected = IM_COL32(150, 108, 44, 255);

void Box(ImDrawList* dl, ImVec2 a, ImVec2 b, bool selected, float unit) {
    dl->AddRectFilled(a, b, selected ? kSelected : IM_COL32(12, 8, 6, 190), 4 * unit);
    dl->AddRect(a, b, selected ? RemixUi::kCream : RemixUi::kCardEdge, 4 * unit, 0, (selected ? 3.0f : 1.5f) * unit);
}

void Icon(ImDrawList* dl, ImTextureID tex, ImVec2 c, float size, ImU32 tint = IM_COL32_WHITE) {
    if (tex != nullptr) {
        dl->AddImage(tex, ImVec2(c.x - size * 0.5f, c.y - size * 0.5f), ImVec2(c.x + size * 0.5f, c.y + size * 0.5f),
                     ImVec2(0, 0), ImVec2(1, 1), tint);
    }
}

void Glyph(ImDrawList* dl, ImVec2 c, float r, const char* letter) {
    dl->AddCircleFilled(c, r, IM_COL32(240, 240, 240, 255), 24);
    const float ts = r * 1.45f;
    dl->AddText(ImGui::GetFont(), ts, ImVec2(c.x - RemixUi::TextWidth(ts, letter) * 0.5f, c.y - ts * 0.5f),
                IM_COL32(20, 20, 20, 255), letter);
}

// The panel on the right of Inventory and Equipment: the chosen thing, large, with what it does
void DrawDetail(ImDrawList* dl, ImVec2 a, ImVec2 b, int item, const std::string& footer, float unit) {
    RemixUi::Panel(dl, a, b, 14 * unit, RemixUi::kWood, RemixUi::kCardEdge, 2 * unit);
    const float cx = (a.x + b.x) * 0.5f;
    if (item == ITEM_NONE) {
        RemixUi::TextCentered(dl, 22 * unit, ImVec2(cx, (a.y + b.y) * 0.5f), RemixUi::kDim, "- - -");
        return;
    }
    Icon(dl, RemixUi::ItemIcon(item), ImVec2(cx, a.y + 100 * unit), 112 * unit);
    float y = RemixUi::TextWrapped(dl, 27 * unit, cx, a.y + 180 * unit, b.x - a.x - 30 * unit, RemixUi::kGold,
                                   SohUtils::GetItemName(item));
    RemixUi::TextWrapped(dl, 19 * unit, cx, y + 12 * unit, b.x - a.x - 36 * unit, RemixUi::kCream, Describe(item));
    RemixUi::TextCentered(dl, 19 * unit, ImVec2(cx, b.y - 30 * unit), RemixUi::kGold, footer);
}

void DrawInventory(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    const float cell = 92 * unit;
    const float gap = 10 * unit;
    const ImVec2 grid(a.x + 34 * unit, a.y + 62 * unit);
    for (int slot = 0; slot < 24; slot++) {
        const ImVec2 p(grid.x + (slot % 6) * (cell + gap), grid.y + (slot / 6) * (cell + gap));
        const ImVec2 q(p.x + cell, p.y + cell);
        const int item = ItemInSlot(slot);
        Box(dl, p, q, slot == sItemCursor, unit);
        if (item == ITEM_NONE) {
            continue;
        }
        Icon(dl, RemixUi::ItemIcon(item), ImVec2(p.x + cell * 0.5f, p.y + cell * 0.5f), cell * 0.75f,
             CanUseSlot(slot) ? IM_COL32_WHITE : IM_COL32(110, 110, 110, 255));
        if (item == ITEM_STICK || item == ITEM_NUT || item == ITEM_BOMB || item == ITEM_BOW ||
            item == ITEM_SLINGSHOT || item == ITEM_BOMBCHU || item == ITEM_BEAN) {
            const std::string ammo = std::to_string(gSaveContext.inventory.ammo[gItemSlots[item]]);
            RemixUi::Text(dl, 20 * unit,
                          ImVec2(q.x - 7 * unit - RemixUi::TextWidth(20 * unit, ammo.c_str()), q.y - 25 * unit),
                          kWhite, ammo);
        }
    }
    const int item = ItemInSlot(sItemCursor);
    std::string footer;
    if (item != ITEM_NONE) {
        footer = !CanUseSlot(sItemCursor)         ? "Cannot be used at this age"
                 : sItemCursor == SLOT_OCARINA    ? "D-pad Left takes it out"
                                                  : "A: put in the item box";
    }
    DrawDetail(dl, ImVec2(a.x + 680 * unit, a.y + 24 * unit), ImVec2(b.x - 24 * unit, b.y - 24 * unit), item, footer,
               unit);
}

void DrawEquipment(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    static const char* const kRows[4] = { "Sword", "Shield", "Tunic", "Boots" };
    const float cell = 100 * unit;
    for (int row = 0; row < 4; row++) {
        const float y = a.y + 34 * unit + row * (cell + 16 * unit);
        RemixUi::Text(dl, 25 * unit, ImVec2(a.x + 70 * unit, y + cell * 0.5f - 13 * unit), RemixUi::kGold, kRows[row]);
        for (int column = 0; column < 3; column++) {
            const ImVec2 p(a.x + 220 * unit + column * (cell + 22 * unit), y);
            const ImVec2 q(p.x + cell, p.y + cell);
            const bool cursor = sEquipCursor == row * 3 + column;
            Box(dl, p, q, cursor, unit);
            if (!Owns(row, column)) {
                continue;
            }
            Icon(dl, RemixUi::ItemIcon(EquipItem(row, column)), ImVec2(p.x + cell * 0.5f, p.y + cell * 0.5f),
                 cell * 0.74f, CanWear(row, column) ? IM_COL32_WHITE : IM_COL32(110, 110, 110, 255));
            if (CUR_EQUIP_VALUE(row) == column + 1) {
                dl->AddRect(ImVec2(p.x + 5 * unit, p.y + 5 * unit), ImVec2(q.x - 5 * unit, q.y - 5 * unit),
                            IM_COL32(255, 210, 70, 255), 3 * unit, 0, 4 * unit);
            }
        }
    }
    const int row = sEquipCursor / 3;
    const int column = sEquipCursor % 3;
    const bool owned = Owns(row, column);
    const std::string footer = !owned                             ? ""
                               : !CanWear(row, column)            ? "Cannot be used at this age"
                               : CUR_EQUIP_VALUE(row) == column + 1 ? "Equipped"
                                                                    : "A: equip";
    DrawDetail(dl, ImVec2(a.x + 640 * unit, a.y + 24 * unit), ImVec2(b.x - 24 * unit, b.y - 24 * unit),
               owned ? EquipItem(row, column) : ITEM_NONE, footer, unit);
}

void DrawCollection(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    const uint32_t quest = gSaveContext.inventory.questItems;

    // Medallions and stones around the Triforce
    const float leftX = a.x + 200 * unit;
    RemixUi::TextCentered(dl, 24 * unit, ImVec2(leftX, a.y + 38 * unit), RemixUi::kGold, "Medallions and Stones");
    RemixUi::Medallions(dl, ImVec2(leftX, a.y + 220 * unit), 135 * unit, quest);

    // Heart pieces and skulltulas
    const int pieces = (quest & 0xF0000000) >> 28;
    const float infoY = a.y + 420 * unit;
    RemixUi::Heart(dl, ImVec2(a.x + 80 * unit, infoY), 18 * unit, pieces / 4.0f);
    RemixUi::Text(dl, 23 * unit, ImVec2(a.x + 112 * unit, infoY - 12 * unit), kWhite,
                  "Heart Pieces  " + std::to_string(pieces) + " / 4");
    Icon(dl, RemixUi::QuestIcon(QUEST_SKULL_TOKEN), ImVec2(a.x + 80 * unit, infoY + 50 * unit), 42 * unit,
         gSaveContext.inventory.gsTokens > 0 ? IM_COL32_WHITE : IM_COL32(90, 90, 90, 255));
    RemixUi::Text(dl, 23 * unit, ImVec2(a.x + 112 * unit, infoY + 38 * unit), kWhite,
                  "Gold Skulltulas  " + std::to_string(gSaveContext.inventory.gsTokens));

    // Songs
    static const char* const kSongNames[12] = { "Minuet of Forest",  "Bolero of Fire",     "Serenade of Water",
                                                "Requiem of Spirit", "Nocturne of Shadow", "Prelude of Light",
                                                "Zelda's Lullaby",   "Epona's Song",       "Saria's Song",
                                                "Sun's Song",        "Song of Time",       "Song of Storms" };
    static const ImU32 kSongColors[12] = {
        IM_COL32(150, 255, 100, 255), IM_COL32(255, 90, 50, 255),   IM_COL32(100, 150, 255, 255),
        IM_COL32(255, 160, 40, 255),  IM_COL32(220, 110, 255, 255), IM_COL32(255, 240, 100, 255),
        IM_COL32(225, 120, 255, 255), IM_COL32(255, 195, 60, 255),  IM_COL32(127, 255, 137, 255),
        IM_COL32(255, 255, 90, 255),  IM_COL32(119, 236, 255, 255), IM_COL32(185, 185, 185, 255),
    };
    const float songX = a.x + 410 * unit;
    RemixUi::Text(dl, 24 * unit, ImVec2(songX, a.y + 26 * unit), RemixUi::kGold, "Songs");
    for (int i = 0; i < 12; i++) {
        // Melodies first, then the warp songs
        const int song = (i + 6) % 12;
        const bool known = CHECK_QUEST_ITEM(QUEST_SONG_MINUET + song) != 0;
        const float y = a.y + 76 * unit + i * 36 * unit;
        const ImU32 color = known ? kSongColors[song] : IM_COL32(80, 70, 55, 255);
        dl->AddCircleFilled(ImVec2(songX + 10 * unit, y + 4 * unit), 7 * unit, color, 16);
        dl->AddLine(ImVec2(songX + 16 * unit, y + 4 * unit), ImVec2(songX + 16 * unit, y - 14 * unit), color,
                    2.5f * unit);
        RemixUi::Text(dl, 20 * unit, ImVec2(songX + 30 * unit, y - 10 * unit), known ? RemixUi::kCream : RemixUi::kDim,
                      known ? kSongNames[song] : "- - - - -");
    }

    // Upgrades and keepsakes
    const float upX = a.x + 680 * unit;
    RemixUi::Text(dl, 24 * unit, ImVec2(upX, a.y + 26 * unit), RemixUi::kGold, "Upgrades");
    struct Upgrade {
        const char* name;
        int item;
    };
    std::vector<Upgrade> upgrades;
    const auto add = [&](int upg, int firstItem, const char* name) {
        const int value = CUR_UPG_VALUE(upg);
        if (value > 0) {
            upgrades.push_back({ name, firstItem + value - 1 });
        }
    };
    add(UPG_QUIVER, ITEM_QUIVER_30, "Quiver");
    add(UPG_BOMB_BAG, ITEM_BOMB_BAG_20, "Bomb Bag");
    add(UPG_BULLET_BAG, ITEM_BULLET_BAG_30, "Bullet Bag");
    add(UPG_STRENGTH, ITEM_BRACELET, "Strength");
    add(UPG_SCALE, ITEM_SCALE_SILVER, "Scale");
    add(UPG_WALLET, ITEM_WALLET_ADULT, "Wallet");
    int row = 0;
    const auto line = [&](ImTextureID tex, const std::string& name) {
        const float y = a.y + 90 * unit + row * 52 * unit;
        Icon(dl, tex, ImVec2(upX + 22 * unit, y), 42 * unit);
        RemixUi::Text(dl, 20 * unit, ImVec2(upX + 54 * unit, y - 10 * unit), RemixUi::kCream, name);
        row++;
    };
    for (const Upgrade& upgrade : upgrades) {
        line(RemixUi::ItemIcon(upgrade.item), upgrade.name);
    }
    if (CHECK_QUEST_ITEM(QUEST_STONE_OF_AGONY)) {
        line(RemixUi::QuestIcon(QUEST_STONE_OF_AGONY), "Stone of Agony");
    }
    if (CHECK_QUEST_ITEM(QUEST_GERUDO_CARD)) {
        line(RemixUi::QuestIcon(QUEST_GERUDO_CARD), "Gerudo's Card");
    }
    if (row == 0) {
        RemixUi::Text(dl, 20 * unit, ImVec2(upX, a.y + 78 * unit), RemixUi::kDim, "None yet");
    }
}

void DrawMap(ImDrawList* dl, PlayState* play, ImVec2 a, ImVec2 b, float unit) {
    const float cx = (a.x + b.x) * 0.5f;
    RemixUi::TextCentered(dl, 36 * unit, ImVec2(cx, a.y + 70 * unit), RemixUi::kGold,
                          SohUtils::GetSceneName(play->sceneNum));

    const int scene = play->sceneNum;
    const bool dungeon = scene >= SCENE_DEKU_TREE && scene <= SCENE_INSIDE_GANONS_CASTLE;
    if (dungeon) {
        const int index = gSaveContext.mapIndex;
        const struct {
            const char* name;
            int item;
            int flag;
        } things[3] = { { "Map", ITEM_DUNGEON_MAP, DUNGEON_MAP },
                        { "Compass", ITEM_COMPASS, DUNGEON_COMPASS },
                        { "Boss Key", ITEM_KEY_BOSS, DUNGEON_KEY_BOSS } };
        for (int i = 0; i < 3; i++) {
            const ImVec2 c(cx + (i - 1.5f) * 190 * unit + 40 * unit, a.y + 220 * unit);
            Box(dl, ImVec2(c.x - 60 * unit, c.y - 60 * unit), ImVec2(c.x + 60 * unit, c.y + 60 * unit), false, unit);
            const bool have = CHECK_DUNGEON_ITEM(things[i].flag, index) != 0;
            Icon(dl, RemixUi::ItemIcon(things[i].item), c, 80 * unit,
                 have ? IM_COL32_WHITE : IM_COL32(60, 60, 60, 160));
            RemixUi::TextCentered(dl, 20 * unit, ImVec2(c.x, c.y + 82 * unit), have ? RemixUi::kCream : RemixUi::kDim,
                                  things[i].name);
        }
        const ImVec2 c(cx + 1.5f * 190 * unit + 40 * unit, a.y + 220 * unit);
        Box(dl, ImVec2(c.x - 60 * unit, c.y - 60 * unit), ImVec2(c.x + 60 * unit, c.y + 60 * unit), false, unit);
        Icon(dl, RemixUi::ItemIcon(ITEM_KEY_SMALL), ImVec2(c.x, c.y - 12 * unit), 64 * unit);
        const int keys = std::max<int>(0, gSaveContext.inventory.dungeonKeys[index]);
        RemixUi::TextCentered(dl, 28 * unit, ImVec2(c.x, c.y + 38 * unit), kWhite, "x " + std::to_string(keys));
        RemixUi::TextCentered(dl, 20 * unit, ImVec2(c.x, c.y + 82 * unit), RemixUi::kCream, "Small Keys");
    }

    const ImVec2 p(cx - 160 * unit, a.y + 390 * unit);
    const ImVec2 q(cx + 160 * unit, p.y + 58 * unit);
    Box(dl, p, q, true, unit);
    Glyph(dl, ImVec2(p.x + 36 * unit, (p.y + q.y) * 0.5f), 14 * unit, "A");
    RemixUi::TextCentered(dl, 26 * unit, ImVec2(cx + 14 * unit, (p.y + q.y) * 0.5f), kWhite, "Open the map");
}

void DrawSystem(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    for (int i = 0; i < SYS_COUNT; i++) {
        const ImVec2 p(a.x + 60 * unit, a.y + 70 * unit + i * 82 * unit);
        const ImVec2 q(p.x + 340 * unit, p.y + 64 * unit);
        Box(dl, p, q, i == sSystemCursor, unit);
        RemixUi::TextCentered(dl, 28 * unit, ImVec2((p.x + q.x) * 0.5f, (p.y + q.y) * 0.5f), kWhite, kSystemNames[i]);
    }

    // What the buttons do
    const ImVec2 p(a.x + 450 * unit, a.y + 40 * unit);
    const ImVec2 q(b.x - 40 * unit, b.y - 40 * unit);
    RemixUi::Panel(dl, p, q, 14 * unit, RemixUi::kWood, RemixUi::kCardEdge, 2 * unit);
    RemixUi::TextCentered(dl, 26 * unit, ImVec2((p.x + q.x) * 0.5f, p.y + 30 * unit), RemixUi::kGold, "Controls");
    static const char* const kControls[][2] = {
        { "Item box button", "Use the item" },   { "L", "Choose the item" },
        { "Jump button", "Jump" },               { "A after rolling (hold)", "Sprint" },
        { "D-pad Up", "Child mask" },            { "D-pad Left", "Ocarina" },
        { "D-pad Right", "Navi" },               { "D-pad Down", "Change boots" },
        { "Mouse / right stick", "Aim, camera" }, { "Left click", "Use the item" },
        { "Right click", "Z-target" },
    };
    for (int i = 0; i < ARRAY_COUNT(kControls); i++) {
        const float y = p.y + 64 * unit + i * 34 * unit;
        RemixUi::Text(dl, 20 * unit, ImVec2(p.x + 36 * unit, y), RemixUi::kCream, kControls[i][0]);
        RemixUi::Text(dl, 20 * unit, ImVec2(p.x + 300 * unit, y), RemixUi::kDim, kControls[i][1]);
    }
}

void DrawConfirm(ImDrawList* dl, ImVec2 center, float unit) {
    static const char* const kQuestions[SYS_COUNT] = { "Save your game?", "Load a saved game?", "",
                                                       "Return to the title screen?" };
    RemixUi::Panel(dl, ImVec2(center.x - 260 * unit, center.y - 110 * unit),
                   ImVec2(center.x + 260 * unit, center.y + 110 * unit), 16 * unit, RemixUi::kWoodDark,
                   RemixUi::kGold, 3 * unit);
    RemixUi::TextCentered(dl, 28 * unit, ImVec2(center.x, center.y - 62 * unit), kWhite, kQuestions[sConfirm]);
    if (sConfirm != SYS_SAVE) {
        RemixUi::TextCentered(dl, 19 * unit, ImVec2(center.x, center.y - 26 * unit), RemixUi::kDim,
                              "Progress since your last save will be lost.");
    }
    for (int i = 0; i < 2; i++) {
        const float x = center.x + (i == 0 ? -110 : 110) * unit;
        const ImVec2 p(x - 80 * unit, center.y + 20 * unit);
        const ImVec2 q(x + 80 * unit, center.y + 74 * unit);
        Box(dl, p, q, sConfirmYes == (i == 0), unit);
        RemixUi::TextCentered(dl, 26 * unit, ImVec2(x, (p.y + q.y) * 0.5f), kWhite, i == 0 ? "Yes" : "No");
    }
}

// Hearts and magic on the left, the tabs in the middle and rupees on the right
void DrawTopBar(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    RemixUi::Hearts(dl, ImVec2(a.x + 4 * unit, a.y - 66 * unit), 9 * unit, gSaveContext.health,
                    gSaveContext.healthCapacity);
    if (gSaveContext.isMagicAcquired) {
        const float width = (gSaveContext.isDoubleMagicAcquired ? 170.0f : 85.0f) * unit;
        const ImVec2 m(a.x + 4 * unit, a.y - 24 * unit);
        dl->AddRectFilled(m, ImVec2(m.x + width, m.y + 10 * unit), IM_COL32(0, 0, 0, 220), 3 * unit);
        dl->AddRectFilled(m, ImVec2(m.x + width * std::min(1.0f, gSaveContext.magic / (width / unit / 85.0f * 48.0f)),
                                    m.y + 10 * unit),
                          IM_COL32(60, 200, 90, 255), 3 * unit);
    }

    const float cx = (a.x + b.x) * 0.5f;
    const float tabW = 132 * unit;
    for (int i = 0; i < TAB_COUNT; i++) {
        const float x = cx + (i - 2) * tabW;
        const ImVec2 p(x - tabW * 0.5f + 3 * unit, a.y - 50 * unit);
        const ImVec2 q(x + tabW * 0.5f - 3 * unit, a.y - 8 * unit);
        Box(dl, p, q, i == sTab, unit);
        RemixUi::TextCentered(dl, 21 * unit, ImVec2(x, (p.y + q.y) * 0.5f), i == sTab ? kWhite : RemixUi::kDim,
                              kTabNames[i]);
    }
    Glyph(dl, ImVec2(cx - 2.5f * tabW - 16 * unit, a.y - 29 * unit), 13 * unit, "L");
    Glyph(dl, ImVec2(cx + 2.5f * tabW + 16 * unit, a.y - 29 * unit), 13 * unit, "R");

    static const int kWallet[4] = { 99, 200, 500, 999 };
    const std::string rupees = std::to_string(gSaveContext.rupees) + " / " +
                               std::to_string(kWallet[std::clamp<int>(CUR_UPG_VALUE(UPG_WALLET), 0, 3)]);
    const float w = RemixUi::TextWidth(24 * unit, rupees.c_str());
    RemixUi::Text(dl, 24 * unit, ImVec2(b.x - w - 4 * unit, a.y - 41 * unit), kWhite, rupees);
    const ImVec2 gem(b.x - w - 24 * unit, a.y - 29 * unit);
    dl->AddQuadFilled(ImVec2(gem.x, gem.y - 13 * unit), ImVec2(gem.x + 8 * unit, gem.y),
                      ImVec2(gem.x, gem.y + 13 * unit), ImVec2(gem.x - 8 * unit, gem.y),
                      IM_COL32(70, 220, 100, 255));
}

} // namespace

extern "C" int RemixPauseMenu_TryOpen(PlayState* play) {
    if (!CVarGetInteger(CVAR_ENHANCEMENT("RemixPauseMenu"), 1)) {
        return 0;
    }
    sOpen = true;
    sConfirm = -1;
    sNoticeFrames = 0;
    sHoldFrames = 1; // a stick that is already tilted does not move the cursor
    Audio_SetVolScale(0, 0x7F, 0x30, 10);
    Sfx(NA_SE_SY_WIN_OPEN);
    return 1;
}

extern "C" int RemixPauseMenu_TakeClassicMap(void) {
    const int asked = sClassicMap ? 1 : 0;
    sClassicMap = false;
    return asked;
}

extern "C" int RemixPauseMenu_IsOpen(void) {
    return sOpen ? 1 : 0;
}

extern "C" int RemixPauseMenu_Update(PlayState* play) {
    if (!sOpen) {
        return 0;
    }
    Input* in = &play->state.input[0];
    if (sNoticeFrames > 0) {
        sNoticeFrames--;
    }
    int dx, dy;
    ReadDirection(in, dx, dy);

    if (sConfirm >= 0) {
        if (dx != 0) {
            sConfirmYes = dx < 0;
            Sfx(NA_SE_SY_CURSOR);
        }
        const bool accept = CHECK_BTN_ALL(in->press.button, BTN_A);
        if (accept || CHECK_BTN_ALL(in->press.button, BTN_B)) {
            const int entry = sConfirm;
            sConfirm = -1;
            if (accept && sConfirmYes) {
                RunSystemEntry(play, entry);
            } else {
                Sfx(NA_SE_SY_CANCEL);
            }
        }
        return 1;
    }

    if (CHECK_BTN_ALL(in->press.button, BTN_START) || CHECK_BTN_ALL(in->press.button, BTN_B)) {
        Close(play);
        return 1;
    }
    if (CHECK_BTN_ALL(in->press.button, BTN_L) || CHECK_BTN_ALL(in->press.button, BTN_R)) {
        sTab = (sTab + (CHECK_BTN_ALL(in->press.button, BTN_R) ? 1 : -1) + TAB_COUNT) % TAB_COUNT;
        sNoticeFrames = 0;
        Sfx(NA_SE_SY_CURSOR);
        return 1;
    }

    const bool accept = CHECK_BTN_ALL(in->press.button, BTN_A);
    switch (sTab) {
        case TAB_INVENTORY:
            if (dx != 0 || dy != 0) {
                const int column = (sItemCursor % 6 + dx + 6) % 6;
                const int row = (sItemCursor / 6 + dy + 4) % 4;
                sItemCursor = row * 6 + column;
                Sfx(NA_SE_SY_CURSOR);
            }
            if (accept) {
                const int item = ItemInSlot(sItemCursor);
                if (item != ITEM_NONE && CanUseSlot(sItemCursor) && sItemCursor != SLOT_OCARINA &&
                    !(sItemCursor == SLOT_TRADE_CHILD && item >= ITEM_MASK_KEATON && item <= ITEM_MASK_TRUTH)) {
                    RemixItemSelector_PutInBox(play, item, sItemCursor);
                    Notice("Put in the item box.");
                } else {
                    Sfx(NA_SE_SY_ERROR);
                }
            }
            break;
        case TAB_EQUIPMENT: {
            if (dx != 0 || dy != 0) {
                const int column = (sEquipCursor % 3 + dx + 3) % 3;
                const int row = (sEquipCursor / 3 + dy + 4) % 4;
                sEquipCursor = row * 3 + column;
                Sfx(NA_SE_SY_CURSOR);
            }
            if (accept) {
                const int row = sEquipCursor / 3;
                const int column = sEquipCursor % 3;
                if (Owns(row, column) && CanWear(row, column)) {
                    Equip(play, row, column);
                    Sfx(NA_SE_SY_DECIDE);
                } else {
                    Sfx(NA_SE_SY_ERROR);
                }
            }
            break;
        }
        case TAB_MAP:
            if (accept) {
                sClassicMap = true;
                Close(play);
            }
            break;
        case TAB_SYSTEM:
            UpdateSystem(play, in, dy);
            break;
        default:
            break;
    }
    return 1;
}

void RemixPauseMenu_Draw() {
    if (!sOpen || gPlayState == nullptr || gSaveContext.gameMode != 0) {
        sOpen = false;
        return;
    }
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList(vp);
    // Fits narrow windows too
    const float unit = std::min(vp->Size.y / 720.0f, vp->Size.x / 1100.0f);
    const float cx = vp->Pos.x + vp->Size.x * 0.5f;
    const float cy = vp->Pos.y + vp->Size.y * 0.5f;
    const ImVec2 a(cx - 520 * unit, cy - 256 * unit);
    const ImVec2 b(cx + 520 * unit, cy + 284 * unit);

    dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(14, 9, 6, 215));
    DrawTopBar(dl, a, b, unit);
    RemixUi::Panel(dl, a, b, 20 * unit, RemixUi::kWoodDark, RemixUi::kCardEdge, 3 * unit);

    switch (sTab) {
        case TAB_COLLECTION:
            DrawCollection(dl, a, b, unit);
            break;
        case TAB_EQUIPMENT:
            DrawEquipment(dl, a, b, unit);
            break;
        case TAB_INVENTORY:
            DrawInventory(dl, a, b, unit);
            break;
        case TAB_MAP:
            DrawMap(dl, gPlayState, a, b, unit);
            break;
        default:
            DrawSystem(dl, a, b, unit);
            break;
    }

    // Hints
    const float hintY = b.y + 30 * unit;
    Glyph(dl, ImVec2(b.x - 14 * unit, hintY), 12 * unit, "B");
    RemixUi::Text(dl, 21 * unit, ImVec2(b.x - 34 * unit - RemixUi::TextWidth(21 * unit, "Back"), hintY - 10 * unit),
                  kWhite, "Back");
    if (sNoticeFrames > 0) {
        RemixUi::TextCentered(dl, 24 * unit, ImVec2(cx, hintY), RemixUi::kGold, sNotice);
    }
    if (sConfirm >= 0) {
        DrawConfirm(dl, ImVec2(cx, cy), unit);
    }
}
