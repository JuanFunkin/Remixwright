#include "RemixOcarinaHud.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <fast/Fast3dGui.h>
#include <ship/Context.h>
#include <imgui.h>
#include <ship/window/gui/GuiWindow.h>
#include <libultraship/bridge/consolevariablebridge.h>

#include "soh/cvar_prefixes.h"
#include "soh/ResourceManagerHelpers.h"
#include "RemixOcarinaMic.h"
#include "RemixItemSelector.h"
#include "RemixPauseMenu.h"
#include "RemixUi.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "variables.h"
#include "functions.h"
extern PlayState* gPlayState;
}

namespace {

struct SongEntry {
    const char* name;
    const char* description;
    int songId;
    int questItem;
    ImU32 color;
};

const SongEntry kSongs[] = {
    { "Zelda's Lullaby", "This mystical song from the royal family has strange powers.", OCARINA_SONG_LULLABY,
      QUEST_SONG_LULLABY, IM_COL32(230, 110, 170, 255) },
    { "Epona's Song", "A song to call a horse, and to have it listen to you.", OCARINA_SONG_EPONAS, QUEST_SONG_EPONA,
      IM_COL32(190, 130, 90, 255) },
    { "Saria's Song", "A cheerful tune from a forest friend, heard even from far away.", OCARINA_SONG_SARIAS,
      QUEST_SONG_SARIA, IM_COL32(110, 200, 110, 255) },
    { "Sun's Song", "Makes the day come sooner, or the night.", OCARINA_SONG_SUNS, QUEST_SONG_SUN,
      IM_COL32(245, 215, 80, 255) },
    { "Song of Time", "A song that opens what only time can open.", OCARINA_SONG_TIME, QUEST_SONG_TIME,
      IM_COL32(110, 170, 240, 255) },
    { "Song of Storms", "Calls the rain, and chases it away.", OCARINA_SONG_STORMS, QUEST_SONG_STORMS,
      IM_COL32(170, 170, 185, 255) },
    { "Minuet of Forest", "A song that takes you to the Sacred Forest Meadow.", OCARINA_SONG_MINUET, QUEST_SONG_MINUET,
      IM_COL32(90, 190, 100, 255) },
    { "Bolero of Fire", "A song that takes you to the crater of Death Mountain.", OCARINA_SONG_BOLERO,
      QUEST_SONG_BOLERO, IM_COL32(230, 90, 60, 255) },
    { "Serenade of Water", "A song that takes you to Lake Hylia.", OCARINA_SONG_SERENADE, QUEST_SONG_SERENADE,
      IM_COL32(70, 130, 235, 255) },
    { "Requiem of Spirit", "A song that takes you to the Desert Colossus.", OCARINA_SONG_REQUIEM, QUEST_SONG_REQUIEM,
      IM_COL32(235, 150, 60, 255) },
    { "Nocturne of Shadow", "A song that takes you to the Graveyard.", OCARINA_SONG_NOCTURNE, QUEST_SONG_NOCTURNE,
      IM_COL32(150, 90, 210, 255) },
    { "Prelude of Light", "A song that takes you to the Temple of Time.", OCARINA_SONG_PRELUDE, QUEST_SONG_PRELUDE,
      IM_COL32(240, 225, 110, 255) },
};
constexpr int kSongCount = sizeof(kSongs) / sizeof(kSongs[0]);
// The first six are the melodies, the rest the warp songs
constexpr int kGroupSize = 6;

// The five notes from low to high (D4 F4 A4 B4 D5) are played with A, C-Down, C-Right, C-Left and C-Up for now.
// The index is the same one the game uses for its ocarina buttons.

bool sSongbookOpen = false;
int sSelected = 0;
bool sPrevZ = false;
int sPrevStickDir = 0;
bool sPrevLeft = false;
bool sPrevRight = false;
bool sPrevUp = false;
bool sPrevDown = false;
bool sPrevA = false;
int sDemoStartFrame = 0;
bool sDemoPlaying = false; // "Listen to the melody": the game plays the song and the notes follow it

void StopDemo() {
    if (sDemoPlaying) {
        AudioOcarina_SetPlaybackSong(0, 0);
        sDemoPlaying = false;
    }
}

// Which note of the staff is sounding right now, -1 when none
int DemoNoteIndex() {
    if (!sDemoPlaying) {
        return -1;
    }
    const OcarinaStaff* staff = AudioOcarina_GetPlaybackStaff();
    if (staff->state == 0) {
        return -1;
    }
    return static_cast<int>(staff->pos) - 1;
}

bool OcarinaOut() {
    if (gPlayState == nullptr) {
        return false;
    }
    Player* player = GET_PLAYER(gPlayState);
    return player != nullptr && (player->stateFlags2 & PLAYER_STATE2_OCARINA_PLAYING);
}

bool Known(const SongEntry& s) {
    return CHECK_QUEST_ITEM(s.questItem);
}

// A custom texture, if the project ships one with this name. Otherwise nullptr and a drawn version is used.
ImTextureID CustomTexture(const char* name) {
    auto gui = std::dynamic_pointer_cast<Fast::Fast3dGui>(Ship::Context::GetRawInstance()->GetWindow()->GetGui());
    if (gui == nullptr) {
        return nullptr;
    }
    const std::string path = std::string("__OTR__textures/remix/") + name;
    if (!gui->HasTextureByName(name)) {
        if (!ResourceMgr_FileExists(path.c_str())) {
            return nullptr;
        }
        gui->LoadGuiTexture(name, path);
    }
    return gui->GetTextureByName(name);
}

// One of the game's own textures, tinted. Loaded the first time it is asked for.
ImTextureID GameTexture(const char* name, const char* path, ImVec4 tint) {
    auto gui = std::dynamic_pointer_cast<Fast::Fast3dGui>(Ship::Context::GetRawInstance()->GetWindow()->GetGui());
    if (gui == nullptr) {
        return nullptr;
    }
    if (!gui->HasTextureByName(name)) {
        // Loading a resource that is not there can take the game down, so look first
        if (!ResourceMgr_FileExists(path)) {
            return nullptr;
        }
        gui->LoadGuiTexture(name, path, "", tint);
    }
    return gui->GetTextureByName(name);
}

// The glyph of one of the game's ocarina buttons: 0 = A, 1 = C-Down, 2 = C-Right, 3 = C-Left, 4 = C-Up
void DrawNoteGlyph(ImDrawList* dl, ImVec2 c, float r, int button) {
    // The game's own button art: the round button with the A symbol, and the C arrows
    {
        const ImVec2 a(c.x - r, c.y - r);
        const ImVec2 b(c.x + r, c.y + r);
        if (button == 0) {
            ImTextureID bg = GameTexture("RemixGlyphABg", "__OTR__textures/parameter_static/gButtonBackgroundTex",
                                         ImVec4(0.27f, 0.58f, 1.0f, 1.0f));
            ImTextureID sym = GameTexture("RemixGlyphASym", "__OTR__textures/icon_item_static/gABtnSymbolTex",
                                          ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            if (bg != nullptr && sym != nullptr) {
                dl->AddImage(bg, a, b);
                dl->AddImage(sym, ImVec2(c.x - r * 0.75f, c.y - r * 0.5f), ImVec2(c.x + r * 0.75f, c.y + r * 0.5f));
                return;
            }
        } else {
            // The Ocarina is played with A, Y, X, L and R: the round button of the game, tinted, with its letter
            static const char* const letters[] = { "A", "Y", "X", "L", "R" };
            static const ImVec4 tints[] = { ImVec4(0.27f, 0.58f, 1.0f, 1.0f), ImVec4(0.95f, 0.78f, 0.2f, 1.0f),
                                            ImVec4(0.95f, 0.5f, 0.2f, 1.0f), ImVec4(0.55f, 0.75f, 0.55f, 1.0f),
                                            ImVec4(0.55f, 0.75f, 0.55f, 1.0f) };
            static const char* const names[] = { "", "RemixGlyphY", "RemixGlyphX", "RemixGlyphL", "RemixGlyphR" };
            ImTextureID bg = GameTexture(names[button], "__OTR__textures/parameter_static/gButtonBackgroundTex",
                                         tints[button]);
            if (bg != nullptr) {
                dl->AddImage(bg, a, b);
            } else {
                dl->AddCircleFilled(c, r, ImGui::ColorConvertFloat4ToU32(tints[button]), 24);
            }
            ImFont* font = ImGui::GetFont();
            const float size = r * 1.25f;
            const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, letters[button]);
            dl->AddText(font, size, ImVec2(c.x - ts.x * 0.5f + 1.0f, c.y - ts.y * 0.5f + 1.0f), IM_COL32(0, 0, 0, 160),
                        letters[button]);
            dl->AddText(font, size, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32(255, 255, 255, 255),
                        letters[button]);
            return;
        }
    }
    if (button == 0) {
        dl->AddCircleFilled(c, r, IM_COL32(70, 150, 255, 255), 24);
        dl->AddCircle(c, r, IM_COL32(255, 255, 255, 230), 24, 1.5f);
        ImFont* font = ImGui::GetFont();
        const float size = r * 1.3f;
        ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "A");
        dl->AddText(font, size, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32(255, 255, 255, 255), "A");
        return;
    }
    ImVec2 a;
    ImVec2 b;
    ImVec2 d;
    switch (button) {
        case 1: // down
            a = ImVec2(c.x - r, c.y - r * 0.7f);
            b = ImVec2(c.x + r, c.y - r * 0.7f);
            d = ImVec2(c.x, c.y + r);
            break;
        case 2: // right
            a = ImVec2(c.x - r * 0.7f, c.y - r);
            b = ImVec2(c.x - r * 0.7f, c.y + r);
            d = ImVec2(c.x + r, c.y);
            break;
        case 3: // left
            a = ImVec2(c.x + r * 0.7f, c.y - r);
            b = ImVec2(c.x + r * 0.7f, c.y + r);
            d = ImVec2(c.x - r, c.y);
            break;
        default: // up
            a = ImVec2(c.x - r, c.y + r * 0.7f);
            b = ImVec2(c.x + r, c.y + r * 0.7f);
            d = ImVec2(c.x, c.y - r);
            break;
    }
    dl->AddTriangleFilled(a, b, d, IM_COL32(255, 205, 60, 255));
    dl->AddTriangle(a, b, d, IM_COL32(255, 255, 255, 230), 1.5f);
}

