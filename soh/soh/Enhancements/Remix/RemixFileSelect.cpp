#include "RemixFileSelect.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fast/Fast3dGui.h>
#include <ship/Context.h>
#include <imgui.h>
#include <ship/window/gui/GuiWindow.h>
#include <libultraship/bridge/consolevariablebridge.h>

#include "RemixUi.h"
#include "soh/SaveManager.h"
#include "soh/OTRGlobals.h"
#include "soh/Enhancements/FileSelectEnhancements.h"
#include "soh/Enhancements/boss-rush/BossRush.h"
#include "soh/ResourceManagerHelpers.h"
#include "soh/util.h"

extern "C" {
#include "z64item.h"
void FileChoose_UpdateRandomizerSpoilerFile(void);
uint8_t Randomizer_IsSeedGenerated();
uint8_t Randomizer_IsSpoilerLoaded();
uint8_t Randomizer_GenerateRandomizer();
bool Randomizer_IsGenerating();
void Randomizer_ShowRandomizerMenu();
void Speedrun_ReloadPresetChoices();
int Speedrun_GetPresetCount();
const char* Speedrun_GetPresetName(int index);
extern SaveContext gSaveContext;
void Save_SaveGlobal(void);
void Audio_SetSoundOutputMode(s8 outputMode);
}

namespace {

enum class Screen { Main, NewKind, Section, List, Confirm, Delete, Name, Rando, Speedrun, BossRush, Options, OotOptions };

struct Entry {
    int slot;
    const SaveFileMetaInfo* meta;
    bool compatible;
};

struct State {
    bool visible = false;
    Screen screen = Screen::Main;
    int mainIndex = 0;
    int optionsIndex = 0; // Options: 0 = application settings, 1 = Zelda OoT options
    int ootIndex = 0;     // Zelda OoT options: 0 = sound, 1 = Z-targeting
    int listIndex = 0;
    int confirmIndex = 0; // 0 = Start, 1 = Cancel
    int deleteIndex = 0;  // 0 = Cancel, 1 = Delete
    int slotChosen = -1;
    bool scrollToCursor = false;
    float noticeTimer = 0.0f;
    std::string notice;
    int kindIndex = 0;    // New Game: which kind of game
    int sectionIndex = 0; // Continue: which section
    int category = 0;     // Continue: section being listed
    int pendingAction = REMIX_FS_NONE;
    int pendingSlot = -1;
    int pendingKind = -1;
    int logoAlpha = 0; // 0..255, the title screen fades the logo in
    int fadeAlpha = 0; // 0..255 black over everything, the title screen fades out with it
    bool titleHost = false; // the menu is on the title screen, not on the file select
    int sfx = REMIX_FS_SFX_NONE;
    // New Game set up over the title
    int newQuest = -1;
    int newSlot = -1;
    std::string name = "Link";
    int nameRow = 0;
    int nameCol = 0;
    Screen nameBack = Screen::NewKind;
    int setupIndex = 0;  // row in the Randomizer / Boss Rush screens
    int presetIndex = 0; // Speedrun preset
    int pendingSpeedrun = 0;
    std::string pendingName;
};

State sState;

const ImVec4 kGold = ImVec4(0.96f, 0.82f, 0.40f, 1.0f);
const ImVec4 kText = ImVec4(0.92f, 0.92f, 0.90f, 1.0f);
const ImVec4 kDim = ImVec4(0.62f, 0.62f, 0.60f, 1.0f);

std::shared_ptr<Fast::Fast3dGui> GetGui() {
    return std::dynamic_pointer_cast<Fast::Fast3dGui>(Ship::Context::GetRawInstance()->GetWindow()->GetGui());
}

// Character codes of the file name. Digits are 0-9 in both versions; the letters differ between the PAL and the NTSC
// numbering, and each file remembers which one it was written with.
std::string DecodeName(const SaveFileMetaInfo& meta) {
    const bool pal = meta.filenameLanguage == NAME_LANGUAGE_PAL;
    std::string out;
    for (int i = 0; i < 8; i++) {
        const int c = meta.playerName[i];
        char ch = '?';
        if (c <= 0x09) {
            ch = '0' + c;
        } else if (pal) {
            if (c <= 0x23) {
                ch = 'A' + (c - 0x0A);
            } else if (c <= 0x3D) {
                ch = 'a' + (c - 0x24);
            } else if (c == 0x3E) {
                ch = ' ';
            } else if (c == 0x3F) {
                ch = '-';
            } else if (c == 0x40) {
                ch = '.';
            }
        } else {
            if (c >= 0xAB && c <= 0xC4) {
                ch = 'A' + (c - 0xAB);
            } else if (c >= 0xC5 && c <= 0xDE) {
                ch = 'a' + (c - 0xC5);
            } else if (c == 0xDF) {
                ch = ' ';
            } else if (c == 0xE4) {
                ch = '-';
            } else if (c == 0xEA) {
                ch = '.';
            }
        }
        out.push_back(ch);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '?')) {
        out.pop_back();
    }
    return out.empty() ? "Link" : out;
}

std::string PlaceName(const SaveFileMetaInfo& meta) {
    // 0x6E is the number of scenes in the game. Anything else is a file that never recorded its place.
    if (meta.savedSceneNum < 0 || meta.savedSceneNum >= 0x6E) {
        return "Hyrule";
    }
    return SohUtils::GetSceneName(meta.savedSceneNum);
}

std::string DateText(const SaveFileMetaInfo& meta) {
    if (meta.savedAtUnix <= 0) {
        return "";
    }
    time_t t = static_cast<time_t>(meta.savedAtUnix);
    struct tm local;
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M", &local);
    return buf;
}

const char* KindText(int slot) {
    if (SaveManager::IsAutosaveSlot(slot)) {
        return "Autosave";
    }
    if (slot >= SaveManager::PlaythroughFiles) {
        return "Saved";
    }
    return "File";
}

// Continue is split in sections. Boss Rush has none: it does not keep saves.
enum Category { CAT_OOT, CAT_RANDOMIZER, CAT_SPEEDRUN, CAT_COUNT };

const char* kCategoryNames[CAT_COUNT] = { "Ocarina of Time", "Randomizer", "Speedrun" };

int CategoryOf(const SaveFileMetaInfo& meta) {
    switch (meta.quest) {
        case QUEST_RANDOMIZER:
            return CAT_RANDOMIZER;
        case QUEST_SPEEDRUN:
        case QUEST_SPEEDRUN_MASTER:
            return CAT_SPEEDRUN;
        case QUEST_BOSSRUSH:
            return -1;
        default:
            return CAT_OOT;
    }
}

// Files of one section (or of every section with category -1), newest first
std::vector<Entry> BuildList(int category = -1) {
    std::vector<Entry> list;
    for (int slot = 0; slot < SaveManager::MaxFiles; slot++) {
        const SaveFileMetaInfo& meta = SaveManager::Instance->fileMetaInfo[slot];
        if (!meta.valid) {
            continue;
        }
        const int cat = CategoryOf(meta);
        if (cat < 0 || (category >= 0 && cat != category)) {
            continue;
        }
        bool ok = true;
        if (meta.requiresMasterQuest) {
            ok = ok && ResourceMgr_GameHasMasterQuest();
        }
        if (meta.requiresOriginal) {
            ok = ok && ResourceMgr_GameHasOriginal();
        }
        list.push_back({ slot, &meta, ok });
    }
    std::stable_sort(list.begin(), list.end(),
                     [](const Entry& a, const Entry& b) { return a.meta->savedAtUnix > b.meta->savedAtUnix; });
    return list;
}

