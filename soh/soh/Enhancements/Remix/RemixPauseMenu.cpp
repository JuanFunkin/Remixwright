#include "RemixPauseMenu.h"
#include "RemixFileSelect.h"
#include "soh/Enhancements/Remix/RemixMasks.h"
#include "RemixItemSelector.h"
#include "RemixMapView.h"
#include "RemixUi.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>
#include <functional>

#include <libultraship/bridge/consolevariablebridge.h>
#include <ship/Context.h>
#include <ship/window/Window.h>
#include <ship/window/gui/Gui.h>
#include <libultraship/bridge/gfxbridge.h>
#include <fast/Fast3dWindow.h>
#include <fast/interpreter.h>
#include <fast/backends/gfx_rendering_api.h>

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
u32 func_80091738(PlayState* play, u8* segment, SkelAnime* skelAnime);
void Player_DrawRemixPause(PlayState* play, u8* segment, SkelAnime* skelAnime, s32 frameBuffer, s32 frame, s16 yaw,
                           s32 width, s32 height);
}

namespace {

enum Tab { TAB_COLLECTION, TAB_EQUIPMENT, TAB_MASKS, TAB_INVENTORY, TAB_MAP, TAB_SYSTEM, TAB_COUNT };
const char* const kTabNames[TAB_COUNT] = { "Collection", "Equipment", "Masks", "Inventory", "Map", "System" };

enum SystemEntry { SYS_SAVE, SYS_LOAD, SYS_OPTIONS, SYS_TITLE, SYS_COUNT };
const char* const kSystemNames[SYS_COUNT] = { "Save", "Load", "Options", "Title Screen" };

// The outline of a slot, as the remake draws them
enum Shape { SQUARE, TALL_HEX, FLAT_HEX, ARROW_SLOT, OCTAGON, SLANT, ROUND };

enum CellKind {
    CELL_ITEM,    // a: inventory slot
    CELL_EQUIP,   // a: row (equipment type), b: column
    CELL_MASK,    // a: mask item
    CELL_QUEST,   // a: quest item of the collection
    CELL_UPGRADE, // a: upgrade type
    CELL_SKULL,
    CELL_HEART,
    CELL_SYSTEM, // a: system entry
};

// One thing the cursor can stand on. Positions are those of a 1600 x 900 screen, by the centre.
struct Cell {
    CellKind kind;
    float x, y, w, h;
    Shape shape;
    int a = 0;
    int b = 0;
};

bool sOpen = false;
int sTab = TAB_INVENTORY;
int sCursor[TAB_COUNT] = {};
int sCollectionPage = 0;
int sConfirm = -1; // system entry waiting for a yes
bool sConfirmYes = false;
int sHoldFrames = 0;
std::string sNotice;
int sNoticeFrames = 0;

// ---- Animation ----
// Times are those of ImGui::GetTime, so everything moves at the frame rate of the screen, not at that of the game

double sOpenedAt = 0;   // when the menu came up
double sClosedAt = -10; // when it was closed: it fades away for a moment after that
double sTabAt = 0;      // when the tab changed
double sMoveAt = 0;     // when the cursor moved
double sChoseAt = -10;  // when A did something
int sTabFrom = 1;       // side the new tab comes in from
float sFlagX = -1;      // where the red flag of the tabs is, on its way to the tab
float sGlide[4];        // the white frame of the cursor, on its way to the slot: x, y, w, h
bool sGlideSet = false;

const float kCloseTime = 0.16f;

// ---- Link on the Equipment tab ----

// The picture has the proportions of the oval it is shown in
const int kLinkWidth = 196;
const int kLinkHeight = 252;
int sLinkBuffer = -1;
bool sLinkReady = false;
float sLinkFrame = 0;
s16 sLinkYaw = 0;
alignas(16) u8 sLinkMemory[0x20000];

float Since(double when) {
    return static_cast<float>(ImGui::GetTime() - when);
}

// 0 to 1 over `time` seconds, fast at first
float Ease(double since, float time) {
    const float t = std::clamp(Since(since) / time, 0.0f, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

// The same, going a little past the end and coming back
float Bounce(double since, float time) {
    const float t = std::clamp(Since(since) / time, 0.0f, 1.0f) - 1.0f;
    return 1.0f + t * t * (2.7f * t + 1.7f);
}

float Wave(float speed, float phase = 0.0f) {
    return std::sin(static_cast<float>(ImGui::GetTime()) * speed + phase);
}

// Fraction of the way to a target to cover this frame
float Follow(float speed) {
    return 1.0f - std::exp(-ImGui::GetIO().DeltaTime * speed);
}

void Sfx(u16 id) {
    Audio_PlaySfxGeneral(id, &gSfxDefaultPos, 4, &gSfxDefaultFreqAndVolScale, &gSfxDefaultFreqAndVolScale,
                         &gSfxDefaultReverb);
}

void Notice(const std::string& text) {
    sNotice = text;
    sNoticeFrames = 50;
}

void Close(PlayState* play) {
    sClosedAt = ImGui::GetTime();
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

bool IsMask(int item) {
    return item >= ITEM_MASK_KEATON && item <= ITEM_MASK_TRUTH;
}

// Once the Happy Mask Shop is paid off any mask can be chosen. Before that only the one Link carries, or every one
// he has borrowed with Carry All Masks.
bool HasMask(int mask) {
    if (!IS_RANDO && Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_BUNNY_HOOD_FEE)) {
        return true;
    }
    if (RemixMasks_Enabled()) {
        return RemixMasks_Has(mask);
    }
    return gSaveContext.inventory.items[SLOT_TRADE_CHILD] == mask;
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

const char* const kSongNames[12] = { "Minuet of Forest",  "Bolero of Fire",     "Serenade of Water",
                                     "Requiem of Spirit", "Nocturne of Shadow", "Prelude of Light",
                                     "Zelda's Lullaby",   "Epona's Song",       "Saria's Song",
                                     "Sun's Song",        "Song of Time",       "Song of Storms" };

ImU32 SongColor(int song) {
    static const ImU32 kColors[12] = {
        IM_COL32(150, 255, 100, 255), IM_COL32(255, 90, 50, 255),   IM_COL32(100, 150, 255, 255),
        IM_COL32(255, 160, 40, 255),  IM_COL32(220, 110, 255, 255), IM_COL32(255, 240, 100, 255),
        IM_COL32(225, 120, 255, 255), IM_COL32(255, 195, 60, 255),  IM_COL32(127, 255, 137, 255),
        IM_COL32(255, 255, 90, 255),  IM_COL32(119, 236, 255, 255), IM_COL32(215, 215, 215, 255),
    };
    return kColors[song];
}

struct QuestText {
    int quest;
    const char* name;
    const char* text;
};

const QuestText kQuestTexts[] = {
    { QUEST_KOKIRI_EMERALD, "Kokiri's Emerald", "The Spiritual Stone of the Forest." },
    { QUEST_GORON_RUBY, "Goron's Ruby", "The Spiritual Stone of Fire." },
    { QUEST_ZORA_SAPPHIRE, "Zora's Sapphire", "The Spiritual Stone of Water." },
    { QUEST_MEDALLION_LIGHT, "Light Medallion", "The power of the Sage of Light." },
    { QUEST_MEDALLION_FOREST, "Forest Medallion", "The power of the Sage of the Forest." },
    { QUEST_MEDALLION_FIRE, "Fire Medallion", "The power of the Sage of Fire." },
    { QUEST_MEDALLION_WATER, "Water Medallion", "The power of the Sage of Water." },
    { QUEST_MEDALLION_SPIRIT, "Spirit Medallion", "The power of the Sage of Spirit." },
    { QUEST_MEDALLION_SHADOW, "Shadow Medallion", "The power of the Sage of Shadow." },
    { QUEST_STONE_OF_AGONY, "Stone of Agony", "It rumbles when a secret is near." },
    { QUEST_GERUDO_CARD, "Gerudo's Card", "Proof that the Gerudo accept you." },
};

// The item that stands for the current level of an upgrade
int UpgradeItem(int upg) {
    const int value = CUR_UPG_VALUE(upg);
    if (value <= 0) {
        return ITEM_NONE;
    }
    switch (upg) {
        case UPG_QUIVER:
            return ITEM_QUIVER_30 + value - 1;
        case UPG_BOMB_BAG:
            return ITEM_BOMB_BAG_20 + value - 1;
        case UPG_BULLET_BAG:
            return ITEM_BULLET_BAG_30 + value - 1;
        case UPG_STRENGTH:
            return ITEM_BRACELET + value - 1;
        case UPG_SCALE:
            return ITEM_SCALE_SILVER + value - 1;
        case UPG_WALLET:
            return ITEM_WALLET_ADULT + value - 1;
        default:
            return ITEM_NONE;
    }
}

// ---- The layout of each tab ----

std::vector<Cell> Cells() {
    std::vector<Cell> cells;
    auto add = [&](CellKind kind, float x, float y, float w, float h, Shape shape, int a = 0, int b = 0) {
        cells.push_back({ kind, x, y, w, h, shape, a, b });
    };

    switch (sTab) {
        case TAB_INVENTORY: {
            // Each item has its own place and outline
            static const struct {
                int slot;
                float x, y, w, h;
                Shape shape;
            } kSlots[24] = {
                { SLOT_STICK, 150, 250, 108, 200, SLANT },    { SLOT_SLINGSHOT, 274, 214, 104, 128, SLANT },
                { SLOT_BOW, 514, 240, 190, 190, OCTAGON },    { SLOT_HAMMER, 745, 265, 190, 250, OCTAGON },
                { SLOT_BEAN, 141, 418, 112, 82, SQUARE },     { SLOT_BOOMERANG, 284, 383, 98, 148, ARROW_SLOT },
                { SLOT_ARROW_FIRE, 515, 383, 188, 60, FLAT_HEX },
                { SLOT_ARROW_ICE, 515, 462, 188, 60, FLAT_HEX },
                { SLOT_ARROW_LIGHT, 515, 541, 188, 60, FLAT_HEX },
                { SLOT_HOOKSHOT, 748, 495, 170, 140, OCTAGON },
                { SLOT_BOMB, 141, 566, 102, 102, SQUARE },    { SLOT_BOMBCHU, 288, 566, 102, 102, SQUARE },
                { SLOT_NUT, 142, 700, 108, 96, FLAT_HEX },    { SLOT_LENS, 276, 700, 108, 96, FLAT_HEX },
                { SLOT_DINS_FIRE, 410, 686, 108, 134, TALL_HEX },
                { SLOT_FARORES_WIND, 542, 686, 108, 134, TALL_HEX },
                { SLOT_NAYRUS_LOVE, 673, 686, 108, 134, TALL_HEX },
                { SLOT_OCARINA, 794, 686, 92, 96, SQUARE },
                { SLOT_BOTTLE_1, 141, 824, 100, 100, SQUARE }, { SLOT_BOTTLE_2, 272, 824, 100, 100, SQUARE },
                { SLOT_BOTTLE_3, 405, 824, 100, 100, SQUARE }, { SLOT_BOTTLE_4, 537, 824, 100, 100, SQUARE },
                { SLOT_TRADE_ADULT, 668, 824, 100, 100, SQUARE }, { SLOT_TRADE_CHILD, 795, 824, 100, 100, TALL_HEX },
            };
            for (const auto& s : kSlots) {
                add(CELL_ITEM, s.x, s.y, s.w, s.h, s.shape, s.slot);
            }
            break;
        }
        case TAB_EQUIPMENT: {
            // Swords, shields and tunics on the right, boots and the upgrades of the body on the left
            for (int column = 0; column < 3; column++) {
                const float x = 1186.0f + column * 149.0f;
                add(CELL_EQUIP, x, 305, 116, 224, SQUARE, EQUIP_TYPE_SWORD, column);
                add(CELL_EQUIP, x, 540, 132, 168, TALL_HEX, EQUIP_TYPE_SHIELD, column);
                add(CELL_EQUIP, x, 742, 136, 156, SQUARE, EQUIP_TYPE_TUNIC, column);
            }
            add(CELL_EQUIP, 146, 620, 140, 152, TALL_HEX, EQUIP_TYPE_BOOTS, 0);
            add(CELL_EQUIP, 330, 620, 140, 152, SQUARE, EQUIP_TYPE_BOOTS, 1);
            add(CELL_EQUIP, 238, 788, 140, 140, TALL_HEX, EQUIP_TYPE_BOOTS, 2);
            add(CELL_UPGRADE, 146, 390, 140, 152, TALL_HEX, UPG_STRENGTH);
            add(CELL_UPGRADE, 330, 390, 140, 152, SQUARE, UPG_SCALE);
            break;
        }
        case TAB_MASKS:
            for (int i = 0; i < 8; i++) {
                add(CELL_MASK, 165.0f + (i % 4) * 192.0f, 360.0f + (i / 4) * 230.0f, 160, 188, TALL_HEX,
                    ITEM_MASK_KEATON + i);
            }
            break;
        case TAB_COLLECTION:
            if (sCollectionPage == 0) {
                add(CELL_SKULL, 868, 275, 184, 200, TALL_HEX);
                add(CELL_HEART, 1122, 275, 184, 200, TALL_HEX);
                add(CELL_QUEST, 868, 545, 232, 170, FLAT_HEX, QUEST_STONE_OF_AGONY);
                add(CELL_QUEST, 868, 748, 232, 170, FLAT_HEX, QUEST_GERUDO_CARD);
                add(CELL_QUEST, 1127, 480, 170, 130, FLAT_HEX, QUEST_KOKIRI_EMERALD);
                add(CELL_QUEST, 1127, 628, 170, 130, FLAT_HEX, QUEST_GORON_RUBY);
                add(CELL_QUEST, 1127, 776, 170, 130, FLAT_HEX, QUEST_ZORA_SAPPHIRE);
                add(CELL_UPGRADE, 1340, 235, 122, 126, TALL_HEX, UPG_WALLET);
                add(CELL_UPGRADE, 1340, 400, 122, 126, TALL_HEX, UPG_STRENGTH);
                add(CELL_UPGRADE, 1340, 565, 122, 126, TALL_HEX, UPG_SCALE);
                add(CELL_UPGRADE, 1490, 300, 100, 108, ROUND, UPG_QUIVER);
                add(CELL_UPGRADE, 1490, 440, 100, 108, ROUND, UPG_BOMB_BAG);
                add(CELL_UPGRADE, 1490, 580, 100, 108, ROUND, UPG_BULLET_BAG);
            } else {
                // Second page: the medallions in their circle and the songs
                static const int kMedallions[6] = { QUEST_MEDALLION_LIGHT,  QUEST_MEDALLION_FOREST,
                                                    QUEST_MEDALLION_FIRE,   QUEST_MEDALLION_WATER,
                                                    QUEST_MEDALLION_SPIRIT, QUEST_MEDALLION_SHADOW };
                for (int i = 0; i < 6; i++) {
                    const float angle = -1.5707963f + i * 1.0471976f;
                    add(CELL_QUEST, 990 + std::cos(angle) * 170.0f, 430 + std::sin(angle) * 170.0f, 112, 122, TALL_HEX,
                        kMedallions[i]);
                }
                for (int i = 0; i < 12; i++) {
                    // Melodies in the first column, warp songs in the second
                    const int song = (i + 6) % 12;
                    add(CELL_QUEST, 1300.0f + (i / 6) * 150.0f, 215.0f + (i % 6) * 112.0f, 100, 96, FLAT_HEX,
                        QUEST_SONG_MINUET + song);
                }
            }
            break;
        case TAB_SYSTEM: {
            static const float kY[SYS_COUNT] = { 310, 390, 510, 665 };
            for (int i = 0; i < SYS_COUNT; i++) {
                add(CELL_SYSTEM, 246, kY[i], 280, 62, SQUARE, i);
            }
            break;
        }
        default:
            break;
    }
    return cells;
}

int Cursor(const std::vector<Cell>& cells) {
    return cells.empty() ? 0 : std::clamp(sCursor[sTab], 0, static_cast<int>(cells.size()) - 1);
}

// The nearest slot in a direction, or -1
int Neighbour(const std::vector<Cell>& cells, int from, int dx, int dy) {
    int best = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < static_cast<int>(cells.size()); i++) {
        const float ox = cells[i].x - cells[from].x;
        const float oy = cells[i].y - cells[from].y;
        const float ahead = ox * dx + oy * dy;
        const float aside = std::fabs(ox * dy) + std::fabs(oy * dx);
        if (i == from || ahead < 20.0f || aside > ahead * 2.5f + 60.0f) {
            continue;
        }
        const float score = ahead + aside * 2.2f;
        if (score < bestScore) {
            bestScore = score;
            best = i;
        }
    }
    return best;
}

// ---- What is said about the thing under the cursor ----

struct Info {
    bool owned = false;
    std::string name;
    std::string text;
    std::string tag;    // small label under the text
    std::string action; // what A does, shown at the bottom
};

Info Describe(const Cell& cell) {
    Info info;
    switch (cell.kind) {
        case CELL_ITEM: {
            const int item = ItemInSlot(cell.a);
            if (item == ITEM_NONE) {
                break;
            }
            info.owned = true;
            info.name = SohUtils::GetItemName(item);
            info.text = Describe(item);
            if (!CanUseSlot(cell.a)) {
                info.tag = gSlotAgeReqs[cell.a] == LINK_AGE_CHILD ? "For children" : "For adults";
            } else if (cell.a == SLOT_OCARINA) {
                info.tag = "D-pad Left takes it out";
            } else if (cell.a != SLOT_TRADE_CHILD || !IsMask(item)) {
                info.action = "Select";
            }
            break;
        }
        case CELL_EQUIP:
            if (!Owns(cell.a, cell.b)) {
                break;
            }
            info.owned = true;
            info.name = SohUtils::GetItemName(EquipItem(cell.a, cell.b));
            info.text = Describe(EquipItem(cell.a, cell.b));
            if (!CanWear(cell.a, cell.b)) {
                info.tag = gEquipAgeReqs[cell.a][cell.b + 1] == LINK_AGE_CHILD ? "For children" : "For adults";
            } else if (CUR_EQUIP_VALUE(cell.a) == cell.b + 1) {
                info.tag = "Equipped";
            } else {
                info.action = "Equip";
            }
            break;
        case CELL_MASK:
            if (!HasMask(cell.a)) {
                break;
            }
            info.owned = true;
            info.name = SohUtils::GetItemName(cell.a);
            info.text = "Wear it from the D-pad, Up.";
            if (!LINK_IS_CHILD) {
                info.tag = "For children";
            } else if (gSaveContext.inventory.items[SLOT_TRADE_CHILD] == cell.a) {
                info.tag = "Selected";
            } else {
                info.action = "Select";
            }
            break;
        case CELL_UPGRADE: {
            const int item = UpgradeItem(cell.a);
            if (item != ITEM_NONE) {
                info.owned = true;
                info.name = SohUtils::GetItemName(item);
                info.text = cell.a == UPG_WALLET     ? "Holds more rupees."
                            : cell.a == UPG_STRENGTH ? "Lets you lift heavier things."
                            : cell.a == UPG_SCALE    ? "Lets you dive deeper."
                            : cell.a == UPG_QUIVER   ? "Holds your arrows."
                            : cell.a == UPG_BOMB_BAG ? "Holds your bombs."
                                                     : "Holds your seeds.";
            }
            break;
        }
        case CELL_QUEST:
            if (!CHECK_QUEST_ITEM(cell.a)) {
                break;
            }
            info.owned = true;
            if (cell.a >= QUEST_SONG_MINUET && cell.a <= QUEST_SONG_STORMS) {
                info.name = kSongNames[cell.a - QUEST_SONG_MINUET];
                info.text = "Press Z while you hold the ocarina to see its notes.";
            }
            for (const QuestText& q : kQuestTexts) {
                if (q.quest == cell.a) {
                    info.name = q.name;
                    info.text = q.text;
                }
            }
            break;
        case CELL_SKULL:
            info.owned = gSaveContext.inventory.gsTokens > 0;
            info.name = "Gold Skulltula Tokens";
            info.text = "You have " + std::to_string(gSaveContext.inventory.gsTokens) + " of 100.";
            break;
        case CELL_HEART: {
            const int pieces = (gSaveContext.inventory.questItems & 0xF0000000) >> 28;
            info.owned = true;
            info.name = "Pieces of Heart";
            info.text = std::to_string(pieces) + " of 4. Four make a new Heart Container.";
            break;
        }
        default:
            break;
    }
    return info;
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

// A on the thing under the cursor
void Choose(PlayState* play, const Cell& cell) {
    const Info info = Describe(cell);
    switch (cell.kind) {
        case CELL_ITEM:
            if (info.action.empty()) {
                Sfx(NA_SE_SY_ERROR);
            } else {
                RemixItemSelector_PutInBox(play, ItemInSlot(cell.a), cell.a);
                Notice("Put in the item box.");
            }
            break;
        case CELL_EQUIP:
            if (info.action.empty()) {
                Sfx(NA_SE_SY_ERROR);
            } else {
                Equip(play, cell.a, cell.b);
                Sfx(NA_SE_SY_DECIDE);
            }
            break;
        case CELL_MASK:
            if (info.action.empty()) {
                Sfx(NA_SE_SY_ERROR);
            } else {
                // The D-pad follows the trade slot
                gSaveContext.inventory.items[SLOT_TRADE_CHILD] = static_cast<u8>(cell.a);
                Sfx(NA_SE_SY_DECIDE);
            }
            break;
        case CELL_SYSTEM:
            Sfx(NA_SE_SY_DECIDE);
            if (cell.a == SYS_OPTIONS) {
                auto menu = Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenu();
                if (menu != nullptr) {
                    menu->Show();
                }
            } else {
                sConfirm = cell.a;
                sConfirmYes = cell.a == SYS_SAVE;
            }
            break;
        default:
            break;
    }
}

// ---- Drawing ----

const ImU32 kWhite = IM_COL32(255, 255, 255, 255);
const ImU32 kCream = IM_COL32(245, 236, 214, 255);
const ImU32 kFaded = IM_COL32(170, 150, 118, 255);
const ImU32 kGoldFill = IM_COL32(146, 108, 28, 255);

struct Canvas {
    ImDrawList* dl;
    ImVec2 origin; // of the 1600 x 900 layout
    float u;       // size of one of its pixels
    ImVec2 min, max; // the whole screen

    ImVec2 P(float x, float y) const {
        return ImVec2(origin.x + x * u, origin.y + y * u);
    }
    void Rect(float x0, float y0, float x1, float y1, ImU32 color, float round = 0) const {
        dl->AddRectFilled(P(x0, y0), P(x1, y1), color, round * u);
    }
    void Line(float x0, float y0, float x1, float y1, ImU32 color, float width) const {
        dl->AddLine(P(x0, y0), P(x1, y1), color, width * u);
    }
    void Text(float size, float x, float y, ImU32 color, const std::string& text) const {
        RemixUi::Text(dl, size * u, P(x, y), color, text);
    }
    void Centered(float size, float x, float y, ImU32 color, const std::string& text) const {
        RemixUi::TextCentered(dl, size * u, P(x, y), color, text);
    }
    // Dark lettering on parchment, without the shadow
    void Ink(float size, float x, float y, ImU32 color, const std::string& text) const {
        dl->AddText(RemixUi::Font(), size * u, P(x, y), color, text.c_str());
    }
    float Width(float size, const std::string& text) const {
        return RemixUi::TextWidth(size, text.c_str());
    }
    void Icon(ImTextureID tex, float x, float y, float size, ImU32 tint = IM_COL32_WHITE) const {
        if (tex != nullptr) {
            dl->AddImage(tex, P(x - size * 0.5f, y - size * 0.5f), P(x + size * 0.5f, y + size * 0.5f), ImVec2(0, 0),
                         ImVec2(1, 1), tint);
        }
    }
};

// A curl like the ones on the remake's borders
void Spiral(const Canvas& c, float x, float y, float radius, float turn, ImU32 color, float width) {
    ImVec2 points[40];
    for (int i = 0; i < 40; i++) {
        const float t = i / 39.0f;
        const float angle = turn * (t * 11.0f);
        const float r = radius * (1.0f - t * 0.82f);
        points[i] = c.P(x + std::cos(angle) * r, y + std::sin(angle) * r);
    }
    c.dl->AddPolyline(points, 40, color, 0, width * c.u);
}

// Faint carvings on the wooden panels
void Carvings(const Canvas& c, float x0, float y0, float x1, float y1) {
    for (float y = y0 + 80; y < y1 - 40; y += 190) {
        int i = 0;
        for (float x = x0 + 70; x < x1 - 40; x += 170, i++) {
            Spiral(c, x, y + (i % 2) * 60, 46, (i % 2) ? 1.0f : -1.0f, IM_COL32(230, 190, 120, 12), 9);
        }
    }
}

int ShapePoints(const Canvas& c, const Cell& cell, float grow, ImVec2* out) {
    const float x = cell.x, y = cell.y;
    const float hw = cell.w * 0.5f + grow, hh = cell.h * 0.5f + grow;
    int n = 0;
    auto add = [&](float px, float py) { out[n++] = c.P(x + px, y + py); };
    switch (cell.shape) {
        case SQUARE: {
            const float k = 7;
            add(-hw + k, -hh), add(hw - k, -hh), add(hw, -hh + k), add(hw, hh - k);
            add(hw - k, hh), add(-hw + k, hh), add(-hw, hh - k), add(-hw, -hh + k);
            break;
        }
        case TALL_HEX:
            add(0, -hh), add(hw, -hh * 0.6f), add(hw, hh * 0.6f), add(0, hh), add(-hw, hh * 0.6f),
                add(-hw, -hh * 0.6f);
            break;
        case FLAT_HEX: {
            const float k = std::min(hh * 0.75f, hw * 0.4f);
            add(-hw + k, -hh), add(hw - k, -hh), add(hw, 0), add(hw - k, hh), add(-hw + k, hh), add(-hw, 0);
            break;
        }
        case ARROW_SLOT:
            add(-hw, -hh), add(hw * 0.35f, -hh), add(hw, 0), add(hw * 0.35f, hh), add(-hw, hh), add(-hw * 0.45f, 0);
            break;
        case OCTAGON: {
            const float k = std::min(hw, hh) * 0.28f;
            add(-hw + k, -hh), add(hw - k, -hh), add(hw, -hh + k), add(hw, hh - k);
            add(hw - k, hh), add(-hw + k, hh), add(-hw, hh - k), add(-hw, -hh + k);
            break;
        }
        case SLANT:
            add(-hw * 0.65f, -hh), add(hw, -hh), add(hw * 0.8f, hh), add(-hw, hh);
            break;
        case ROUND:
            for (int i = 0; i < 8; i++) {
                const float a = 0.3926991f + i * 0.7853982f;
                add(std::cos(a) * hw * 1.08f, std::sin(a) * hh * 1.08f);
            }
            break;
    }
    return n;
}

void DrawSlot(const Canvas& c, const Cell& cell, bool gold) {
    ImVec2 points[12];
    int n = ShapePoints(c, cell, 0, points);
    // The arrow outline is not convex, the others are
    const ImU32 fill = gold ? kGoldFill : IM_COL32(24, 16, 10, 225);
    if (cell.shape == ARROW_SLOT) {
        c.dl->AddConcavePolyFilled(points, n, fill);
    } else {
        c.dl->AddConvexPolyFilled(points, n, fill);
    }
    c.dl->AddPolyline(points, n, IM_COL32(92, 70, 44, 255), ImDrawFlags_Closed, 3 * c.u);
}

// The white frame with its glow: it slides to the slot under the cursor and breathes
void DrawCursorFrame(const Canvas& c, const Cell& target) {
    const float goal[4] = { target.x, target.y, target.w, target.h };
    for (int i = 0; i < 4; i++) {
        sGlide[i] = sGlideSet ? sGlide[i] + (goal[i] - sGlide[i]) * Follow(20.0f) : goal[i];
    }
    sGlideSet = true;
    Cell cell = target;
    cell.x = sGlide[0];
    cell.y = sGlide[1];
    cell.w = sGlide[2];
    cell.h = sGlide[3];
    const float breath = 0.5f + 0.5f * Wave(5.0f);
    ImVec2 points[12];
    int n;
    for (int i = 3; i >= 1; i--) {
        n = ShapePoints(c, cell, 2.0f + i * (2.0f + breath * 2.0f), points);
        c.dl->AddPolyline(points, n, IM_COL32(200, 225, 255, static_cast<int>((40 + 50 * breath) / i)),
                          ImDrawFlags_Closed, 5 * c.u);
    }
    n = ShapePoints(c, cell, 2 + breath * 2, points);
    c.dl->AddPolyline(points, n, kWhite, ImDrawFlags_Closed, 4 * c.u);
    // A ring runs out of the slot when A does something
    const float t = Since(sChoseAt) / 0.35f;
    if (t < 1.0f) {
        n = ShapePoints(c, cell, 4 + t * 34, points);
        c.dl->AddPolyline(points, n, IM_COL32(255, 232, 150, static_cast<int>(220 * (1.0f - t))), ImDrawFlags_Closed,
                          6 * c.u);
    }
}

void Glyph(const Canvas& c, float x, float y, float r, const char* letter) {
    c.dl->AddCircleFilled(c.P(x, y), r * c.u, IM_COL32(240, 240, 240, 255), 24);
    const float size = r * 1.5f;
    c.dl->AddText(RemixUi::Font(), size * c.u, c.P(x - c.Width(size, letter) * 0.5f, y - size * 0.5f),
                  IM_COL32(25, 20, 16, 255), letter);
}

void Note(const Canvas& c, float x, float y, float size, ImU32 color) {
    c.dl->AddCircleFilled(c.P(x - size * 0.15f, y + size * 0.3f), size * 0.24f * c.u, color, 20);
    c.Line(x + size * 0.06f, y + size * 0.3f, x + size * 0.06f, y - size * 0.45f, color, size * 0.09f);
    c.Line(x + size * 0.04f, y - size * 0.44f, x + size * 0.34f, y - size * 0.2f, color, size * 0.13f);
}

// The picture of a slot, centred on (x, y) with the given size
void Picture(const Canvas& c, const Cell& cell, float x, float y, float size) {
    switch (cell.kind) {
        case CELL_ITEM: {
            const int item = ItemInSlot(cell.a);
            if (item != ITEM_NONE) {
                c.Icon(RemixUi::ItemIcon(item), x, y, size,
                       CanUseSlot(cell.a) ? IM_COL32_WHITE : IM_COL32(105, 105, 105, 255));
            }
            break;
        }
        case CELL_EQUIP:
            if (Owns(cell.a, cell.b)) {
                c.Icon(RemixUi::ItemIcon(EquipItem(cell.a, cell.b)), x, y, size,
                       CanWear(cell.a, cell.b) ? IM_COL32_WHITE : IM_COL32(105, 105, 105, 255));
            }
            break;
        case CELL_MASK:
            if (HasMask(cell.a)) {
                c.Icon(RemixUi::ItemIcon(cell.a), x, y, size,
                       LINK_IS_CHILD ? IM_COL32_WHITE : IM_COL32(105, 105, 105, 255));
            } else {
                c.Centered(size * 0.6f, x, y, IM_COL32(95, 78, 55, 255), "?");
            }
            break;
        case CELL_UPGRADE:
            if (UpgradeItem(cell.a) != ITEM_NONE) {
                c.Icon(RemixUi::ItemIcon(UpgradeItem(cell.a)), x, y, size);
            }
            break;
        case CELL_QUEST: {
            const bool owned = CHECK_QUEST_ITEM(cell.a) != 0;
            if (cell.a >= QUEST_SONG_MINUET && cell.a <= QUEST_SONG_STORMS) {
                Note(c, x, y, size, owned ? SongColor(cell.a - QUEST_SONG_MINUET) : IM_COL32(80, 65, 46, 255));
            } else if (owned) {
                c.Icon(RemixUi::QuestIcon(cell.a), x, y, size);
            }
            break;
        }
        case CELL_SKULL:
            c.Icon(RemixUi::QuestIcon(QUEST_SKULL_TOKEN), x, y, size,
                   gSaveContext.inventory.gsTokens > 0 ? IM_COL32_WHITE : IM_COL32(80, 80, 80, 255));
            break;
        case CELL_HEART:
            RemixUi::Heart(c.dl, c.P(x, y), size * 0.4f * c.u,
                           ((gSaveContext.inventory.questItems & 0xF0000000) >> 28) / 4.0f);
            break;
        default:
            break;
    }
}

bool Worn(const Cell& cell) {
    if (cell.kind == CELL_EQUIP) {
        return CUR_EQUIP_VALUE(cell.a) == cell.b + 1 && Owns(cell.a, cell.b);
    }
    if (cell.kind == CELL_MASK) {
        return gSaveContext.inventory.items[SLOT_TRADE_CHILD] == cell.a;
    }
    return false;
}

void DrawCells(const Canvas& c, const std::vector<Cell>& cells) {
    const int cursor = Cursor(cells);
    for (int i = 0; i < static_cast<int>(cells.size()); i++) {
        Cell cell = cells[i];
        const bool here = i == cursor;
        // The slots arrive one after another, and the chosen one swells
        const float in = Bounce(sTabAt + 0.006 * i, 0.24f);
        const float pop = here ? 1.0f + 0.07f * Bounce(sMoveAt, 0.22f) : 1.0f;
        cell.w *= (0.7f + 0.3f * in) * pop;
        cell.h *= (0.7f + 0.3f * in) * pop;
        DrawSlot(c, cell, Worn(cell) || (here && cell.kind != CELL_EQUIP && cell.kind != CELL_MASK));
        float size = std::min(cell.w, cell.h) * 0.8f;
        if (cell.shape == FLAT_HEX && cell.kind == CELL_ITEM && cell.h < 80) {
            size = cell.h * 0.95f;
        }
        Picture(c, cell, cell.x, cell.y + (here ? Wave(4.0f) * 3.0f : 0.0f), size);
        if (cell.kind == CELL_ITEM) {
            const int item = ItemInSlot(cell.a);
            if (item == ITEM_STICK || item == ITEM_NUT || item == ITEM_BOMB || item == ITEM_BOW ||
                item == ITEM_SLINGSHOT || item == ITEM_BOMBCHU || item == ITEM_BEAN) {
                const std::string ammo = std::to_string(gSaveContext.inventory.ammo[gItemSlots[item]]);
                c.Text(34, cell.x + cell.w * 0.45f - c.Width(34, ammo), cell.y + cell.h * 0.5f - 34, kWhite, ammo);
            }
        }
        if (cell.kind == CELL_SKULL) {
            c.Centered(40, cell.x, cell.y + cell.h * 0.5f + 28, IM_COL32(120, 230, 90, 255),
                       std::to_string(gSaveContext.inventory.gsTokens));
        }
    }
    if (!cells.empty()) {
        DrawCursorFrame(c, cells[cursor]);
    }
}

// The words fade in when the cursor moves
void FadeIn(const Canvas& c, int fromVertex, float amount) {
    for (int i = fromVertex; i < c.dl->VtxBuffer.Size; i++) {
        ImU32& color = c.dl->VtxBuffer[i].col;
        const ImU32 alpha = static_cast<ImU32>(((color >> IM_COL32_A_SHIFT) & 0xFF) * amount);
        color = (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }
}

// Moves what was drawn since `fromVertex`, in layout units, and fades it
void Slide(const Canvas& c, int fromVertex, float x, float y, float amount) {
    for (int i = fromVertex; i < c.dl->VtxBuffer.Size; i++) {
        c.dl->VtxBuffer[i].pos.x += x * c.u;
        c.dl->VtxBuffer[i].pos.y += y * c.u;
    }
    FadeIn(c, fromVertex, amount);
}

// The line with curled ends under a name
void Ornament(const Canvas& c, float cx, float y, float half) {
    const ImU32 color = IM_COL32(190, 170, 135, 190);
    c.Line(cx - half, y, cx + half, y, color, 2);
    Spiral(c, cx - half - 9, y, 9, -1.0f, color, 2);
    Spiral(c, cx + half + 9, y, 9, 1.0f, color, 2);
}

// Name, ornament, text and tag of the thing under the cursor, in a column centred on cx
void DrawWords(const Canvas& c, const Info& info, float cx, float y, float width) {
    const int from = c.dl->VtxBuffer.Size;
    const float in = Ease(sMoveAt, 0.22f);
    if (!info.owned) {
        c.Centered(34, cx, y, kFaded, "???");
        Slide(c, from, 0, (1.0f - in) * 14.0f, in);
        return;
    }
    c.Centered(46, cx, y, kCream, info.name);
    Ornament(c, cx, y + 40, width * 0.5f);
    const float end = RemixUi::TextWrapped(c.dl, 28 * c.u, c.P(cx, 0).x, c.P(0, y + 58).y, width * c.u, kCream,
                                           info.text);
    if (!info.tag.empty()) {
        const float ty = (end - c.origin.y) / c.u + 34;
        const float half = c.Width(26, info.tag) * 0.5f + 30;
        const ImVec2 tag[6] = { c.P(cx - half + 16, ty - 22), c.P(cx + half - 16, ty - 22), c.P(cx + half, ty),
                                c.P(cx + half - 16, ty + 22), c.P(cx - half + 16, ty + 22), c.P(cx - half, ty) };
        c.dl->AddConvexPolyFilled(tag, 6, IM_COL32(86, 64, 36, 240));
        c.Centered(26, cx, ty, kCream, info.tag);
    }
    Slide(c, from, 0, (1.0f - in) * 14.0f, in);
}

// Light behind the thing shown large: two rings and slowly turning rays
void Halo(const Canvas& c, float x, float y, float radius) {
    const float turn = static_cast<float>(ImGui::GetTime()) * 0.25f;
    const ImVec2 centre = c.P(x, y);
    for (int i = 0; i < 10; i++) {
        const float a = turn + i * 0.6283185f;
        const float reach = radius * (1.15f + 0.12f * Wave(1.7f, static_cast<float>(i)));
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        c.dl->PrimReserve(3, 3);
        const ImDrawIdx first = static_cast<ImDrawIdx>(c.dl->_VtxCurrentIdx);
        for (ImDrawIdx k = 0; k < 3; k++) {
            c.dl->PrimWriteIdx(first + k);
        }
        c.dl->PrimWriteVtx(centre, uv, IM_COL32(255, 225, 160, 34));
        c.dl->PrimWriteVtx(c.P(x + std::cos(a - 0.11f) * reach, y + std::sin(a - 0.11f) * reach), uv,
                           IM_COL32(255, 225, 160, 0));
        c.dl->PrimWriteVtx(c.P(x + std::cos(a + 0.11f) * reach, y + std::sin(a + 0.11f) * reach), uv,
                           IM_COL32(255, 225, 160, 0));
    }
    c.dl->AddCircleFilled(centre, radius * 0.86f * c.u, IM_COL32(255, 225, 160, 14), 48);
    c.dl->AddCircleFilled(centre, radius * 0.58f * c.u, IM_COL32(255, 225, 160, 16), 48);
}

// Specks of light rising slowly through the dark parts
void Motes(const Canvas& c, float x0, float x1, int count) {
    const float time = static_cast<float>(ImGui::GetTime());
    for (int i = 0; i < count; i++) {
        const float life = std::fmod(time * (0.035f + 0.004f * (i % 7)) + i * 0.6180339f, 1.0f);
        const float x = x0 + std::fmod(i * 137.5f, x1 - x0) + std::sin(time * 0.7f + i) * 14.0f;
        const float y = 900.0f - life * 800.0f;
        const float shine = std::sin(life * 3.14159f) * (0.6f + 0.4f * std::sin(time * 3.0f + i * 2.0f));
        c.dl->AddCircleFilled(c.P(x, y), (2.0f + i % 3) * c.u,
                              IM_COL32(255, 220, 150, static_cast<int>(std::max(0.0f, shine) * 110)), 8);
    }
}

// The dim side where the chosen thing is shown large
void DrawShowcase(const Canvas& c, const std::vector<Cell>& cells, float x0, float x1, bool leftSide) {
    const ImVec2 a(leftSide ? c.min.x : c.P(x0, 0).x, c.min.y);
    const ImVec2 b(leftSide ? c.P(x1, 0).x : c.max.x, c.max.y);
    c.dl->AddRectFilledMultiColor(a, b, IM_COL32(16, 22, 22, 205), IM_COL32(16, 22, 22, 205),
                                  IM_COL32(10, 12, 8, 235), IM_COL32(10, 12, 8, 235));
    if (cells.empty()) {
        return;
    }
    const Cell& cell = cells[Cursor(cells)];
    const Info info = Describe(cell);
    const float cx = (x0 + x1) * 0.5f;
    if (info.owned) {
        Halo(c, cx, 380, 190);
        // It pops into place and then floats
        Picture(c, cell, cx, 380 + Wave(2.2f) * 9.0f, 260 * (0.6f + 0.4f * Bounce(sMoveAt, 0.28f)));
    }
    DrawWords(c, info, cx, 614, std::min(490.0f, x1 - x0 - 120));
}

void DrawInventory(const Canvas& c, const std::vector<Cell>& cells) {
    Carvings(c, 0, 90, 900, 900);
    DrawShowcase(c, cells, 905, 1600, false);
    Motes(c, 930, 1580, 26);
    c.Line(905, 80, 905, 900, IM_COL32(120, 92, 56, 255), 6);
    DrawCells(c, cells);
}

void DrawMasks(const Canvas& c, const std::vector<Cell>& cells) {
    Carvings(c, 0, 90, 900, 900);
    DrawShowcase(c, cells, 905, 1600, false);
    c.Line(905, 80, 905, 900, IM_COL32(120, 92, 56, 255), 6);
    c.Centered(44, 453, 180, kCream, "Masks");
    Ornament(c, 453, 214, 150);
    DrawCells(c, cells);
}

// Link as he is now, from the framebuffer he was drawn to, cut to the shape of the oval
void DrawLink(const Canvas& c, float x, float y, float rx, float ry) {
    auto window = std::dynamic_pointer_cast<Fast::Fast3dWindow>(Ship::Context::GetRawInstance()->GetWindow());
    auto interpreter = window == nullptr ? nullptr : window->GetInterpreterWeak().lock();
    if (interpreter == nullptr || sLinkBuffer < 0 || !sLinkReady) {
        return;
    }
    ImTextureID tex = interpreter->GetCurrentRenderingAPI()->GetFramebufferTextureId(sLinkBuffer);
    const int sides = 72;
    const float in = 0.9f + 0.1f * Bounce(sTabAt, 0.35f);
    c.dl->PushTextureID(tex);
    c.dl->PrimReserve(sides * 3, sides + 1);
    const ImDrawIdx first = static_cast<ImDrawIdx>(c.dl->_VtxCurrentIdx);
    for (int i = 0; i < sides; i++) {
        c.dl->PrimWriteIdx(first);
        c.dl->PrimWriteIdx(first + 1 + i);
        c.dl->PrimWriteIdx(first + 1 + (i + 1) % sides);
    }
    c.dl->PrimWriteVtx(c.P(x, y), ImVec2(0.5f, 0.5f), IM_COL32_WHITE);
    for (int i = 0; i < sides; i++) {
        const float a = i * 6.2831853f / sides;
        const float cx = std::cos(a), cy = std::sin(a);
        c.dl->PrimWriteVtx(c.P(x + cx * rx, y + cy * ry), ImVec2(0.5f + cx * 0.5f / in, 0.5f + cy * 0.5f / in),
                           IM_COL32_WHITE);
    }
    c.dl->PopTextureID();
    // A soft shade toward the rim
    c.dl->AddEllipse(c.P(x, y), ImVec2((rx - 12) * c.u, (ry - 12) * c.u), IM_COL32(0, 0, 0, 90), 0.0f, sides,
                     24 * c.u);
    c.Centered(22, x, y - ry + 34, IM_COL32(170, 150, 118, 190), "Turn Link with the right stick");
}

void DrawEquipment(const Canvas& c, const std::vector<Cell>& cells) {
    Carvings(c, 0, 90, 440, 900);
    Carvings(c, 1090, 90, 1600, 900);
    // The dark oval in the middle
    c.dl->PathEllipticalArcTo(c.P(757, 495), ImVec2(328 * c.u, 420 * c.u), 0.0f, 0.0f, 6.2831853f, 72);
    c.dl->PathFillConvex(IM_COL32(16, 8, 8, 255)); // the colour Link is drawn on
    c.dl->AddEllipse(c.P(757, 495), ImVec2(328 * c.u, 420 * c.u), IM_COL32(104, 76, 44, 255), 0.0f, 72, 6 * c.u);
    // Arrows of the cross between the slots on the left
    for (int i = 0; i < 4; i++) {
        const float a = i * 1.5707963f;
        c.dl->AddCircleFilled(c.P(238 + std::cos(a) * 17, 506 + std::sin(a) * 17), 8 * c.u,
                              IM_COL32(120, 92, 56, 255), 12);
    }
    DrawLink(c, 757, 495, 322, 414);
    Motes(c, 500, 1010, 22);
    DrawCells(c, cells);

    // The name of what is under the cursor, on a band at the foot of the oval
    const Info info = Describe(cells[Cursor(cells)]);
    const float in = Ease(sMoveAt, 0.22f);
    const int from = c.dl->VtxBuffer.Size;
    c.dl->AddRectFilledMultiColor(c.P(470, 786), c.P(757, 892), IM_COL32(12, 8, 6, 0), IM_COL32(12, 8, 6, 225),
                                  IM_COL32(12, 8, 6, 225), IM_COL32(12, 8, 6, 0));
    c.dl->AddRectFilledMultiColor(c.P(757, 786), c.P(1044, 892), IM_COL32(12, 8, 6, 225), IM_COL32(12, 8, 6, 0),
                                  IM_COL32(12, 8, 6, 0), IM_COL32(12, 8, 6, 225));
    c.Centered(38, 757, 818, info.owned ? kCream : kFaded, info.owned ? info.name : "???");
    if (info.owned) {
        const std::string line = info.tag.empty() ? info.text : info.text + "  -  " + info.tag;
        const float size = std::min(24.0f, 24.0f * 520.0f / std::max(520.0f, c.Width(24, line)));
        c.Centered(size, 757, 862, kFaded, line);
    }
    Slide(c, from, 0, (1.0f - in) * 10.0f, in);
}

void DrawCollection(const Canvas& c, const std::vector<Cell>& cells) {
    c.dl->AddRectFilled(c.P(692, 80), ImVec2(c.max.x, c.max.y), IM_COL32(42, 28, 18, 255));
    Carvings(c, 692, 90, 1600, 900);
    DrawShowcase(c, cells, 0, 692, true);
    c.Line(692, 80, 692, 900, IM_COL32(120, 92, 56, 255), 6);
    DrawCells(c, cells);
    // The other page
    const float x = sCollectionPage == 0 ? 1574.0f : 718.0f;
    const float d = sCollectionPage == 0 ? 1.0f : -1.0f;
    c.dl->AddTriangleFilled(c.P(x + 14 * d, 506), c.P(x - 10 * d, 486), c.P(x - 10 * d, 526),
                            IM_COL32(196, 160, 100, 255));
}

void DrawMap(const Canvas& c, PlayState* play) {
    // Old parchment
    c.dl->AddRectFilledMultiColor(c.min, c.max, IM_COL32(204, 166, 104, 255), IM_COL32(188, 148, 90, 255),
                                  IM_COL32(170, 128, 74, 255), IM_COL32(198, 160, 100, 255));
    for (int i = 0; i < 90; i++) {
        const float x = static_cast<float>((i * 397) % 1600);
        const float y = static_cast<float>((i * 211) % 900);
        c.dl->AddCircleFilled(c.P(x, y), (40 + (i * 53) % 70) * c.u,
                              (i % 2) ? IM_COL32(120, 80, 36, 9) : IM_COL32(255, 228, 170, 10), 24);
    }
    const ImU32 ink = IM_COL32(66, 44, 24, 255);
    const std::string area = SohUtils::GetSceneName(play->sceneNum);
    c.Ink(46, 72, 158, ink, area);
    c.Line(72, 210, 520, 210, ink, 2);
    Spiral(c, 532, 204, 12, 1.0f, ink, 2);

    RemixMap_Draw(play, c.dl, c.origin, c.u);
}

// A controller with a line to every button, as on the remake's system page
void DrawControls(const Canvas& c) {
    c.Rect(500, 210, 1550, 765, IM_COL32(150, 112, 62, 245), 4);
    c.dl->AddRect(c.P(510, 220), c.P(1540, 755), IM_COL32(196, 162, 108, 255), 2 * c.u, 0, 3 * c.u);
    c.Ink(40, 1025 - c.Width(40, "Basic Controls") * 0.5f, 252, IM_COL32(48, 30, 14, 255), "Basic Controls");
    Spiral(c, 868, 272, 14, -1.0f, IM_COL32(48, 30, 14, 255), 3);
    Spiral(c, 1182, 272, 14, 1.0f, IM_COL32(48, 30, 14, 255), 3);

    // The controller
    const ImU32 body = IM_COL32(52, 46, 42, 255);
    const ImU32 dark = IM_COL32(24, 21, 19, 255);
    const ImU32 light = IM_COL32(205, 196, 176, 255);
    c.dl->AddCircleFilled(c.P(915, 520), 92 * c.u, body, 48);
    c.dl->AddCircleFilled(c.P(1135, 520), 92 * c.u, body, 48);
    c.Rect(915, 428, 1135, 556, body, 20);
    c.Rect(880, 408, 950, 432, dark, 8);
    c.Rect(1100, 408, 1170, 432, dark, 8);
    c.dl->AddCircleFilled(c.P(900, 488), 25 * c.u, dark, 24); // left stick
    c.dl->AddCircleFilled(c.P(1090, 556), 25 * c.u, dark, 24); // right stick
    c.Rect(948, 540, 974, 596, dark, 4);                       // D-pad
    c.Rect(933, 555, 989, 581, dark, 4);
    for (int i = 0; i < 4; i++) {
        const float a = i * 1.5707963f;
        c.dl->AddCircleFilled(c.P(1140 + std::cos(a) * 30, 492 + std::sin(a) * 30), 13 * c.u, dark, 16);
    }
    c.dl->AddCircleFilled(c.P(992, 478), 8 * c.u, dark, 12);
    c.dl->AddCircleFilled(c.P(1058, 478), 8 * c.u, dark, 12);

    struct Row {
        const char* label;
        float y;
        float px, py; // the part of the controller
    };
    static const Row kLeft[] = {
        { "Z-target  (Z)", 335, 900, 414 },     { "Choose item  (L)", 385, 930, 420 },
        { "Move  (L stick)", 440, 900, 488 },   { "Mask  (D-pad Up)", 515, 961, 546 },
        { "Ocarina  (D-pad Left)", 560, 939, 568 }, { "Navi  (D-pad Right)", 605, 983, 568 },
        { "Boots  (D-pad Down)", 650, 961, 590 },
    };
    static const Row kRight[] = {
        { "Use item  (box button)", 335, 1150, 414 }, { "Shield  (R)", 385, 1120, 420 },
        { "Menu  (Start)", 435, 1058, 478 },          { "Actions, hold to run  (A)", 490, 1170, 492 },
        { "Attack  (B)", 540, 1140, 522 },            { "Jump  (jump button)", 590, 1140, 462 },
        { "Camera and aim  (R stick)", 655, 1090, 556 },
    };
    const ImU32 ink = IM_COL32(48, 30, 14, 255);
    for (const Row& row : kLeft) {
        const float w = c.Width(24, row.label);
        c.Text(24, 790 - w, row.y - 12, kWhite, row.label);
        c.Line(800, row.y, row.px, row.py, light, 2);
        c.dl->AddCircleFilled(c.P(row.px, row.py), 4 * c.u, light, 10);
    }
    for (const Row& row : kRight) {
        c.Text(24, 1260, row.y - 12, kWhite, row.label);
        c.Line(1250, row.y, row.px, row.py, light, 2);
        c.dl->AddCircleFilled(c.P(row.px, row.py), 4 * c.u, light, 10);
    }
    const std::string mouse = "Mouse: aim and camera.  Left click: use item.  Right click: Z-target.";
    c.Ink(23, 1025 - c.Width(23, mouse) * 0.5f, 706, ink, mouse);
}

void DrawSystem(const Canvas& c, const std::vector<Cell>& cells) {
    // The wooden post that holds the buttons
    c.Rect(45, 80, 445, 900, IM_COL32(48, 32, 20, 252));
    Carvings(c, 45, 90, 445, 900);
    c.Line(60, 90, 60, 900, IM_COL32(104, 76, 44, 255), 3);
    c.Line(430, 90, 430, 900, IM_COL32(104, 76, 44, 255), 3);
    Ornament(c, 246, 450, 120);

    const int cursor = Cursor(cells);
    for (int i = 0; i < static_cast<int>(cells.size()); i++) {
        const Cell& cell = cells[i];
        const float x0 = cell.x - cell.w * 0.5f, x1 = cell.x + cell.w * 0.5f;
        const float y0 = cell.y - cell.h * 0.5f, y1 = cell.y + cell.h * 0.5f;
        c.Rect(x0, y0, x1, y1, IM_COL32(112, 82, 44, 255), 3);
        c.dl->AddRect(c.P(x0 + 5, y0 + 5), c.P(x1 - 5, y1 - 5), IM_COL32(166, 130, 76, 255), 2 * c.u, 0, 2 * c.u);
        c.Centered(32, cell.x, cell.y, kCream, kSystemNames[cell.a]);
    }
    DrawCursorFrame(c, cells[cursor]);
    DrawControls(c);
}

void DrawConfirm(const Canvas& canvas) {
    // The box grows out of the middle
    const float grow = 0.8f + 0.2f * Bounce(sChoseAt, 0.22f);
    Canvas c = canvas;
    c.u = canvas.u * grow;
    c.origin = ImVec2(canvas.origin.x + 800 * canvas.u * (1 - grow), canvas.origin.y + 455 * canvas.u * (1 - grow));
    static const char* const kQuestions[SYS_COUNT] = { "Save your game?", "Load a saved game?", "",
                                                       "Return to the title screen?" };
    c.dl->AddRectFilled(c.min, c.max, IM_COL32(0, 0, 0, 140));
    c.Rect(520, 330, 1080, 580, IM_COL32(58, 40, 24, 255), 14);
    c.dl->AddRect(c.P(530, 340), c.P(1070, 570), IM_COL32(180, 144, 88, 255), 10 * c.u, 0, 3 * c.u);
    c.Centered(38, 800, 395, kWhite, kQuestions[sConfirm]);
    if (sConfirm != SYS_SAVE) {
        c.Centered(24, 800, 445, kFaded, "Progress since your last save will be lost.");
    }
    for (int i = 0; i < 2; i++) {
        const float x = 800 + (i == 0 ? -120.0f : 120.0f);
        const bool here = sConfirmYes == (i == 0);
        c.Rect(x - 90, 485, x + 90, 545, here ? kGoldFill : IM_COL32(100, 74, 42, 255), 4);
        if (here) {
            c.dl->AddRect(c.P(x - 93, 482), c.P(x + 93, 548), kWhite, 4 * c.u, 0, 4 * c.u);
        }
        c.Centered(32, x, 515, kWhite, i == 0 ? "Yes" : "No");
    }
}

// The parchment band with its curled lower border: hearts and magic, the tabs and the rupees
void DrawTopBar(const Canvas& c) {
    const float left = (c.min.x - c.origin.x) / c.u;
    const float right = (c.max.x - c.origin.x) / c.u;
    const float top = (c.min.y - c.origin.y) / c.u;
    // The border dips toward both sides
    auto edge = [](float x) {
        const float t = std::clamp((std::fabs(x - 800.0f) - 420.0f) / 380.0f, 0.0f, 1.0f);
        return 74.0f + 48.0f * t * t;
    };
    const float step = 20.0f;
    for (float x = left; x < right; x += step) {
        const float x1 = std::min(x + step, right);
        const ImVec2 quad[4] = { c.P(x, top), c.P(x1, top), c.P(x1, edge(x1)), c.P(x, edge(x)) };
        c.dl->AddConvexPolyFilled(quad, 4, IM_COL32(134, 112, 80, 255));
        c.Line(x, edge(x), x1, edge(x1), IM_COL32(176, 150, 104, 255), 3);
    }
    int i = 0;
    for (float x = left + 20; x < 380; x += 56, i++) {
        Spiral(c, x, edge(x) + 14, 19, 1.0f, IM_COL32(134, 112, 80, 255), 8);
    }
    for (float x = right - 20; x > 1220; x -= 56) {
        Spiral(c, x, edge(x) + 14, 19, -1.0f, IM_COL32(134, 112, 80, 255), 8);
    }

    // Hearts and magic
    RemixUi::Hearts(c.dl, c.P(34, 14), 10.5f * c.u, gSaveContext.health, gSaveContext.healthCapacity);
    if (gSaveContext.isMagicAcquired) {
        const float width = gSaveContext.isDoubleMagicAcquired ? 256.0f : 128.0f;
        const float max = gSaveContext.isDoubleMagicAcquired ? 96.0f : 48.0f;
        c.Rect(34, 68, 34 + width, 80, IM_COL32(20, 14, 8, 240), 3);
        c.Rect(36, 70, 36 + (width - 4) * std::clamp(gSaveContext.magic / max, 0.0f, 1.0f), 78,
               IM_COL32(58, 196, 96, 255), 2);
    }

    // Tabs, the chosen one hangs lower in dark red. The flag slides over to it and sways.
    const float goal = 431.0f + sTab * 146.0f;
    sFlagX = sFlagX < 0 ? goal : sFlagX + (goal - sFlagX) * Follow(16.0f);
    {
        const float x = sFlagX;
        const float sway = Wave(2.0f) * 2.0f;
        const float drop = 6.0f * Wave(3.0f) * 0.25f + (Bounce(sTabAt, 0.3f) - 1.0f) * 40.0f;
        const ImVec2 flag[4] = { c.P(x - 76, top), c.P(x + 76, top), c.P(x + 72 + sway, 84 + drop),
                                 c.P(x - 72 + sway, 84 + drop) };
        c.dl->AddConvexPolyFilled(flag, 4, IM_COL32(94, 46, 28, 255));
        const ImU32 gold = IM_COL32(214, 176, 92, 255);
        const float y = 94 + drop;
        c.dl->AddQuadFilled(c.P(x + sway, y - 12), c.P(x + 9 + sway, y), c.P(x + sway, y + 12), c.P(x - 9 + sway, y),
                            gold);
        Spiral(c, x - 23 + sway, y, 9, -1.0f, gold, 3);
        Spiral(c, x + 23 + sway, y, 9, 1.0f, gold, 3);
    }
    for (int tab = 0; tab < TAB_COUNT; tab++) {
        const bool here = tab == sTab;
        c.Centered(here ? 31.0f : 29.0f, 431.0f + tab * 146.0f, 40, here ? kWhite : kCream, kTabNames[tab]);
    }
    for (int side = 0; side < 2; side++) {
        const float x = side == 0 ? 318.0f : 1274.0f;
        c.Rect(x - 16, 25, x + 16, 55, IM_COL32(244, 238, 222, 255), 6);
        c.Centered(24, x, 40, IM_COL32(60, 42, 20, 255), side == 0 ? "L" : "R");
    }

    // Rupees
    static const int kWallet[4] = { 99, 200, 500, 999 };
    const std::string have = std::to_string(gSaveContext.rupees);
    const std::string most = "/" + std::to_string(kWallet[std::clamp<int>(CUR_UPG_VALUE(UPG_WALLET), 0, 3)]);
    const float x = 1566 - c.Width(28, most) - c.Width(42, have) - 4;
    c.Text(42, x, 18, kWhite, have);
    c.Text(28, x + c.Width(42, have) + 4, 31, kCream, most);
    const ImVec2 gem[6] = { c.P(x - 26, 20), c.P(x - 13, 29), c.P(x - 13, 49),
                            c.P(x - 26, 58), c.P(x - 39, 49), c.P(x - 39, 29) };
    c.dl->AddConvexPolyFilled(gem, 6, IM_COL32(46, 188, 82, 255));
    c.Line(x - 26, 24, x - 26, 54, IM_COL32(170, 255, 180, 200), 4);
}

// The dark strip at the bottom right with what the buttons do
void DrawHints(const Canvas& c, const std::vector<Cell>& cells) {
    std::string action;
    if (!cells.empty()) {
        const Cell& cell = cells[Cursor(cells)];
        if (cell.kind == CELL_SYSTEM) {
            action = "Select";
        } else {
            action = Describe(cell).action;
        }
    }
    float width = c.Width(28, "Back") + 90;
    if (!action.empty()) {
        width += c.Width(28, action) + 90;
    }
    c.dl->AddRectFilledMultiColor(c.P(1600 - width - 90, 852), c.P(1600 - width, 898), IM_COL32(12, 8, 6, 0),
                                  IM_COL32(12, 8, 6, 235), IM_COL32(12, 8, 6, 235), IM_COL32(12, 8, 6, 0));
    c.Rect(1600 - width, 852, 1600, 898, IM_COL32(12, 8, 6, 235));
    float x = 1560;
    auto hint = [&](const std::string& label, const char* letter) {
        Glyph(c, x, 875, 15, letter);
        x -= 26 + c.Width(28, label);
        c.Text(28, x, 861, kWhite, label);
        x -= 56;
    };
    hint("Back", "B");
    if (!action.empty()) {
        hint(action, "A");
    }
}

} // namespace

extern "C" int RemixPauseMenu_TryOpen(PlayState* play) {
    if (!CVarGetInteger(CVAR_ENHANCEMENT("RemixPauseMenu"), 1)) {
        return 0;
    }
    sOpen = true;
    sOpenedAt = sTabAt = sMoveAt = ImGui::GetTime();
    sClosedAt = -10;
    sTabFrom = 0;
    sFlagX = -1;
    sGlideSet = false;
    sLinkReady = false;
    sLinkYaw = 0;
    sLinkFrame = 0;
    if (sTab == TAB_MAP) {
        RemixMap_Open(play);
    }
    sConfirm = -1;
    sNoticeFrames = 0;
    sHoldFrames = 1; // a stick that is already tilted does not move the cursor
    Audio_SetVolScale(0, 0x7F, 0x30, 10);
    Sfx(NA_SE_SY_WIN_OPEN);
    return 1;
}

// Link is drawn by the game itself, into a framebuffer of his own, while the Equipment tab is up
extern "C" void RemixPauseMenu_DrawWorld(PlayState* play) {
    if (!sOpen || sTab != TAB_EQUIPMENT) {
        return;
    }
    if (sLinkBuffer < 0) {
        sLinkBuffer = gfx_create_framebuffer(kLinkWidth, kLinkHeight, kLinkWidth, kLinkHeight, true, true);
    }
    if (!sLinkReady) {
        func_80091738(play, sLinkMemory, &play->pauseCtx.playerSkelAnime);
        sLinkReady = true;
    }
    // Animations advance as they do in the game, one and a half frames of theirs for each of the game's
    sLinkFrame += R_UPDATE_RATE * 0.5f;
    if (sLinkFrame > 100000.0f) {
        sLinkFrame = 0;
    }
    Player_DrawRemixPause(play, sLinkMemory, &play->pauseCtx.playerSkelAnime, sLinkBuffer,
                          static_cast<s32>(sLinkFrame), sLinkYaw, kLinkWidth, kLinkHeight);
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
        sTabFrom = CHECK_BTN_ALL(in->press.button, BTN_R) ? 1 : -1;
        sTabAt = sMoveAt = ImGui::GetTime();
        sGlideSet = false;
        if (sTab == TAB_MAP) {
            RemixMap_Open(play);
        }
        Sfx(NA_SE_SY_CURSOR);
        return 1;
    }
    if (sTab == TAB_MAP) {
        if ((dx != 0 || dy != 0) && RemixMap_Move(play, dx, dy)) {
            Sfx(NA_SE_SY_CURSOR);
        }
        return 1;
    }
    if (sTab == TAB_EQUIPMENT && std::abs(in->cur.right_stick_x) > 15) {
        sLinkYaw = static_cast<s16>(sLinkYaw + in->cur.right_stick_x * 14);
    }

    std::vector<Cell> cells = Cells();
    if (cells.empty()) {
        return 1;
    }
    int cursor = Cursor(cells);
    if (dx != 0 || dy != 0) {
        const int next = Neighbour(cells, cursor, dx, dx != 0 ? 0 : dy);
        if (next >= 0) {
            cursor = next;
            sMoveAt = ImGui::GetTime();
            Sfx(NA_SE_SY_CURSOR);
        } else if (sTab == TAB_COLLECTION && dx == (sCollectionPage == 0 ? 1 : -1)) {
            sCollectionPage ^= 1;
            cursor = 0;
            cells = Cells();
            sTabFrom = dx;
            sTabAt = sMoveAt = ImGui::GetTime();
            sGlideSet = false;
            Sfx(NA_SE_SY_CURSOR);
        }
        sCursor[sTab] = cursor;
    }
    if (CHECK_BTN_ALL(in->press.button, BTN_A)) {
        sChoseAt = ImGui::GetTime();
        Choose(play, cells[cursor]);
    }
    return 1;
}

void RemixPauseMenu_Draw() {
    const bool closing = !sOpen && gPlayState != nullptr && Since(sClosedAt) >= 0 && Since(sClosedAt) < kCloseTime;
    if ((!sOpen && !closing) || gPlayState == nullptr || gSaveContext.gameMode != 0) {
        sOpen = false;
        return;
    }
    ImGuiViewport* vp = ImGui::GetMainViewport();
    Canvas c;
    c.dl = ImGui::GetBackgroundDrawList(vp);
    c.u = std::min(vp->Size.x / 1600.0f, vp->Size.y / 900.0f);
    c.origin = ImVec2(vp->Pos.x + (vp->Size.x - 1600.0f * c.u) * 0.5f, vp->Pos.y + (vp->Size.y - 900.0f * c.u) * 0.5f);
    c.min = vp->Pos;
    c.max = ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);

    const std::vector<Cell> cells = Cells();
    // How far the menu is in: it rises when it opens and fades out when it closes
    const float open = closing ? 1.0f - Since(sClosedAt) / kCloseTime : Ease(sOpenedAt, 0.3f);
    const float tab = Ease(sTabAt, 0.26f);
    const int start = c.dl->VtxBuffer.Size;

    // What is behind the panels: the game shows through only where a tab leaves it dim
    if (sTab == TAB_EQUIPMENT || sTab == TAB_INVENTORY || sTab == TAB_MASKS) {
        const float right = sTab == TAB_EQUIPMENT ? c.max.x : c.P(905, 0).x;
        c.dl->AddRectFilled(c.min, ImVec2(right, c.max.y), IM_COL32(46, 31, 20, 255));
    } else if (sTab == TAB_SYSTEM) {
        c.dl->AddRectFilled(c.min, c.max, IM_COL32(10, 16, 14, 205));
    }
    FadeIn(c, start, open);

    const int content = c.dl->VtxBuffer.Size;
    switch (sTab) {
        case TAB_COLLECTION:
            DrawCollection(c, cells);
            break;
        case TAB_EQUIPMENT:
            DrawEquipment(c, cells);
            break;
        case TAB_MASKS:
            DrawMasks(c, cells);
            break;
        case TAB_INVENTORY:
            DrawInventory(c, cells);
            break;
        case TAB_MAP:
            DrawMap(c, gPlayState);
            break;
        default:
            DrawSystem(c, cells);
            break;
    }
    // A new tab slides in from its side, and the whole page rises into place when the menu opens
    Slide(c, content, (1.0f - tab) * 90.0f * sTabFrom, (1.0f - open) * 70.0f, std::min(open, 0.35f + 0.65f * tab));

    int part = c.dl->VtxBuffer.Size;
    DrawTopBar(c);
    Slide(c, part, 0, (1.0f - open) * -130.0f, open);
    part = c.dl->VtxBuffer.Size;
    DrawHints(c, cells);
    if (sNoticeFrames > 0) {
        c.Centered(32, 800, 128, IM_COL32(255, 220, 130, 255), sNotice);
    }
    Slide(c, part, (1.0f - open) * 200.0f, 0, open);
    if (sConfirm >= 0) {
        DrawConfirm(c);
    }
}