// A hint chip: the ocarina buttons ("A", "CD", "CR", "CL", "CU") as glyphs, anything else as a small tag with text
float DrawChip(ImDrawList* dl, ImVec2 pos, float h, const char* label) {
    int note = -1;
    if (std::string(label) == "A") {
        note = 0;
    } else if (std::string(label) == "CD") {
        note = 1;
    } else if (std::string(label) == "CR") {
        note = 2;
    } else if (std::string(label) == "CL") {
        note = 3;
    } else if (std::string(label) == "CU") {
        note = 4;
    }
    if (note >= 0) {
        DrawNoteGlyph(dl, ImVec2(pos.x + h * 0.5f, pos.y + h * 0.5f), h * 0.5f, note);
        return h;
    }

    ImFont* font = ImGui::GetFont();
    const float size = h * 0.62f;
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
    const float w = std::max(h, ts.x + h * 0.5f);
    ImVec2 a(pos.x, pos.y);
    ImVec2 b(pos.x + w, pos.y + h);
    dl->AddRectFilled(a, b, IM_COL32(235, 235, 235, 245), h * 0.5f);
    dl->AddText(font, size, ImVec2(a.x + (w - ts.x) * 0.5f, a.y + (h - ts.y) * 0.5f), IM_COL32(30, 30, 30, 255),
                label);
    return w;
}