// Sections that have at least one file
std::vector<int> AvailableCategories() {
    std::vector<int> cats;
    for (int c = 0; c < CAT_COUNT; c++) {
        if (!BuildList(c).empty()) {
            cats.push_back(c);
        }
    }
    return cats;
}

struct Kind {
    const char* label;
    int quest;
};

std::vector<Kind> NewGameKinds() {
    std::vector<Kind> kinds;
    const bool original = ResourceMgr_GameHasOriginal();
    if (original) {
        kinds.push_back({ "Ocarina of Time", QUEST_NORMAL });
    }
    if (ResourceMgr_GameHasMasterQuest()) {
        kinds.push_back({ "Master Quest", QUEST_MASTER });
    }
    kinds.push_back({ "Randomizer", QUEST_RANDOMIZER });
    kinds.push_back({ "Boss Rush", QUEST_BOSSRUSH });
    kinds.push_back({ "Speedrun", original ? QUEST_SPEEDRUN : QUEST_SPEEDRUN_MASTER });
    return kinds;
}

int EmptyNewGameSlot() {
    for (int slot = 0; slot < SaveManager::PlaythroughFiles; slot++) {
        if (!SaveManager::Instance->fileMetaInfo[slot].valid) {
            return slot;
        }
    }
    return -1;
}

void SetNotice(const char* text) {
    sState.notice = text;
    sState.noticeTimer = 3.0f;
}

void Act(int action, int slot, int kind = -1) {
    sState.pendingAction = action;
    sState.pendingSlot = slot;
    sState.pendingKind = kind;
    sState.sfx = REMIX_FS_SFX_DECIDE;
}

void OpenList(int category) {
    sState.category = category;
    sState.screen = Screen::List;
    sState.listIndex = 0;
    sState.scrollToCursor = true;
    sState.sfx = REMIX_FS_SFX_DECIDE;
}

void ActivateMain() {
    switch (sState.mainIndex) {
        case 0:
            if (EmptyNewGameSlot() < 0) {
                SetNotice("The three New Game files are full. Open Continue and press Z on one to delete it.");
                sState.sfx = REMIX_FS_SFX_ERROR;
            } else {
                sState.screen = Screen::NewKind;
                sState.kindIndex = 0;
                sState.sfx = REMIX_FS_SFX_DECIDE;
            }
            break;
        case 1: {
            auto cats = AvailableCategories();
            if (cats.empty()) {
                SetNotice("There is no saved game to continue yet.");
                sState.sfx = REMIX_FS_SFX_ERROR;
            } else if (cats.size() == 1) {
                OpenList(cats[0]);
            } else {
                sState.screen = Screen::Section;
                sState.sectionIndex = 0;
                sState.sfx = REMIX_FS_SFX_DECIDE;
            }
            break;
        }
        default:
            if (sState.titleHost) {
                // On the title screen: choose between the settings of the application and the ones of Zelda OoT
                sState.screen = Screen::Options;
                sState.optionsIndex = 0;
                sState.sfx = REMIX_FS_SFX_DECIDE;
            } else {
                Act(REMIX_FS_OPTIONS, 0);
            }
            break;
    }
}

void ActivateOptions() {
    if (sState.optionsIndex == 0) {
        // The settings menu opens right over Link and Epona
        auto menu = Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenu();
        if (menu != nullptr) {
            menu->Show();
        }
    } else {
        sState.screen = Screen::OotOptions;
        sState.ootIndex = 0;
    }
    sState.sfx = REMIX_FS_SFX_DECIDE;
}

const char* kSoundNames[] = { "Stereo", "Mono", "Headset", "Surround" };
const char* kTargetNames[] = { "Switch", "Hold" };

// Zelda OoT options: sound mode and Z-targeting, the ones the original file select had. Kept right away.
void ChangeOotOption(int dir) {
    if (sState.ootIndex == 0) {
        gSaveContext.audioSetting = (u8)(((int)gSaveContext.audioSetting + 4 + dir) % 4);
        Audio_SetSoundOutputMode((s8)gSaveContext.audioSetting);
    } else {
        gSaveContext.zTargetSetting ^= 1;
    }
    sState.sfx = REMIX_FS_SFX_CURSOR;
}

void CloseOotOptions() {
    Save_SaveGlobal();
    CVarSave();
    sState.screen = Screen::Options;
    sState.sfx = REMIX_FS_SFX_CLOSE;
}