float TextWidth(float size, const char* text) {
    return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
}

void DrawText(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const char* text) {
    dl->AddText(ImGui::GetFont(), size, ImVec2(pos.x + 1.5f, pos.y + 1.5f), IM_COL32(0, 0, 0, 200), text);
    dl->AddText(ImGui::GetFont(), size, pos, color, text);
}

// Bottom line of hints
void DrawHints(ImDrawList* dl, ImVec2 vpPos, ImVec2 vpSize, float unit, bool songbook) {
    const float h = 24.0f * unit;
    const float size = 20.0f * unit;
    const float gap = 36.0f * unit;
    const float y = vpPos.y + vpSize.y - 44.0f * unit;

    struct Hint {
        const char* text;
        const char* chips[5];
        int chipCount;
    };
    Hint hints[4];
    int n = 0;
    if (!songbook) {
        hints[n++] = { "Check songbook", { "Z" }, 1 };
        hints[n++] = { "Play a note", { "CL", "CU", "CR", "CD", "A" }, 5 };
        hints[n++] = { "Cancel", { "B" }, 1 };
    } else {
        hints[n++] = { "Choose a song", { "Stick" }, 1 };
        if (Known(kSongs[sSelected])) {
            hints[n++] = { "Listen to the melody", { "A" }, 1 };
        }
        hints[n++] = { "Close the songbook", { "Z" }, 1 };
        hints[n++] = { "Cancel", { "B" }, 1 };
    }

    // Total width, to center the line
    float total = 0.0f;
    for (int i = 0; i < n; i++) {
        total += TextWidth(size, hints[i].text) + 8.0f * unit;
        for (int c = 0; c < hints[i].chipCount; c++) {
            {
                const std::string chip = hints[i].chips[c];
                const bool glyph = chip == "A" || chip == "CD" || chip == "CR" || chip == "CL" || chip == "CU";
                total += (glyph ? h : std::max(h, TextWidth(h * 0.62f, hints[i].chips[c]) + h * 0.5f)) + 4.0f * unit;
            }
        }
        if (i + 1 < n) {
            total += gap;
        }
    }
    // A soft band behind the line so it reads over any scene
    const float bandY = y - 14.0f * unit;
    dl->AddRectFilledMultiColor(ImVec2(vpPos.x, bandY), ImVec2(vpPos.x + vpSize.x, vpPos.y + vpSize.y),
                                IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 150),
                                IM_COL32(0, 0, 0, 150));

    float x = vpPos.x + (vpSize.x - total) * 0.5f;
    for (int i = 0; i < n; i++) {
        DrawText(dl, size, ImVec2(x, y + (h - size) * 0.5f - 2.0f * unit), IM_COL32(255, 255, 255, 255),
                 hints[i].text);
        x += TextWidth(size, hints[i].text) + 8.0f * unit;
        for (int c = 0; c < hints[i].chipCount; c++) {
            x += DrawChip(dl, ImVec2(x, y), h, hints[i].chips[c]) + 4.0f * unit;
        }
        x += gap;
    }
}

// One song of the ring: its own icon if the project has one, otherwise a colored disc with a note
void DrawSongIcon(ImDrawList* dl, ImVec2 c, float r, int index, bool known, bool selected) {
    const SongEntry& s = kSongs[index];
    ImTextureID tex = nullptr;
    if (known) {
        tex = CustomTexture((std::string("RemixSongIcon") + std::to_string(index)).c_str());
    } else {
        tex = CustomTexture("RemixSongLocked");
    }
    if (tex != nullptr) {
        dl->AddImage(tex, ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r));
    } else {
        dl->AddCircleFilled(c, r, IM_COL32(25, 25, 28, 235), 32);
        if (known) {
            dl->AddCircleFilled(c, r * 0.80f, s.color, 32);
            // The game's own note icon, the one of the pause menu
            const ImU32 col = s.color;
            const ImVec4 tint(1.0f, 1.0f, 1.0f, 1.0f);
            ImTextureID note = GameTexture("RemixSongNote", "__OTR__textures/icon_item_static/gSongNoteTex", tint);
            if (note != nullptr) {
                dl->AddImage(note, ImVec2(c.x - r * 0.62f, c.y - r * 0.62f), ImVec2(c.x + r * 0.62f, c.y + r * 0.62f),
                             ImVec2(0, 0), ImVec2(1, 1), IM_COL32(25, 25, 28, 255));
                (void)col;
            }
        } else {
            DrawText(dl, r * 1.1f, ImVec2(c.x - r * 0.22f, c.y - r * 0.55f), IM_COL32(150, 150, 150, 255), "?");
        }
    }
    if (selected) {
        dl->AddCircle(c, r + 3.0f, IM_COL32(255, 255, 255, 255), 40, 3.0f);
    }
}