// Name keyboard: 5 rows of 13 cells
constexpr int kNameRows = 5;
constexpr int kNameCols = 13;
const char* kNameGrid[kNameRows] = { "ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "abcdefghijklm", "nopqrstuvwxyz", "0123456789" };
// Row 4, columns 10..12 are Space, Delete and OK

bool IsSetupScreen() {
    return sState.screen == Screen::Name || sState.screen == Screen::Rando || sState.screen == Screen::Speedrun ||
           sState.screen == Screen::BossRush || sState.screen == Screen::OotOptions;
}

void GoName(Screen back) {
    sState.screen = Screen::Name;
    sState.nameBack = back;
    sState.nameRow = 0;
    sState.nameCol = 0;
    sState.sfx = REMIX_FS_SFX_DECIDE;
}

bool RandoReady() {
    return Randomizer_IsSeedGenerated() || Randomizer_IsSpoilerLoaded();
}

void BeginSetup(int quest) {
    sState.setupIndex = 0;
    if (quest == QUEST_BOSSRUSH) {
        sState.screen = Screen::BossRush;
        sState.sfx = REMIX_FS_SFX_DECIDE;
    } else if (quest == QUEST_RANDOMIZER) {
        sState.screen = Screen::Rando;
        sState.sfx = REMIX_FS_SFX_DECIDE;
    } else if (quest == QUEST_SPEEDRUN || quest == QUEST_SPEEDRUN_MASTER) {
        Speedrun_ReloadPresetChoices();
        sState.presetIndex = 0;
        sState.screen = Screen::Speedrun;
        sState.sfx = REMIX_FS_SFX_DECIDE;
    } else {
        GoName(Screen::NewKind);
    }
}

void ActivateNewKind() {
    auto kinds = NewGameKinds();
    int slot = EmptyNewGameSlot();
    if (slot < 0) {
        SetNotice("The three New Game files are full. Open Continue and press Z on one to delete it.");
        sState.sfx = REMIX_FS_SFX_ERROR;
        return;
    }
    sState.newSlot = slot;
    sState.newQuest = kinds[std::clamp(sState.kindIndex, 0, (int)kinds.size() - 1)].quest;
    // Boss Rush needs no name, and its file is not a normal one
    BeginSetup(sState.newQuest);
}

void FinishName() {
    std::string name = sState.name;
    while (!name.empty() && name.back() == ' ') {
        name.pop_back();
    }
    if (name.empty()) {
        SetNotice("Type a name first.");
        sState.sfx = REMIX_FS_SFX_ERROR;
        return;
    }
    sState.pendingName = name;
    sState.pendingSpeedrun = sState.presetIndex;
    Act(REMIX_FS_START_NEW, sState.newSlot, sState.newQuest);
}

void ActivateNameCell() {
    if (sState.nameRow == 4 && sState.nameCol >= 10) {
        if (sState.nameCol == 10) {
            if (sState.name.size() < 8) {
                sState.name.push_back(' ');
                sState.sfx = REMIX_FS_SFX_CURSOR;
            }
        } else if (sState.nameCol == 11) {
            if (!sState.name.empty()) {
                sState.name.pop_back();
                sState.sfx = REMIX_FS_SFX_CURSOR;
            }
        } else {
            FinishName();
        }
        return;
    }
    if (sState.nameRow == 4 && sState.nameCol >= 10) {
        return;
    }
    const int rowLen = (int)std::strlen(kNameGrid[sState.nameRow]);
    if (sState.nameCol < rowLen && sState.name.size() < 8) {
        sState.name.push_back(kNameGrid[sState.nameRow][sState.nameCol]);
        sState.sfx = REMIX_FS_SFX_CURSOR;
    } else {
        sState.sfx = REMIX_FS_SFX_ERROR;
    }
}

void ActivateRando() {
    if (Randomizer_IsGenerating()) {
        return;
    }
    switch (sState.setupIndex) {
        case 0:
            if (RandoReady()) {
                SohFileSelect_ShowPresetModal();
                GoName(Screen::Rando);
            } else {
                SetNotice("Generate a seed first.");
                sState.sfx = REMIX_FS_SFX_ERROR;
            }
            break;
        case 1:
            Randomizer_GenerateRandomizer();
            sState.sfx = REMIX_FS_SFX_DECIDE;
            break;
        default:
            Randomizer_ShowRandomizerMenu();
            sState.sfx = REMIX_FS_SFX_DECIDE;
            break;
    }
}

void ActivateBossRush() {
    Act(REMIX_FS_START_BOSSRUSH, 0, QUEST_BOSSRUSH);
}

void ChangeBossRushOption(int row, int delta) {
    const int amount = BossRush_GetSettingOptionsAmount((u8)row);
    if (amount <= 0) {
        return;
    }
    int value = gSaveContext.ship.quest.data.bossRush.options[row];
    value = (value + delta + amount) % amount;
    gSaveContext.ship.quest.data.bossRush.options[row] = (u8)value;
    sState.sfx = REMIX_FS_SFX_CURSOR;
}

void ActivateSection() {
    auto cats = AvailableCategories();
    if (cats.empty()) {
        sState.screen = Screen::Main;
        return;
    }
    OpenList(cats[std::clamp(sState.sectionIndex, 0, (int)cats.size() - 1)]);
}

void ActivateList(const std::vector<Entry>& list) {
    if (list.empty()) {
        return;
    }
    const Entry& e = list[std::clamp(sState.listIndex, 0, (int)list.size() - 1)];
    if (!e.compatible) {
        SetNotice("This file needs a game version that is not loaded.");
        sState.sfx = REMIX_FS_SFX_ERROR;
        return;
    }
    sState.slotChosen = e.slot;
    sState.confirmIndex = 0;
    sState.screen = Screen::Confirm;
    sState.sfx = REMIX_FS_SFX_DECIDE;
}

void Move(int& index, int count, int delta) {
    if (count <= 0) {
        return;
    }
    index = (index + delta + count) % count;
    sState.sfx = REMIX_FS_SFX_CURSOR;
    sState.scrollToCursor = true;
}

void DrawCentered(ImDrawList* dl, ImFont* font, float size, ImVec2 center, ImU32 color, const char* text) {
    ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    dl->AddText(font, size, ImVec2(center.x - sz.x * 0.5f, center.y - sz.y * 0.5f), color, text);
}

void DrawFooter(ImDrawList* dl, ImFont* font, ImVec2 vpPos, ImVec2 vpSize, float unit, const char* text) {
    float size = unit * 20.0f;
    ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    dl->AddText(font, size, ImVec2(vpPos.x + vpSize.x * 0.5f - sz.x * 0.5f, vpPos.y + vpSize.y - unit * 46.0f),
                ImGui::GetColorU32(kDim), text);
}

// Text over the scene with a dark edge, since these screens have no background so Link and Epona stay visible
void DrawShadowText(ImDrawList* dl, ImFont* font, float size, ImVec2 center, ImU32 color, const char* text,
                    float unit) {
    DrawCentered(dl, font, size, ImVec2(center.x + unit * 2.0f, center.y + unit * 2.0f), IM_COL32(0, 0, 0, 230), text);
    DrawCentered(dl, font, size, ImVec2(center.x - unit * 1.0f, center.y), IM_COL32(0, 0, 0, 160), text);
    DrawCentered(dl, font, size, center, color, text);
}

bool Hovered(ImVec2 mouse, ImVec2 a, ImVec2 b) {
    return mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y;
}

// The small picture of a save card: the sky and hills of a day in Hyrule, with the sword Link had
void DrawThumbnail(ImDrawList* dl, ImVec2 a, ImVec2 b, const SaveFileMetaInfo& meta) {
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    // Each place keeps its own colors
    const int hue = meta.savedSceneNum < 0 ? 0 : meta.savedSceneNum % 4;
    const ImU32 skies[4] = { IM_COL32(64, 110, 170, 255), IM_COL32(40, 70, 66, 255), IM_COL32(120, 62, 34, 255),
                             IM_COL32(44, 40, 80, 255) };
    const ImU32 grounds[4] = { IM_COL32(64, 100, 48, 255), IM_COL32(34, 66, 40, 255), IM_COL32(94, 48, 28, 255),
                               IM_COL32(52, 48, 66, 255) };
    dl->PushClipRect(a, b, true);
    dl->AddRectFilledMultiColor(a, b, skies[hue], skies[hue], IM_COL32(220, 190, 140, 255),
                                IM_COL32(220, 190, 140, 255));
    dl->AddCircleFilled(ImVec2(a.x + w * 0.22f, a.y + h * 1.12f), w * 0.42f, grounds[hue], 40);
    dl->AddCircleFilled(ImVec2(a.x + w * 0.86f, a.y + h * 1.22f), w * 0.46f, grounds[hue], 40);
    // Bit 1 of the equipment is the Master Sword
    ImTextureID sword = RemixUi::ItemIcon((meta.equipment & 2) ? ITEM_SWORD_MASTER : ITEM_SWORD_KOKIRI);
    if (sword != nullptr) {
        const float s = h * 0.34f;
        dl->AddImage(sword, ImVec2(a.x + w * 0.5f - s, a.y + h * 0.5f - s),
                     ImVec2(a.x + w * 0.5f + s, a.y + h * 0.5f + s));
    }
    dl->PopClipRect();
    dl->AddRect(a, b, IM_COL32(20, 14, 8, 255), 0.0f, 0, 2.0f);
}

void DrawSaveCard(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit, const Entry& e, bool lit) {
    const SaveFileMetaInfo& meta = *e.meta;
    RemixUi::Panel(dl, a, b, unit * 16.0f, RemixUi::kCard, RemixUi::kCardEdge, unit * 2.0f);
    if (lit) {
        const float o = unit * 4.0f;
        RemixUi::Panel(dl, ImVec2(a.x - o, a.y - o), ImVec2(b.x + o, b.y + o), unit * 19.0f, IM_COL32(0, 0, 0, 0),
                       IM_COL32(235, 244, 255, 255), unit * 3.5f);
    }
    const float h = b.y - a.y;
    const ImVec2 ta(a.x + unit * 8.0f, a.y + unit * 8.0f);
    const ImVec2 tb(ta.x + (h - unit * 16.0f) * 1.7f, b.y - unit * 8.0f);
    DrawThumbnail(dl, ta, tb, meta);

    const float x = tb.x + unit * 24.0f;
    const std::string date = DateText(meta);
    RemixUi::Text(dl, unit * 21.0f, ImVec2(x, a.y + unit * 12.0f), RemixUi::kCream, date);
    float tagX = x + RemixUi::TextWidth(unit * 21.0f, date.c_str()) + (date.empty() ? 0.0f : unit * 16.0f);
    RemixUi::Triforce(dl, ImVec2(tagX, a.y + unit * 22.0f), unit * 20.0f, RemixUi::kCream);

    std::string kind = KindText(e.slot);
    if (e.slot < SaveManager::PlaythroughFiles) {
        kind += " " + std::to_string(e.slot + 1);
    }
    const float kw = RemixUi::TextWidth(unit * 19.0f, kind.c_str());
    const float hexX = b.x - h * 0.55f;
    ImVec2 ka(hexX - h * 0.55f - kw - unit * 40.0f, a.y + unit * 9.0f);
    ImVec2 kb(ka.x + kw + unit * 28.0f, ka.y + unit * 27.0f);
    dl->AddRectFilled(ka, kb, IM_COL32(70, 52, 30, 255), unit * 13.0f);
    RemixUi::Text(dl, unit * 19.0f, ImVec2(ka.x + unit * 14.0f, ka.y + unit * 4.0f), RemixUi::kCream, kind);

    const std::string title = PlaceName(meta);
    RemixUi::Text(dl, unit * 29.0f, ImVec2(x, a.y + unit * 40.0f), e.compatible ? RemixUi::kCream : RemixUi::kDim,
                  title);
    const std::string player = DecodeName(meta);
    dl->AddText(ImGui::GetFont(), unit * 17.0f,
                ImVec2(x + RemixUi::TextWidth(unit * 29.0f, title.c_str()) + unit * 14.0f, a.y + unit * 50.0f),
                RemixUi::kDim, player.c_str());
    dl->AddLine(ImVec2(x, a.y + unit * 76.0f), ImVec2(hexX - h * 0.6f, a.y + unit * 76.0f),
                IM_COL32(60, 44, 24, 255), unit * 2.0f);
    RemixUi::Hearts(dl, ImVec2(x, a.y + unit * 82.0f), unit * 8.0f, meta.healthCapacity, meta.healthCapacity);
    RemixUi::Medallions(dl, ImVec2(hexX, a.y + h * 0.5f), h * 0.42f, meta.questItems);
}

void DrawSetup(ImDrawList* dl, ImFont* font, ImGuiViewport* vp, float unit, ImVec2 mouse, bool clicked) {
    const float cx = vp->Pos.x + vp->Size.x * 0.5f;
    const bool moved = ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f;
    const ImU32 gold = ImGui::GetColorU32(kGold);
    const ImU32 text = ImGui::GetColorU32(kText);
    const ImU32 dim = ImGui::GetColorU32(kDim);
    const char* footer = "A / Start: Select     B: Back";
    const char* title = "";

    if (sState.screen == Screen::OotOptions) {
        DrawShadowText(dl, font, unit * 46.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.16f), gold, "Zelda OoT options",
                       unit);
        const char* labels[2] = { "Sound", "Z-Targeting" };
        const char* values[2] = { kSoundNames[gSaveContext.audioSetting & 3], kTargetNames[gSaveContext.zTargetSetting & 1] };
        const float rowW = unit * 560.0f;
        const float rowH = unit * 64.0f;
        for (int i = 0; i < 2; i++) {
            const bool selected = sState.ootIndex == i;
            ImVec2 centre(cx, vp->Pos.y + vp->Size.y * 0.38f + rowH * 1.3f * i);
            ImVec2 a(centre.x - rowW * 0.5f, centre.y - rowH * 0.5f);
            ImVec2 b(centre.x + rowW * 0.5f, centre.y + rowH * 0.5f);
            if (Hovered(mouse, a, b)) {
                if (moved) {
                    sState.ootIndex = i;
                }
                if (clicked) {
                    sState.ootIndex = i;
                    ChangeOotOption(1);
                }
            }
            if (selected) {
                dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 120), unit * 8.0f);
            }
            const float size = unit * (selected ? 30.0f : 28.0f);
            const ImU32 col = selected ? gold : text;
            ImVec2 lsz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, labels[i]);
            ImVec2 vsz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, values[i]);
            DrawShadowText(dl, font, size, ImVec2(a.x + unit * 18.0f + lsz.x * 0.5f, centre.y), col, labels[i], unit);
            DrawShadowText(dl, font, size, ImVec2(b.x - unit * 18.0f - vsz.x * 0.5f, centre.y), col, values[i], unit);
        }
        footer = "Left / Right: Change     B: Back";
    } else if (sState.screen == Screen::Name) {
        title = "Enter your name";
        DrawShadowText(dl, font, unit * 46.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.13f), gold, title, unit);

        // The name, eight slots
        const float slotW = unit * 52.0f;
        const float nameY = vp->Pos.y + vp->Size.y * 0.26f;
        for (int i = 0; i < 8; i++) {
            float x = cx - slotW * 4.0f + slotW * (i + 0.5f);
            dl->AddLine(ImVec2(x - slotW * 0.4f, nameY + unit * 26.0f), ImVec2(x + slotW * 0.4f, nameY + unit * 26.0f),
                        dim, unit * 2.0f);
            if (i < (int)sState.name.size()) {
                char buf[2] = { sState.name[i], 0 };
                DrawShadowText(dl, font, unit * 44.0f, ImVec2(x, nameY), text, buf, unit);
            }
        }

        // Keyboard
        const float cell = unit * 52.0f;
        const float top = vp->Pos.y + vp->Size.y * 0.38f;
        const float left = cx - cell * kNameCols * 0.5f;
        for (int r = 0; r < kNameRows; r++) {
            for (int c = 0; c < kNameCols; c++) {
                std::string label;
                if (r == 4 && c >= 10) {
                    label = (c == 10) ? "Space" : (c == 11 ? "Del" : "OK");
                } else if (c < (int)std::strlen(kNameGrid[r])) {
                    label = std::string(1, kNameGrid[r][c]);
                } else {
                    continue;
                }
                ImVec2 centre(left + cell * (c + 0.5f), top + cell * (r + 0.5f));
                ImVec2 a(centre.x - cell * 0.5f, centre.y - cell * 0.5f);
                ImVec2 b(centre.x + cell * 0.5f, centre.y + cell * 0.5f);
                if (Hovered(mouse, a, b)) {
                    if (moved) {
                        sState.nameRow = r;
                        sState.nameCol = c;
                    }
                    if (clicked) {
                        sState.nameRow = r;
                        sState.nameCol = c;
                        ActivateNameCell();
                    }
                }
                const bool selected = sState.nameRow == r && sState.nameCol == c;
                if (selected) {
                    dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 140), unit * 8.0f);
                }
                const float size = unit * (label.size() > 1 ? 22.0f : (selected ? 34.0f : 30.0f));
                DrawShadowText(dl, font, size, centre, selected ? gold : text, label.c_str(), unit);
            }
        }
        footer = "A / Start: Type     B: Delete / Back     Z: Delete     Choose OK when you are done";
    } else if (sState.screen == Screen::Rando) {
        title = "Randomizer";
        DrawShadowText(dl, font, unit * 46.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.13f), gold, title, unit);

        const bool generating = Randomizer_IsGenerating();
        const bool ready = RandoReady();
        const char* status = generating ? "Generating the seed..." : (ready ? "A seed is ready" : "No seed generated yet");
        DrawShadowText(dl, font, unit * 26.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.27f),
                       ready ? ImGui::GetColorU32(ImVec4(0.55f, 0.95f, 0.55f, 1.0f)) : dim, status, unit);

        const char* labels[3] = { "Start Game", "Generate Seed", "Randomizer Settings" };
        const bool enabled[3] = { ready && !generating, !generating, !generating };
        const float step = unit * 62.0f;
        for (int i = 0; i < 3; i++) {
            const bool selected = sState.setupIndex == i;
            ImVec2 centre(cx, vp->Pos.y + vp->Size.y * 0.42f + step * i);
            ImVec2 a(centre.x - unit * 240.0f, centre.y - step * 0.5f);
            ImVec2 b(centre.x + unit * 240.0f, centre.y + step * 0.5f);
            if (Hovered(mouse, a, b)) {
                if (moved) {
                    sState.setupIndex = i;
                }
                if (clicked) {
                    sState.setupIndex = i;
                    ActivateRando();
                }
            }
            if (selected) {
                dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 120), unit * 8.0f);
            }
            DrawShadowText(dl, font, unit * (selected ? 38.0f : 32.0f), centre,
                           !enabled[i] ? dim : (selected ? gold : text), labels[i], unit);
        }
    } else if (sState.screen == Screen::Speedrun) {
        title = "Speedrun";
        DrawShadowText(dl, font, unit * 46.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.13f), gold, title, unit);
        DrawShadowText(dl, font, unit * 24.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.24f), dim, "Preset", unit);

        const int count = std::max(1, Speedrun_GetPresetCount());
        sState.presetIndex = std::clamp(sState.presetIndex, 0, count - 1);
        const int rows = 7;
        int first = std::clamp(sState.presetIndex - rows / 2, 0, std::max(0, count - rows));
        const float step = unit * 56.0f;
        for (int i = 0; i < rows && first + i < count; i++) {
            const int idx = first + i;
            const bool selected = sState.presetIndex == idx;
            const char* nameC = Speedrun_GetPresetName(idx);
            std::string label = (nameC != nullptr && nameC[0] != '\0') ? nameC : "No preset (keep my settings)";
            ImVec2 centre(cx, vp->Pos.y + vp->Size.y * 0.33f + step * i);
            ImVec2 a(centre.x - unit * 360.0f, centre.y - step * 0.5f);
            ImVec2 b(centre.x + unit * 360.0f, centre.y + step * 0.5f);
            if (Hovered(mouse, a, b)) {
                if (moved) {
                    sState.presetIndex = idx;
                }
                if (clicked) {
                    sState.presetIndex = idx;
                    GoName(Screen::Speedrun);
                }
            }
            if (selected) {
                dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 120), unit * 8.0f);
            }
            DrawShadowText(dl, font, unit * (selected ? 32.0f : 28.0f), centre, selected ? gold : text, label.c_str(),
                           unit);
        }
    } else {
        title = "Boss Rush";
        DrawShadowText(dl, font, unit * 46.0f, ImVec2(cx, vp->Pos.y + vp->Size.y * 0.11f), gold, title, unit);

        const float step = unit * 50.0f;
        for (int i = 0; i < BR_OPTIONS_MAX; i++) {
            const bool selected = sState.setupIndex == i;
            ImVec2 centre(cx, vp->Pos.y + vp->Size.y * 0.24f + step * i);
            ImVec2 a(centre.x - unit * 420.0f, centre.y - step * 0.5f);
            ImVec2 b(centre.x + unit * 420.0f, centre.y + step * 0.5f);
            if (Hovered(mouse, a, b)) {
                if (moved) {
                    sState.setupIndex = i;
                }
                if (clicked) {
                    sState.setupIndex = i;
                    ChangeBossRushOption(i, 1);
                }
            }
            if (selected) {
                dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 120), unit * 8.0f);
            }
            const int value = gSaveContext.ship.quest.data.bossRush.options[i];
            const char* label = BossRush_GetSettingName((u8)i, 0);
            const char* choice = BossRush_GetSettingChoiceName((u8)i, (u8)value, 0);
            const float size = unit * (selected ? 28.0f : 26.0f);
            const ImU32 col = selected ? gold : text;
            ImVec2 lsz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
            ImVec2 csz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, choice);
            DrawShadowText(dl, font, size, ImVec2(a.x + unit * 16.0f + lsz.x * 0.5f, centre.y), col, label, unit);
            DrawShadowText(dl, font, size, ImVec2(b.x - unit * 16.0f - csz.x * 0.5f, centre.y), col, choice, unit);
        }
        footer = "A / Start: Begin     Left / Right: Change     B: Back";
    }

    DrawFooter(dl, font, vp->Pos, vp->Size, unit, footer);
}

} // namespace