// The list on the left: melodies and warp songs, each under its own heading
void DrawSongList(ImDrawList* dl, ImVec2 a, float width, float unit) {
    const float rowH = 31.0f * unit;
    float y = a.y;
    for (int i = 0; i < kSongCount; i++) {
        if (i % kGroupSize == 0) {
            y += i == 0 ? 0.0f : 12.0f * unit;
            const char* heading = i == 0 ? "Melodies" : "Warp Songs";
            RemixUi::Text(dl, 19.0f * unit, ImVec2(a.x + 6.0f * unit, y), RemixUi::kGold, heading);
            const float lineX = a.x + 16.0f * unit + RemixUi::TextWidth(19.0f * unit, heading);
            dl->AddLine(ImVec2(lineX, y + 11.0f * unit), ImVec2(a.x + width, y + 11.0f * unit), RemixUi::kCardEdge,
                        1.5f * unit);
            y += 28.0f * unit;
        }
        const bool known = Known(kSongs[i]);
        const bool sel = i == sSelected;
        const ImVec2 r0(a.x, y);
        const ImVec2 r1(a.x + width, y + rowH - 3.0f * unit);
        dl->AddRectFilled(r0, r1, sel ? IM_COL32(150, 108, 44, 255) : IM_COL32(0, 0, 0, 70), 4.0f * unit);
        if (sel) {
            dl->AddRect(r0, r1, RemixUi::kCream, 4.0f * unit, 0, 2.0f * unit);
        }
        const float mid = (r0.y + r1.y) * 0.5f;
        DrawSongIcon(dl, ImVec2(r0.x + 18.0f * unit, mid), 11.0f * unit, i, known, false);
        RemixUi::Text(dl, 19.0f * unit, ImVec2(r0.x + 38.0f * unit, mid - 9.5f * unit),
                      known ? RemixUi::kCream : RemixUi::kDim, known ? kSongs[i].name : "- - - - -");
        y += rowH;
    }
}

// The selected song on the right: its name, what it does, the staff and the buttons in order
void DrawSongDetail(ImDrawList* dl, ImVec2 a, ImVec2 b, float unit) {
    const SongEntry& s = kSongs[sSelected];
    const bool known = Known(s);
    const float cx = (a.x + b.x) * 0.5f;
    const float width = b.x - a.x;

    DrawSongIcon(dl, ImVec2(cx, a.y + 30.0f * unit), 28.0f * unit, sSelected, known, false);
    RemixUi::TextCentered(dl, 34.0f * unit, ImVec2(cx, a.y + 82.0f * unit), known ? RemixUi::kCream : RemixUi::kDim,
                          known ? s.name : "???");
    RemixUi::TextWrapped(dl, 18.0f * unit, cx, a.y + 108.0f * unit, width - 40.0f * unit, RemixUi::kDim,
                         known ? s.description : "You have not learned this song yet.");

    // Sheet of parchment with the five lines, the low note on the bottom one
    const ImVec2 p0(a.x + 10.0f * unit, a.y + 166.0f * unit);
    const ImVec2 p1(b.x - 10.0f * unit, p0.y + 170.0f * unit);
    dl->AddRectFilledMultiColor(p0, p1, IM_COL32(240, 228, 195, 255), IM_COL32(232, 217, 180, 255),
                                IM_COL32(214, 195, 152, 255), IM_COL32(226, 209, 168, 255));
    dl->AddRect(p0, p1, IM_COL32(140, 108, 62, 255), 2.0f * unit, 0, 3.0f * unit);
    const float staffTop = p0.y + 41.0f * unit;
    const float lineGap = 22.0f * unit;
    const float staffL = p0.x + 28.0f * unit;
    const float staffR = p1.x - 28.0f * unit;
    for (int i = 0; i < 5; i++) {
        const float y = staffTop + lineGap * i;
        dl->AddLine(ImVec2(p0.x + 14.0f * unit, y), ImVec2(p1.x - 14.0f * unit, y), IM_COL32(110, 82, 48, 190),
                    1.5f * unit);
    }
    if (!known) {
        return;
    }

    const OcarinaSongButtons& song = gOcarinaSongButtons[s.songId];
    const float step = (staffR - staffL) / 8.0f;
    const float startX = cx - step * song.numButtons * 0.5f;
    const int playing = DemoNoteIndex();
    for (int i = 0; i < song.numButtons; i++) {
        const int btn = std::clamp<int>(song.buttonsIndex[i], 0, 4);
        const ImVec2 at(startX + step * (i + 0.5f), staffTop + lineGap * (4 - btn));
        // While the melody plays, the current note lights up
        if (playing == i) {
            dl->AddCircleFilled(at, 26.0f * unit, IM_COL32(255, 190, 40, 170), 24);
        }
        DrawNoteGlyph(dl, at, (playing == i ? 17.0f : 14.0f) * unit, btn);
    }

    // The same notes in a row, to read them in order at a glance
    const float seqY = p1.y + 34.0f * unit;
    const float seqStep = 40.0f * unit;
    const float seqX = cx - seqStep * song.numButtons * 0.5f;
    for (int i = 0; i < song.numButtons; i++) {
        const ImVec2 at(seqX + seqStep * (i + 0.5f), seqY);
        dl->AddRectFilled(ImVec2(at.x - 18.0f * unit, at.y - 18.0f * unit),
                          ImVec2(at.x + 18.0f * unit, at.y + 18.0f * unit),
                          playing == i ? IM_COL32(150, 108, 44, 255) : IM_COL32(0, 0, 0, 120), 4.0f * unit);
        DrawNoteGlyph(dl, at, 13.0f * unit, std::clamp<int>(song.buttonsIndex[i], 0, 4));
    }
    RemixUi::TextCentered(dl, 18.0f * unit, ImVec2(cx, seqY + 40.0f * unit), RemixUi::kGold,
                          sDemoPlaying ? "Playing..." : "Press A to listen");
}

void DrawSongbook(ImDrawList* dl, ImVec2 vpPos, ImVec2 vpSize, float unit) {
    dl->AddRectFilled(vpPos, ImVec2(vpPos.x + vpSize.x, vpPos.y + vpSize.y), IM_COL32(0, 0, 0, 140));

    // Fits narrow windows too
    unit = std::min(unit, vpSize.x / 1000.0f);
    const float cx = vpPos.x + vpSize.x * 0.5f;
    const float cy = vpPos.y + vpSize.y * 0.51f;
    const ImVec2 a(cx - 450.0f * unit, cy - 265.0f * unit);
    const ImVec2 b(cx + 450.0f * unit, cy + 265.0f * unit);
    RemixUi::Panel(dl, a, b, 18.0f * unit, RemixUi::kWoodDark, RemixUi::kCardEdge, 3.0f * unit);

    int learned = 0;
    for (const SongEntry& s : kSongs) {
        learned += Known(s) ? 1 : 0;
    }
    RemixUi::TextCentered(dl, 30.0f * unit, ImVec2(cx, a.y + 30.0f * unit), RemixUi::kGold, "Songs");
    const std::string count = std::to_string(learned) + " / " + std::to_string(kSongCount);
    RemixUi::Text(dl, 19.0f * unit,
                  ImVec2(b.x - 30.0f * unit - RemixUi::TextWidth(19.0f * unit, count.c_str()), a.y + 21.0f * unit),
                  RemixUi::kDim, count);
    dl->AddLine(ImVec2(a.x + 24.0f * unit, a.y + 55.0f * unit), ImVec2(b.x - 24.0f * unit, a.y + 55.0f * unit),
                RemixUi::kCardEdge, 2.0f * unit);

    DrawSongList(dl, ImVec2(a.x + 30.0f * unit, a.y + 68.0f * unit), 300.0f * unit, unit);
    DrawSongDetail(dl, ImVec2(a.x + 360.0f * unit, a.y + 66.0f * unit), ImVec2(b.x - 26.0f * unit, b.y), unit);
}