// The title screen calls these every update while it is alive. If it stops (the game was reset, or went to another
// state) the menu and the logo must not stay over whatever comes next.
static std::chrono::steady_clock::time_point sLastBeat = std::chrono::steady_clock::now();

static void Beat() {
    sLastBeat = std::chrono::steady_clock::now();
}

void RemixFileSelect_PreselectContinue(void) {
    sState.mainIndex = 1;
}

void RemixFileSelect_SetVisible(int visible) {
    Beat();
    if (!visible && sState.visible) {
        sState.screen = Screen::Main;
    }
    sState.visible = visible != 0;
}

void RemixFileSelect_SetHost(int title) {
    sState.titleHost = title != 0;
}

void RemixFileSelect_SetFade(int alpha) {
    sState.fadeAlpha = std::clamp(alpha, 0, 255);
}

int RemixFileSelect_PendingAction(void) {
    return sState.pendingAction;
}

void RemixFileSelect_SetLogoAlpha(int alpha) {
    Beat();
    sState.logoAlpha = std::clamp(alpha, 0, 255);
}

int RemixFileSelect_HasPending(void) {
    return sState.pendingAction != REMIX_FS_NONE;
}

// Back to the first screen. A chosen action is kept: it is made in the title screen and carried out by the file select.
void RemixFileSelect_Reset(void) {
    State fresh;
    fresh.pendingAction = sState.pendingAction;
    fresh.pendingSlot = sState.pendingSlot;
    fresh.pendingKind = sState.pendingKind;
    sState = fresh;
}

int RemixFileSelect_Input(int up, int down, int left, int right, int confirm, int back, int erase) {
    sState.sfx = REMIX_FS_SFX_NONE;
    if (!sState.visible || SaveManager::Instance == nullptr || sState.pendingAction != REMIX_FS_NONE) {
        return REMIX_FS_SFX_NONE;
    }
    // The settings menu is open over the title: it has the input, not this menu
    if (sState.titleHost && Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenuOrMenubarVisible()) {
        return REMIX_FS_SFX_NONE;
    }

    switch (sState.screen) {
        case Screen::Main:
            if (up) {
                Move(sState.mainIndex, 3, -1);
            } else if (down) {
                Move(sState.mainIndex, 3, 1);
            } else if (confirm) {
                ActivateMain();
            }
            break;
        case Screen::Options:
            if (up) {
                Move(sState.optionsIndex, 2, -1);
            } else if (down) {
                Move(sState.optionsIndex, 2, 1);
            } else if (confirm) {
                ActivateOptions();
            } else if (back) {
                sState.screen = Screen::Main;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        case Screen::OotOptions:
            if (up || down) {
                Move(sState.ootIndex, 2, up ? -1 : 1);
            } else if (left) {
                ChangeOotOption(-1);
            } else if (right || confirm) {
                ChangeOotOption(1);
            } else if (back) {
                CloseOotOptions();
            }
            break;
        case Screen::NewKind: {
            const int count = (int)NewGameKinds().size();
            if (up) {
                Move(sState.kindIndex, count, -1);
            } else if (down) {
                Move(sState.kindIndex, count, 1);
            } else if (confirm) {
                ActivateNewKind();
            } else if (back) {
                sState.screen = Screen::Main;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        }
        case Screen::Section: {
            const int count = (int)AvailableCategories().size();
            if (up) {
                Move(sState.sectionIndex, count, -1);
            } else if (down) {
                Move(sState.sectionIndex, count, 1);
            } else if (confirm) {
                ActivateSection();
            } else if (back) {
                sState.screen = Screen::Main;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        }
        case Screen::List: {
            auto list = BuildList(sState.category);
            if (list.empty()) {
                sState.screen = Screen::Main;
                break;
            }
            sState.listIndex = std::clamp(sState.listIndex, 0, (int)list.size() - 1);
            if (up) {
                Move(sState.listIndex, (int)list.size(), -1);
            } else if (down) {
                Move(sState.listIndex, (int)list.size(), 1);
            } else if (confirm) {
                ActivateList(list);
            } else if (erase) {
                sState.slotChosen = list[sState.listIndex].slot;
                sState.deleteIndex = 0;
                sState.screen = Screen::Delete;
                sState.sfx = REMIX_FS_SFX_DECIDE;
            } else if (back) {
                sState.screen = AvailableCategories().size() > 1 ? Screen::Section : Screen::Main;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        }
        case Screen::Confirm:
            if (up || down) {
                sState.confirmIndex ^= 1;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (confirm) {
                if (sState.confirmIndex == 0) {
                    Act(REMIX_FS_LOAD, sState.slotChosen);
                } else {
                    sState.screen = Screen::List;
                    sState.sfx = REMIX_FS_SFX_CLOSE;
                }
            } else if (back) {
                sState.screen = Screen::List;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        case Screen::Delete:
            if (up || down) {
                sState.deleteIndex ^= 1;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (confirm) {
                if (sState.deleteIndex == 1) {
                    SaveManager::Instance->DeleteZeldaFile(sState.slotChosen);
                    sState.sfx = REMIX_FS_SFX_DECIDE;
                }
                if (sState.deleteIndex == 0) {
                    sState.sfx = REMIX_FS_SFX_CLOSE;
                }
                // The section may have run out of files
                sState.screen = BuildList(sState.category).empty() ? Screen::Main : Screen::List;
            } else if (back) {
                sState.screen = Screen::List;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        case Screen::Name:
            if (up) {
                sState.nameRow = (sState.nameRow + kNameRows - 1) % kNameRows;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (down) {
                sState.nameRow = (sState.nameRow + 1) % kNameRows;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (left) {
                sState.nameCol = (sState.nameCol + kNameCols - 1) % kNameCols;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (right) {
                sState.nameCol = (sState.nameCol + 1) % kNameCols;
                sState.sfx = REMIX_FS_SFX_CURSOR;
            } else if (confirm) {
                ActivateNameCell();
            } else if (erase) {
                if (!sState.name.empty()) {
                    sState.name.pop_back();
                    sState.sfx = REMIX_FS_SFX_CURSOR;
                }
            } else if (back) {
                if (!sState.name.empty()) {
                    sState.name.pop_back();
                    sState.sfx = REMIX_FS_SFX_CURSOR;
                } else {
                    sState.screen = sState.nameBack;
                    sState.sfx = REMIX_FS_SFX_CLOSE;
                }
            }
            if (sState.nameRow < 4 && sState.nameCol >= (int)std::strlen(kNameGrid[sState.nameRow])) {
                sState.nameCol = (int)std::strlen(kNameGrid[sState.nameRow]) - 1;
            }
            break;
        case Screen::Rando:
            // A seed made earlier, or a spoiler log dropped on the window, is picked up here
            if (!Randomizer_IsGenerating()) {
                FileChoose_UpdateRandomizerSpoilerFile();
            } else {
                break;
            }
            if (up) {
                Move(sState.setupIndex, 3, -1);
            } else if (down) {
                Move(sState.setupIndex, 3, 1);
            } else if (confirm) {
                ActivateRando();
            } else if (back) {
                sState.screen = Screen::NewKind;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        case Screen::Speedrun: {
            const int count = std::max(1, Speedrun_GetPresetCount());
            if (up) {
                Move(sState.presetIndex, count, -1);
            } else if (down) {
                Move(sState.presetIndex, count, 1);
            } else if (confirm) {
                GoName(Screen::Speedrun);
            } else if (back) {
                sState.screen = Screen::NewKind;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
        }
        case Screen::BossRush:
            if (up) {
                Move(sState.setupIndex, BR_OPTIONS_MAX, -1);
            } else if (down) {
                Move(sState.setupIndex, BR_OPTIONS_MAX, 1);
            } else if (left) {
                ChangeBossRushOption(sState.setupIndex, -1);
            } else if (right) {
                ChangeBossRushOption(sState.setupIndex, 1);
            } else if (confirm) {
                ActivateBossRush();
            } else if (back) {
                sState.screen = Screen::NewKind;
                sState.sfx = REMIX_FS_SFX_CLOSE;
            }
            break;
    }
    return sState.sfx;
}

void RemixFileSelect_GetNewGame(char* name, int* speedrunIndex) {
    if (name != nullptr) {
        std::snprintf(name, 9, "%s", sState.pendingName.c_str());
    }
    if (speedrunIndex != nullptr) {
        *speedrunIndex = sState.pendingSpeedrun;
    }
}

int RemixFileSelect_PollAction(int* slot, int* kind) {
    int action = sState.pendingAction;
    if (slot != nullptr) {
        *slot = sState.pendingSlot;
    }
    if (kind != nullptr) {
        *kind = sState.pendingKind;
    }
    sState.pendingAction = REMIX_FS_NONE;
    sState.pendingSlot = -1;
    sState.pendingKind = -1;
    return action;
}

// Drawn every rendered frame by the GUI. The window is registered in SohGui.cpp.
void RemixFileSelect_Draw() {
    if ((sState.visible || sState.logoAlpha > 0) &&
        std::chrono::steady_clock::now() - sLastBeat > std::chrono::milliseconds(600)) {
        sState.visible = false;
        sState.logoAlpha = 0;
        sState.screen = Screen::Main;
        sState.pendingAction = REMIX_FS_NONE;
    }
    if ((!sState.visible && sState.logoAlpha <= 0 && sState.fadeAlpha <= 0) || SaveManager::Instance == nullptr) {
        return;
    }
    auto gui = GetGui();
    if (gui == nullptr) {
        return;
    }

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("Remix File Select", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float unit = vp->Size.y / 720.0f; // everything is laid out for 720p and scaled from there
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    if (sState.noticeTimer > 0.0f) {
        sState.noticeTimer -= ImGui::GetIO().DeltaTime;
    }

    if (sState.screen == Screen::Main || sState.screen == Screen::NewKind || sState.screen == Screen::Section ||
        sState.screen == Screen::Options) {
        // Logo
        const std::string logoName = "RemixTitleLogo";
        if (!gui->HasTextureByName(logoName)) {
            gui->LoadGuiTexture(logoName, "__OTR__textures/remix/RemixTitleLogo");
        }
        ImTextureID logo = gui->GetTextureByName(logoName);
        if (logo != nullptr && sState.logoAlpha > 0) {
            const float aspect = 1139.0f / 850.0f;
            float h = vp->Size.y * 0.46f;
            float w = h * aspect;
            ImVec2 p0(vp->Pos.x + vp->Size.x * 0.5f - w * 0.5f, vp->Pos.y + vp->Size.y * 0.06f);
            // The fire behind the logo: a glow that flickers, and embers that rise from it
            {
                const std::string fireName = "RemixTitleFire";
                if (!gui->HasTextureByName(fireName)) {
                    gui->LoadGuiTexture(fireName, "__OTR__textures/remix/RemixTitleFire");
                }
                ImTextureID fire = gui->GetTextureByName(fireName);
                const float t = static_cast<float>(ImGui::GetTime());
                const float fade = sState.logoAlpha / 255.0f;
                if (fire != nullptr) {
                    const float grow = 1.0f / 1.3f; // the glow image has 30% of margin around the logo
                    for (int layer = 0; layer < 3; layer++) {
                        const float flick = 0.5f + 0.5f * std::sin(t * (3.1f + layer * 1.7f) + layer * 2.1f);
                        const float sc = 1.0f + 0.035f * layer + 0.02f * flick;
                        const float fw = w / grow * sc;
                        const float fh = h / grow * sc;
                        const float cxl = p0.x + w * 0.5f;
                        const float cyl = p0.y + h * 0.5f - h * 0.015f * flick * (layer + 1);
                        const int alpha = static_cast<int>(sState.logoAlpha * (0.28f + 0.22f * flick));
                        dl->AddImage(fire, ImVec2(cxl - fw * 0.5f, cyl - fh * 0.5f),
                                     ImVec2(cxl + fw * 0.5f, cyl + fh * 0.5f), ImVec2(0, 0), ImVec2(1, 1),
                                     IM_COL32(255, 255, 255, alpha));
                    }
                }
                for (int i = 0; i < 36; i++) {
                    const float seed = static_cast<float>(i) * 12.9898f;
                    const float rx = std::fmod(std::sin(seed) * 43758.5453f, 1.0f);
                    const float rs = std::fmod(std::sin(seed * 1.7f) * 24634.6345f, 1.0f);
                    const float life = 2.2f + std::fabs(rs) * 2.0f;
                    const float ph = std::fmod(t / life + std::fabs(rx), 1.0f);
                    const float x = p0.x + w * (0.12f + 0.76f * std::fabs(rx)) + std::sin(t * 1.3f + seed) * w * 0.012f;
                    const float y = p0.y + h * (0.95f - 0.85f * ph);
                    const float a2 = (1.0f - ph) * std::min(1.0f, ph * 6.0f) * fade;
                    const float r2 = vp->Size.y * (0.0025f + std::fabs(rs) * 0.003f) * (1.0f - ph * 0.5f);
                    dl->AddCircleFilled(ImVec2(x, y), r2 * 2.6f, IM_COL32(255, 120, 30, static_cast<int>(60 * a2)), 12);
                    dl->AddCircleFilled(ImVec2(x, y), r2, IM_COL32(255, 220, 120, static_cast<int>(230 * a2)), 10);
                }
            }
            dl->AddImage(logo, p0, ImVec2(p0.x + w, p0.y + h), ImVec2(0, 0), ImVec2(1, 1),
                         IM_COL32(255, 255, 255, sState.logoAlpha));
        }

        std::vector<std::string> labels;
        std::vector<bool> enabled;
        int* index = &sState.mainIndex;
        const char* footer = "A / Start: Select";
        if (sState.screen == Screen::Main) {
            labels = { "New Game", "Continue", "Options" };
            enabled = { true, !AvailableCategories().empty(), true };
        } else if (sState.screen == Screen::Options) {
            labels = { "Application settings", "Zelda OoT options" };
            enabled = { true, true };
            index = &sState.optionsIndex;
            footer = "A / Start: Select     B: Back";
        } else if (sState.screen == Screen::NewKind) {
            for (const Kind& k : NewGameKinds()) {
                labels.push_back(k.label);
                enabled.push_back(true);
            }
            index = &sState.kindIndex;
            footer = "A / Start: Select     B: Back";
        } else {
            for (int c : AvailableCategories()) {
                labels.push_back(kCategoryNames[c]);
                enabled.push_back(true);
            }
            index = &sState.sectionIndex;
            footer = "A / Start: Select     B: Back";
        }

        if (sState.visible) {
            const int count = (int)labels.size();
            *index = std::clamp(*index, 0, std::max(0, count - 1));
            const float step = unit * (count > 4 ? 46.0f : 56.0f);
            float y = vp->Pos.y + vp->Size.y * 0.66f;
            for (int i = 0; i < count; i++) {
                const bool selected = *index == i;
                const bool disabled = !enabled[i];
                const float size = unit * (selected ? 38.0f : 32.0f);
                ImVec2 center(vp->Pos.x + vp->Size.x * 0.5f, y + step * i);
                ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, labels[i].c_str());
                ImVec2 a(center.x - unit * 220.0f, center.y - step * 0.5f);
                ImVec2 b(center.x + unit * 220.0f, center.y + step * 0.5f);
                if (mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y && mouse.y <= b.y) {
                    if (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f) {
                        *index = i;
                    }
                    if (clicked) {
                        *index = i;
                        if (sState.screen == Screen::Main) {
                            ActivateMain();
                        } else if (sState.screen == Screen::Options) {
                            ActivateOptions();
                        } else if (sState.screen == Screen::NewKind) {
                            ActivateNewKind();
                        } else {
                            ActivateSection();
                        }
                    }
                }
                if (selected) {
                    dl->AddRectFilled(ImVec2(center.x - sz.x * 0.5f - unit * 36.0f, center.y - step * 0.42f),
                                      ImVec2(center.x + sz.x * 0.5f + unit * 36.0f, center.y + step * 0.42f),
                                      IM_COL32(0, 0, 0, 120), unit * 8.0f);
                }
                ImVec4 color = disabled ? kDim : (selected ? kGold : kText);
                DrawCentered(dl, font, size, center, ImGui::GetColorU32(color), labels[i].c_str());
            }
            DrawFooter(dl, font, vp->Pos, vp->Size, unit, footer);
        }
    } else if (IsSetupScreen()) {
        // No background here: Link and Epona stay in view over the title
        DrawSetup(dl, font, vp, unit, mouse, clicked);
    } else {
        // Dim the scene behind the list
        dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), IM_COL32(8, 12, 24, 190));

        const float panelW = std::min(vp->Size.x * 0.86f, unit * 1000.0f);
        const float panelX = vp->Pos.x + (vp->Size.x - panelW) * 0.5f;
        DrawCentered(dl, font, unit * 40.0f, ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + unit * 58.0f),
                     ImGui::GetColorU32(kGold), kCategoryNames[std::clamp(sState.category, 0, (int)CAT_COUNT - 1)]);

        auto list = BuildList(sState.category);
        const float rowH = unit * 134.0f;
        const float listTop = vp->Pos.y + unit * 110.0f;
        const float listBottom = vp->Pos.y + vp->Size.y - unit * 80.0f;
        const int visibleRows = std::max(1, (int)((listBottom - listTop) / rowH));
        sState.listIndex = std::clamp(sState.listIndex, 0, std::max(0, (int)list.size() - 1));
        static int firstRow = 0;
        if (sState.listIndex < firstRow) {
            firstRow = sState.listIndex;
        }
        if (sState.listIndex >= firstRow + visibleRows) {
            firstRow = sState.listIndex - visibleRows + 1;
        }
        firstRow = std::clamp(firstRow, 0, std::max(0, (int)list.size() - visibleRows));
        sState.scrollToCursor = false;

        dl->PushClipRect(ImVec2(panelX, listTop), ImVec2(panelX + panelW, listBottom), true);
        for (int row = 0; row < visibleRows && firstRow + row < (int)list.size(); row++) {
            const int i = firstRow + row;
            const Entry& e = list[i];
            const bool selected = sState.listIndex == i && sState.screen == Screen::List;
            ImVec2 a(panelX, listTop + rowH * row);
            ImVec2 b(panelX + panelW, a.y + rowH - unit * 8.0f);
            if (sState.screen == Screen::List && mouse.x >= a.x && mouse.x <= b.x && mouse.y >= a.y &&
                mouse.y <= b.y) {
                if (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f) {
                    sState.listIndex = i;
                }
                if (clicked) {
                    sState.listIndex = i;
                    ActivateList(list);
                }
            }
            (void)selected;
            DrawSaveCard(dl, ImVec2(a.x + unit * 6.0f, a.y + unit * 5.0f), ImVec2(b.x - unit * 6.0f, b.y - unit * 4.0f),
                         unit, e, sState.listIndex == i);
        }
        dl->PopClipRect();

        DrawFooter(dl, font, vp->Pos, vp->Size, unit, "A / Start: Select     B: Back     Z: Delete");

        if (sState.screen == Screen::Confirm || sState.screen == Screen::Delete) {
            const bool del = sState.screen == Screen::Delete;
            dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                              IM_COL32(0, 0, 0, 150));
            ImVec2 c(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);
            ImVec2 a(c.x - unit * 300.0f, c.y - unit * 130.0f);
            ImVec2 b(c.x + unit * 300.0f, c.y + unit * 130.0f);
            dl->AddRectFilled(a, b, IM_COL32(22, 30, 52, 245), unit * 12.0f);
            dl->AddRect(a, b, IM_COL32(240, 205, 100, 220), unit * 12.0f, 0, unit * 2.5f);
            const char* question = del ? "Delete this file for good?" : "Start from this file?";
            DrawCentered(dl, font, unit * 32.0f, ImVec2(c.x, c.y - unit * 70.0f), ImGui::GetColorU32(kText),
                         question);
            const char* yes = del ? "Delete" : "Start";
            const char* no = "Cancel";
            const int sel = del ? sState.deleteIndex : sState.confirmIndex;
            // Start is the first button for loading, Cancel is the first for deleting so it is the safe default
            const char* labels[2] = { del ? no : yes, del ? yes : no };
            for (int i = 0; i < 2; i++) {
                const bool s = (del ? (sel == (i == 0 ? 0 : 1)) : (sel == i));
                ImVec2 bc(c.x + (i == 0 ? -unit * 120.0f : unit * 120.0f), c.y + unit * 50.0f);
                ImVec2 ba(bc.x - unit * 100.0f, bc.y - unit * 28.0f);
                ImVec2 bb(bc.x + unit * 100.0f, bc.y + unit * 28.0f);
                if (mouse.x >= ba.x && mouse.x <= bb.x && mouse.y >= ba.y && mouse.y <= bb.y && clicked) {
                    if (del) {
                        if (i == 1) {
                            SaveManager::Instance->DeleteZeldaFile(sState.slotChosen);
                        }
                        sState.screen = BuildList(sState.category).empty() ? Screen::Main : Screen::List;
                    } else if (i == 0) {
                        Act(REMIX_FS_LOAD, sState.slotChosen);
                    } else {
                        sState.screen = Screen::List;
                    }
                }
                dl->AddRectFilled(ba, bb, s ? IM_COL32(240, 205, 100, 70) : IM_COL32(255, 255, 255, 20),
                                  unit * 8.0f);
                if (s) {
                    dl->AddRect(ba, bb, IM_COL32(240, 205, 100, 230), unit * 8.0f, 0, unit * 2.5f);
                }
                DrawCentered(dl, font, unit * 28.0f, bc, ImGui::GetColorU32(s ? kGold : kText), labels[i]);
            }
        }
    }

    if (sState.noticeTimer > 0.0f && !sState.notice.empty()) {
        ImVec2 sz = font->CalcTextSizeA(unit * 24.0f, FLT_MAX, 0.0f, sState.notice.c_str());
        ImVec2 c(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y - unit * 100.0f);
        dl->AddRectFilled(ImVec2(c.x - sz.x * 0.5f - unit * 20.0f, c.y - sz.y * 0.5f - unit * 10.0f),
                          ImVec2(c.x + sz.x * 0.5f + unit * 20.0f, c.y + sz.y * 0.5f + unit * 10.0f),
                          IM_COL32(0, 0, 0, 200), unit * 8.0f);
        DrawCentered(dl, font, unit * 24.0f, c, ImGui::GetColorU32(kText), sState.notice.c_str());
    }

    if (sState.fadeAlpha > 0) {
        dl->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                          IM_COL32(0, 0, 0, sState.fadeAlpha));
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

namespace {
class RemixFileSelectWindow final : public Ship::GuiWindow {
  public:
    using GuiWindow::GuiWindow;
    void InitElement() override {
    }
    void DrawElement() override {
    }
    void UpdateElement() override {
    }
    void Draw() override {
        RemixFileSelect_Draw();
    }
};
} // namespace

std::shared_ptr<Ship::GuiWindow> RemixFileSelect_CreateWindow() {
    return std::make_shared<RemixFileSelectWindow>("gWindows.RemixFileSelect", "Remix File Select");
}