// A small line of text in the corner: what the microphone is doing
// A small microphone, drawn with shapes: capsule, holder and stand
void DrawMicIcon(ImDrawList* dl, ImVec2 c, float h, ImU32 color) {
    const float w = h * 0.34f;
    dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.1f), color, w * 0.5f);
    const float r = w * 0.95f;
    dl->PathArcTo(ImVec2(c.x, c.y - h * 0.02f), r, 0.0f, 3.14159f, 16);
    dl->PathStroke(color, 0, h * 0.075f);
    dl->AddLine(ImVec2(c.x, c.y + r - h * 0.02f), ImVec2(c.x, c.y + h * 0.5f), color, h * 0.075f);
    dl->AddLine(ImVec2(c.x - w * 0.6f, c.y + h * 0.5f), ImVec2(c.x + w * 0.6f, c.y + h * 0.5f), color, h * 0.075f);
}

// Top of the screen: what the microphone hears. The bar is its loudness (the mark is how loud a sound must be to
// count) and the five notes light up as they are heard.
void DrawMicStatus(ImDrawList* dl, ImVec2 vpPos, ImVec2 vpSize, float unit) {
    const int status = RemixOcarinaMic_GetStatus();
    const char* text = "Hum or whistle a note";
    ImU32 color = IM_COL32(255, 175, 60, 255);
    if (status == 3) {
        text = "Listening";
        color = IM_COL32(120, 230, 130, 255);
    } else if (status == 1) {
        text = "Microphone not available";
        color = IM_COL32(255, 110, 100, 255);
    }
    const float cx = vpPos.x + vpSize.x * 0.5f;
    const ImVec2 a(cx - 250.0f * unit, vpPos.y + 14.0f * unit);
    const ImVec2 b(cx + 250.0f * unit, a.y + 62.0f * unit);
    RemixUi::Panel(dl, a, b, 12.0f * unit, IM_COL32(20, 14, 10, 220), RemixUi::kCardEdge, 2.0f * unit);
    DrawMicIcon(dl, ImVec2(a.x + 30.0f * unit, a.y + 31.0f * unit), 34.0f * unit, color);
    RemixUi::Text(dl, 18.0f * unit, ImVec2(a.x + 54.0f * unit, a.y + 10.0f * unit), color, text);

    const ImVec2 m0(a.x + 54.0f * unit, a.y + 39.0f * unit);
    const float barW = 190.0f * unit;
    const float volume = std::sqrt(RemixOcarinaMic_GetVolume());
    dl->AddRectFilled(m0, ImVec2(m0.x + barW, m0.y + 9.0f * unit), IM_COL32(0, 0, 0, 200), 4.0f * unit);
    dl->AddRectFilled(m0, ImVec2(m0.x + barW * volume, m0.y + 9.0f * unit), color, 4.0f * unit);
    const float gateX = m0.x + barW * std::sqrt(RemixOcarinaMic_GetGate());
    dl->AddLine(ImVec2(gateX, m0.y - 3.0f * unit), ImVec2(gateX, m0.y + 12.0f * unit), RemixUi::kCream, 2.0f * unit);

    const int held = RemixOcarinaMic_GetNote();
    const int heard = RemixOcarinaMic_GetHeardNote();
    for (int i = 0; i < 5; i++) {
        const ImVec2 at(a.x + (282.0f + i * 45.0f) * unit, a.y + 31.0f * unit);
        if (i == held) {
            dl->AddCircleFilled(at, 22.0f * unit, IM_COL32(255, 200, 60, 190), 24);
        } else if (i == heard) {
            dl->AddCircle(at, 20.0f * unit, RemixUi::kCream, 24, 2.0f * unit);
        }
        DrawNoteGlyph(dl, at, (i == held ? 17.0f : 14.0f) * unit, i);
    }
}

// Songbook input: Z opens and closes it, left and right (stick or D-pad) move through the songs
void UpdateSongbookInput() {
    const Input& in = gPlayState->state.input[0];
    const bool z = (in.cur.button & BTN_Z) != 0;
    if (z && !sPrevZ) {
        sSongbookOpen = !sSongbookOpen;
        if (sSongbookOpen) {
            // Start on a song Link knows
            for (int i = 0; i < kSongCount; i++) {
                if (Known(kSongs[(sSelected + i) % kSongCount])) {
                    sSelected = (sSelected + i) % kSongCount;
                    break;
                }
            }
        }
    }
    sPrevZ = z;

    if (!sSongbookOpen) {
        StopDemo();
        sPrevA = false;
        return;
    }
    // A: listen to the melody of the selected song
    const bool a = (in.cur.button & BTN_A) != 0;
    if (a && !sPrevA && Known(kSongs[sSelected])) {
        // The game's own song playback: it plays the real melody with the ocarina that is out
        AudioOcarina_SetPlaybackSong(kSongs[sSelected].songId + 1, 1);
        sDemoPlaying = true;
        sDemoStartFrame = ImGui::GetFrameCount();
    }
    sPrevA = a;
    // The game reports the playback a moment after it is started; once it reports nothing, the melody is over
    if (sDemoPlaying && AudioOcarina_GetPlaybackStaff()->state == 0 &&
        ImGui::GetFrameCount() - sDemoStartFrame > 20) {
        sDemoPlaying = false;
    }
    // Up and down walk the list, left and right jump between melodies and warp songs
    const bool left = (in.cur.button & BTN_DLEFT) != 0;
    const bool right = (in.cur.button & BTN_DRIGHT) != 0;
    const bool up = (in.cur.button & BTN_DUP) != 0;
    const bool down = (in.cur.button & BTN_DDOWN) != 0;
    int stick = 0; // 1 left, 2 right, 3 up, 4 down
    if (std::abs(in.cur.stick_y) > 40 && std::abs(in.cur.stick_y) >= std::abs(in.cur.stick_x)) {
        stick = in.cur.stick_y > 0 ? 3 : 4;
    } else if (std::abs(in.cur.stick_x) > 40) {
        stick = in.cur.stick_x > 0 ? 2 : 1;
    }
    const int pushed = stick != sPrevStickDir ? stick : 0;
    int move = 0;
    if ((up && !sPrevUp) || pushed == 3) {
        move = -1;
    } else if ((down && !sPrevDown) || pushed == 4) {
        move = 1;
    } else if ((left && !sPrevLeft) || (right && !sPrevRight) || pushed == 1 || pushed == 2) {
        move = kGroupSize;
    }
    sPrevStickDir = stick;
    sPrevLeft = left;
    sPrevRight = right;
    sPrevUp = up;
    sPrevDown = down;
    if (move != 0) {
        sSelected = (sSelected + move + kSongCount) % kSongCount;
        StopDemo();
    }
}

void RemixOcarinaHud_Draw() {
    const bool out = OcarinaOut();
    // Microphone: opens only while the ocarina is out and the option is on
    RemixOcarinaMic_Update(out ? 1 : 0);

    if (!out) {
        StopDemo();
        sSongbookOpen = false;
        sPrevZ = false;
        return;
    }
    if (!CVarGetInteger(CVAR_ENHANCEMENT("RemixOcarinaHud"), 1)) {
        sSongbookOpen = false;
        return;
    }
    UpdateSongbookInput();

    // Drawn on the background list of the game's view: part of the screen, nothing to drag or resize
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList(vp);
    const float unit = vp->Size.y / 720.0f;

    if (sSongbookOpen) {
        DrawSongbook(dl, vp->Pos, vp->Size, unit);
    }
    if (!sSongbookOpen && CVarGetInteger(CVAR_SETTING("RemixOcarinaMic.Enabled"), 0)) {
        DrawMicStatus(dl, vp->Pos, vp->Size, unit);
    }
    DrawHints(dl, vp->Pos, vp->Size, unit, sSongbookOpen);
}

class RemixOcarinaHudWindow final : public Ship::GuiWindow {
  public:
    using GuiWindow::GuiWindow;
    void InitElement() override {
    }
    void DrawElement() override {
    }
    void UpdateElement() override {
    }
    void Draw() override {
        RemixOcarinaHud_Draw();
        RemixItemSelector_Draw();
        RemixPauseMenu_Draw();
    }
};

} // namespace

extern "C" int RemixOcarinaHud_SongbookOpen(void) {
    return sSongbookOpen ? 1 : 0;
}

std::shared_ptr<Ship::GuiWindow> RemixOcarinaHud_CreateWindow() {
    return std::make_shared<RemixOcarinaHudWindow>("gWindows.RemixOcarinaHud", "Remix Ocarina HUD");
}
