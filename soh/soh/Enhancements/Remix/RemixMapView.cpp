#include "RemixMapView.h"
#include "RemixUi.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <fast/Fast3dWindow.h>
#include <fast/interpreter.h>
#include <fast/backends/gfx_rendering_api.h>
#include <ship/Context.h>
#include <libultraship/bridge/consolevariablebridge.h>
#include <libultraship/bridge/resourcebridge.h>

#include "soh/cvar_prefixes.h"
#include "soh/util.h"
#include "soh/ResourceManagerHelpers.h"
#include "textures/icon_item_dungeon_static/icon_item_dungeon_static.h"
#include "textures/icon_item_field_static/icon_item_field_static.h"
#include "textures/parameter_static/parameter_static.h"

extern "C" {
#include "z64.h"
#include "functions.h"
#include "macros.h"
#include "variables.h"
#include "z64item.h"
void KaleidoScope_UpdateWorldMapPoints(PlayState* play);
const char* KaleidoScope_GetDungeonMapTex(s32 index);
extern PauseMapMarksData gPauseMapMarkDataTable[];
extern PauseMapMarksData gPauseMapMarkDataTableMasterQuest[];
}

namespace {

enum Format { FMT_RGBA16, FMT_IA8, FMT_IA4, FMT_I4, FMT_CI4, FMT_CI8 };

struct Picture {
    int id = -1;
    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
};

std::map<std::string, Picture> sPictures;
int sFloor = 0;    // floor of the dungeon being looked at
int sPoint = -1;   // place of the world map under the cursor
float sGlideX = 0; // where the cursor of the world map is drawn, on its way to the place
float sGlideY = 0;

Fast::GfxRenderingAPI* Renderer() {
    auto window = std::dynamic_pointer_cast<Fast::Fast3dWindow>(Ship::Context::GetRawInstance()->GetWindow());
    if (window == nullptr) {
        return nullptr;
    }
    auto interpreter = window->GetInterpreterWeak().lock();
    return interpreter == nullptr ? nullptr : interpreter->GetCurrentRenderingAPI();
}

// The picture called `name`, uploaded again only when its pixels changed. Small pixel art is enlarged first, so that
// it stays crisp without looking jagged.
ImTextureID Upload(const std::string& name, const std::vector<uint8_t>& rgba, int w, int h) {
    Fast::GfxRenderingAPI* api = Renderer();
    if (api == nullptr || rgba.size() < static_cast<size_t>(w) * h * 4) {
        return nullptr;
    }
    Picture& picture = sPictures[name];
    if (picture.id < 0 || picture.pixels != rgba || picture.w != w || picture.h != h) {
        if (picture.id < 0) {
            picture.id = api->NewTexture();
        }
        picture.pixels = rgba;
        picture.w = w;
        picture.h = h;
        const int scale = std::max(1, std::min(4, 768 / std::max(w, h)));
        std::vector<uint8_t> big(static_cast<size_t>(w) * h * scale * scale * 4);
        for (int y = 0; y < h * scale; y++) {
            for (int x = 0; x < w * scale; x++) {
                std::memcpy(&big[(static_cast<size_t>(y) * w * scale + x) * 4],
                            &rgba[(static_cast<size_t>(y / scale) * w + x / scale) * 4], 4);
            }
        }
        api->SelectTexture(0, picture.id);
        api->SetSamplerParameters(0, true, 2 /* clamp */, 2);
        api->UploadTexture(big.data(), w * scale, h * scale);
    }
    return api->GetTextureById(picture.id);
}

void Rgba16(const uint8_t* in, uint8_t* out) {
    out[0] = static_cast<uint8_t>((in[0] >> 3) * 255 / 31);
    out[1] = static_cast<uint8_t>((((in[0] & 7) << 2) | (in[1] >> 6)) * 255 / 31);
    out[2] = static_cast<uint8_t>(((in[1] >> 1) & 31) * 255 / 31);
    out[3] = (in[1] & 1) ? 255 : 0;
}

std::vector<uint8_t> Decode(const uint8_t* data, int w, int h, Format format, const uint8_t* palette = nullptr) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        uint8_t* p = &out[static_cast<size_t>(i) * 4];
        const uint8_t nibble = (format == FMT_IA4 || format == FMT_I4 || format == FMT_CI4)
                                   ? static_cast<uint8_t>((data[i / 2] >> ((i & 1) ? 0 : 4)) & 0xF)
                                   : 0;
        switch (format) {
            case FMT_RGBA16:
                Rgba16(&data[i * 2], p);
                break;
            case FMT_IA8:
                p[0] = p[1] = p[2] = static_cast<uint8_t>((data[i] >> 4) * 17);
                p[3] = static_cast<uint8_t>((data[i] & 0xF) * 17);
                break;
            case FMT_IA4:
                p[0] = p[1] = p[2] = static_cast<uint8_t>((nibble >> 1) * 255 / 7);
                p[3] = (nibble & 1) ? 255 : 0;
                break;
            case FMT_I4:
                p[0] = p[1] = p[2] = 255;
                p[3] = static_cast<uint8_t>(nibble * 17);
                break;
            case FMT_CI4:
                Rgba16(&palette[nibble * 2], p);
                break;
            case FMT_CI8:
                Rgba16(&palette[data[i] * 2], p);
                break;
        }
    }
    return out;
}

// A texture of the game by its path, decoded once
ImTextureID Art(const char* path, int w, int h, Format format, const char* palettePath = nullptr) {
    auto found = sPictures.find(path);
    Fast::GfxRenderingAPI* api = Renderer();
    if (found != sPictures.end() && found->second.id >= 0 && api != nullptr) {
        return api->GetTextureById(found->second.id);
    }
    const uint8_t* data = static_cast<const uint8_t*>(ResourceGetDataByName(path));
    const uint8_t* palette =
        palettePath != nullptr ? static_cast<const uint8_t*>(ResourceGetDataByName(palettePath)) : nullptr;
    if (data == nullptr || (palettePath != nullptr && palette == nullptr)) {
        return nullptr;
    }
    // A texture pack can replace these with larger RGBA pictures
    if (ResourceMgr_TexIsRaw(path)) {
        const int rw = ResourceGetTexWidthByName(path), rh = ResourceGetTexHeightByName(path);
        if (ResourceGetTexSizeByName(path) >= static_cast<size_t>(rw) * rh * 4) {
            return Upload(path, std::vector<uint8_t>(data, data + static_cast<size_t>(rw) * rh * 4), rw, rh);
        }
    }
    return Upload(path, Decode(data, w, h, format, palette), w, h);
}

struct MapCanvas {
    ImDrawList* dl;
    ImVec2 origin;
    float u;

    ImVec2 P(float x, float y) const {
        return ImVec2(origin.x + x * u, origin.y + y * u);
    }
    void Image(ImTextureID tex, float x, float y, float w, float h, ImU32 tint = IM_COL32_WHITE,
               bool mirrored = false) const {
        if (tex != nullptr) {
            dl->AddImage(tex, P(x, y), P(x + w, y + h), ImVec2(mirrored ? 1.0f : 0.0f, 0),
                         ImVec2(mirrored ? 0.0f : 1.0f, 1), tint);
        }
    }
    void Text(float size, float x, float y, ImU32 color, const std::string& text) const {
        RemixUi::Text(dl, size * u, P(x, y), color, text);
    }
    void Centered(float size, float x, float y, ImU32 color, const std::string& text) const {
        RemixUi::TextCentered(dl, size * u, P(x, y), color, text);
    }
};

const ImU32 kInk = IM_COL32(66, 44, 24, 255);
const ImU32 kWhite = IM_COL32(255, 255, 255, 255);

float Pulse() {
    return 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 5.0f);
}

bool Mirrored() {
    return CVarGetInteger(CVAR_ENHANCEMENT("MirroredWorld"), 0) != 0;
}

// ---- Dungeons ----

bool FloorKnown(PlayState* play, int floor) {
    const int index = gSaveContext.mapIndex;
    return gMapData->floorID[play->interfaceCtx.unk_25A][floor] != 0 &&
           ((gSaveContext.sceneFlags[index].floors & gBitFlags[floor]) ||
            CHECK_DUNGEON_ITEM(DUNGEON_MAP, index));
}

std::string FloorName(PlayState* play, int floor) {
    const int id = gMapData->floorID[play->interfaceCtx.unk_25A][floor];
    return id <= 8 ? std::to_string(9 - id) + "F" : "B" + std::to_string(id - 8);
}

// The two halves of a floor, joined, in the colours of the rooms Link has seen. `room` gets the room he is in.
bool FloorPicture(PlayState* play, int floor, ImTextureID& floorTex, ImTextureID& roomTex, float& hereX, float& hereY) {
    InterfaceContext* interfaceCtx = &play->interfaceCtx;
    const int index = gSaveContext.mapIndex;
    const int texture = R_MAP_TEX_INDEX_BASE + gMapData->floorTexIndexOffset[index][floor];

    // The game works the colours out into its minimap palette: borrow it and put it back
    u8 saved[32];
    u8 palette[32];
    const auto savedIndex = interfaceCtx->mapPaletteIndex;
    std::memcpy(saved, interfaceCtx->mapPalette, sizeof(saved));
    Map_SetFloorPalettesData(play, floor);
    std::memcpy(palette, interfaceCtx->mapPalette, sizeof(palette));
    std::memcpy(interfaceCtx->mapPalette, saved, sizeof(saved));
    interfaceCtx->mapPaletteIndex = savedIndex;

    std::vector<uint8_t> pixels(96 * 85 * 4, 0);
    std::vector<uint8_t> mask(96 * 85 * 4, 0);
    float sumX = 0, sumY = 0;
    int count = 0;
    for (int half = 0; half < 2; half++) {
        const char* name = KaleidoScope_GetDungeonMapTex(texture + half);
        const uint8_t* data = name == nullptr ? nullptr : static_cast<const uint8_t*>(ResourceGetDataByName(name));
        if (data == nullptr) {
            return false;
        }
        for (int i = 0; i < 48 * 85; i++) {
            const int value = (data[i / 2] >> ((i & 1) ? 0 : 4)) & 0xF;
            const int x = half * 48 + i % 48, y = i / 48;
            uint8_t* p = &pixels[(static_cast<size_t>(y) * 96 + x) * 4];
            uint8_t color[4];
            Rgba16(&palette[value * 2], color);
            if (color[3] != 0) {
                // Ink for the outlines, a soft blue for the rooms
                const bool outline = color[0] + color[1] + color[2] < 40;
                p[0] = outline ? 66 : 72;
                p[1] = outline ? 44 : 118;
                p[2] = outline ? 24 : 156;
                p[3] = 255;
            }
            if (value == savedIndex && value != 0 && value != 15 && floor == VREG(30)) {
                std::memset(&mask[(static_cast<size_t>(y) * 96 + x) * 4], 255, 4);
                sumX += x;
                sumY += y;
                count++;
            }
        }
    }
    hereX = count > 0 ? sumX / count : -1.0f;
    hereY = count > 0 ? sumY / count : -1.0f;
    floorTex = Upload("dungeon", pixels, 96, 85);
    roomTex = Upload("dungeon_room", mask, 96, 85);
    return floorTex != nullptr;
}

void DrawDungeon(PlayState* play, const MapCanvas& v) {
    const int index = gSaveContext.mapIndex;
    const bool compass = CHECK_DUNGEON_ITEM(DUNGEON_COMPASS, index) != 0;
    const bool mirrored = Mirrored();
    const float scale = 7.0f;
    const float left = 800 - 48 * scale, top = 215;

    v.dl->AddRectFilled(v.P(left - 30, top - 8), v.P(left + 96 * scale + 30, top + 85 * scale + 8),
                        IM_COL32(120, 84, 44, 60), 18 * v.u);
    v.dl->AddRect(v.P(left - 30, top - 8), v.P(left + 96 * scale + 30, top + 85 * scale + 8), kInk, 18 * v.u, 0,
                  3 * v.u);

    ImTextureID floorTex = nullptr;
    ImTextureID roomTex = nullptr;
    float hereX = -1, hereY = -1;
    if (FloorKnown(play, sFloor) && FloorPicture(play, sFloor, floorTex, roomTex, hereX, hereY)) {
        v.Image(floorTex, left, top, 96 * scale, 85 * scale, IM_COL32_WHITE, mirrored);
        // The room Link is in breathes
        v.Image(roomTex, left, top, 96 * scale, 85 * scale,
                IM_COL32(255, 226, 90, static_cast<int>(60 + 150 * Pulse())), mirrored);

        if (compass) {
            const PauseMapMarksData* table =
                ResourceMgr_IsGameMasterQuest() ? gPauseMapMarkDataTableMasterQuest : gPauseMapMarkDataTable;
            const int texture = R_MAP_TEX_INDEX_BASE + gMapData->floorTexIndexOffset[index][sFloor];
            const PauseMapMarkData* mark = &table[texture >> 1][0];
            for (int set = 0; set < 3 && mark->markType != PAUSE_MAP_MARK_NONE; set++, mark++) {
                for (int i = 0; i < mark->count; i++) {
                    const PauseMapMarkPoint& point = mark->points[i];
                    const bool boss = mark->markType == PAUSE_MAP_MARK_BOSS;
                    if (!boss && Flags_GetTreasure(play, point.chestFlag)) {
                        continue;
                    }
                    const float px = mirrored ? 96.0f - point.x : point.x;
                    const float size = (boss ? 8.0f + Pulse() * 2.0f : 8.0f) * scale;
                    const float cx = left + px * scale, cy = top + (7.0f - point.y) * scale;
                    v.Image(boss ? Art(gMapBossIconTex, 8, 8, FMT_IA8) : Art(gMapChestIconTex, 8, 8, FMT_RGBA16),
                            cx - size / 2, cy - size / 2, size, size,
                            boss ? IM_COL32(190, 40, 30, 255) : IM_COL32_WHITE);
                }
            }
        }
        if (hereX >= 0) {
            const float px = mirrored ? 96.0f - hereX : hereX;
            const float bob = std::sin(static_cast<float>(ImGui::GetTime()) * 4.0f) * 6.0f;
            v.Image(Art(gDungeonMapLinkHeadTex, 16, 16, FMT_RGBA16), left + px * scale - 32,
                    top + hereY * scale - 52 + bob, 64, 64);
        }
    } else {
        v.Centered(34, 800, 510, kInk, "You have not been to this floor.");
    }

    // The floors, top one first
    int row = 0;
    for (int floor = 0; floor < 8; floor++) {
        if (gMapData->floorID[play->interfaceCtx.unk_25A][floor] == 0) {
            continue;
        }
        const float y = 290.0f + row * 70.0f;
        const bool known = FloorKnown(play, floor);
        const bool here = floor == sFloor;
        const float grow = here ? 8.0f : 0.0f;
        v.dl->AddRectFilled(v.P(150 - grow, y - 28), v.P(270 + grow, y + 28),
                            here ? IM_COL32(146, 108, 28, 255) : IM_COL32(110, 78, 42, known ? 210 : 90), 6 * v.u);
        if (here) {
            v.dl->AddRect(v.P(147 - grow, y - 31), v.P(273 + grow, y + 31),
                          IM_COL32(255, 255, 255, static_cast<int>(170 + 85 * Pulse())), 8 * v.u, 0, 4 * v.u);
        }
        v.Centered(32, 210, y, known ? kWhite : IM_COL32(230, 210, 170, 130), known ? FloorName(play, floor) : "?");
        if (floor == VREG(30)) {
            v.Image(Art(gDungeonMapLinkHeadTex, 16, 16, FMT_RGBA16), 88, y - 26, 52, 52);
        }
        if (compass && index < 8 && floor == gMapData->bossFloor[index]) {
            v.Image(Art(gDungeonMapSkullTex, 16, 16, FMT_RGBA16), 288, y - 24, 48, 48);
        }
        row++;
    }

    // Keys, boss key, compass and map
    const struct {
        int item;
        int flag;
    } things[3] = { { ITEM_KEY_BOSS, DUNGEON_KEY_BOSS },
                    { ITEM_COMPASS, DUNGEON_COMPASS },
                    { ITEM_DUNGEON_MAP, DUNGEON_MAP } };
    for (int i = 0; i < 4; i++) {
        const float y = 330.0f + i * 103.0f;
        v.dl->AddRectFilled(v.P(1449, y - 45), v.P(1537, y + 45), IM_COL32(110, 78, 42, 200), 4 * v.u);
        v.dl->AddRect(v.P(1449, y - 45), v.P(1537, y + 45), kInk, 4 * v.u, 0, 4 * v.u);
        if (i == 0) {
            const int keys = std::max<int>(0, gSaveContext.inventory.dungeonKeys[index]);
            v.Image(RemixUi::ItemIcon(ITEM_KEY_SMALL), 1460, y - 33, 66, 66);
            v.Text(32, 1512, y + 8, kWhite, std::to_string(keys));
        } else {
            const bool have = CHECK_DUNGEON_ITEM(things[i - 1].flag, index) != 0;
            v.Image(RemixUi::ItemIcon(things[i - 1].item), 1457, y - 36, 72, 72,
                    have ? IM_COL32_WHITE : IM_COL32(40, 28, 16, 120));
        }
    }
}

// ---- The world ----

// The pictures of the world map are placed with the numbers of the original screen. Its map is 216 x 128 with the
// origin in the middle and y going up.
const float kWorldScale = 4.7f;
const float kWorldLeft = 800 - 108 * kWorldScale;
const float kWorldTop = 228;

float WorldX(float x) {
    const float px = x + 108.0f;
    return kWorldLeft + (Mirrored() ? 216.0f - px : px) * kWorldScale;
}

float WorldY(float y) {
    return kWorldTop + (58.0f - y) * kWorldScale;
}

const int kDotX[12] = { -93, -67, -56, -33, -10, 1, 14, 24, 35, 58, 74, 89 };
const int kDotY[12] = { 31, 27, 15, -49, 8, 38, 7, 47, 30, 1, -9, 25 };
const char* const kPlaces[12] = { "Haunted Wasteland", "Gerudo's Fortress", "Gerudo Valley",
                                  "Lake Hylia",        "Lon Lon Ranch",     "Hyrule Castle",
                                  "Hyrule Field",      "Death Mountain",    "Kakariko Village",
                                  "Lost Woods",        "Kokiri Forest",     "Zora's Domain" };

float PointX(int i) {
    return WorldX(kDotX[i] + 4.0f);
}

float PointY(int i) {
    return WorldY(kDotY[i] - 4.0f);
}

void DrawWorld(PlayState* play, const MapCanvas& v) {
    PauseContext* pauseCtx = &play->pauseCtx;
    const bool mirrored = Mirrored();
    const float s = kWorldScale;

    v.dl->AddRectFilled(v.P(kWorldLeft - 12, kWorldTop - 12), v.P(kWorldLeft + 216 * s + 12, kWorldTop + 128 * s + 12),
                        IM_COL32(90, 60, 30, 255), 10 * v.u);
    v.Image(Art(gWorldMapImageTex, 216, 128, FMT_CI8, gWorldMapImageTLUT), kWorldLeft, kWorldTop, 216 * s, 128 * s,
            IM_COL32_WHITE, mirrored);

    // Clouds hide what has not been visited
    static const char* const kClouds[16] = {
        gWorldMapCloud16Tex, gWorldMapCloud15Tex, gWorldMapCloud14Tex, gWorldMapCloud13Tex,
        gWorldMapCloud12Tex, gWorldMapCloud11Tex, gWorldMapCloud10Tex, gWorldMapCloud9Tex,
        gWorldMapCloud8Tex,  gWorldMapCloud7Tex,  gWorldMapCloud6Tex,  gWorldMapCloud5Tex,
        gWorldMapCloud4Tex,  gWorldMapCloud3Tex,  gWorldMapCloud2Tex,  gWorldMapCloud1Tex,
    };
    static const int kCloudFlag[16] = { 5, 0, 19, 14, 15, 1, 2, 16, 18, 3, 7, 8, 9, 12, 11, 6 };
    static const int kCloudX[16] = { 47, -49, -17, -15, -9, 24, 43, 14, 9, 38, 82, 71, -76, -87, -108, -54 };
    static const int kCloudY[16] = { 15, 40, 11, 45, 52, 37, 36, 57, 54, 33, 31, 45, 32, 42, 49, -10 };
    static const int kCloudW[16] = { 32, 112, 32, 48, 32, 32, 32, 48, 32, 64, 32, 48, 48, 48, 48, 64 };
    static const int kCloudH[16] = { 24, 72, 13, 22, 19, 20, 19, 27, 14, 26, 22, 21, 49, 32, 45, 60 };
    for (int i = 0; i < 16; i++) {
        if (gSaveContext.worldMapAreaData & gBitFlags[kCloudFlag[i]]) {
            continue;
        }
        // The clouds drift a little
        const float drift = std::sin(static_cast<float>(ImGui::GetTime()) * 0.6f + i) * 3.0f;
        const float x = WorldX(static_cast<float>(kCloudX[i])) - (mirrored ? kCloudW[i] * s : 0);
        v.Image(Art(kClouds[i], kCloudW[i], kCloudH[i], FMT_I4), x + drift, WorldY(static_cast<float>(kCloudY[i])),
                kCloudW[i] * s, kCloudH[i] * s, IM_COL32(235, 235, 235, 255), mirrored);
    }

    // The area Link is in
    static const int kBoxX[22] = { -41, 19, 44, 40, 49, 51,  -49, 83,  80, -67, 50,
                                   -109, -76, -86, -10, -6, 19,  24,  11,  -17, 37,  -6 };
    static const int kBoxW[22] = { 96, 32, 32, 48, 48, 32, 48, 32, 32, 32, 16, 32, 32, 16, 32, 32, 32, 32, 32, 32, 16, 32 };
    static const int kBoxY[22] = { 30, 36, 35, 26, 7, 11, -31, 30, 38, 23, 2, 42, 40, 32, 38, 50, 57, 58, 56, 12, 36, 50 };
    static const int kBoxH[22] = { 59, 19, 13, 19, 38, 17, 38, 17, 13, 26, 16, 26, 26, 16, 19, 17, 26, 13, 17, 17, 16, 17 };
    static const char* const kBoxTex[22] = {
        gWorldMapAreaBox7Tex, gWorldMapAreaBox1Tex, gWorldMapAreaBox4Tex, gWorldMapAreaBox6Tex, gWorldMapAreaBox2Tex,
        gWorldMapAreaBox3Tex, gWorldMapAreaBox2Tex, gWorldMapAreaBox3Tex, gWorldMapAreaBox4Tex, gWorldMapAreaBox5Tex,
        gWorldMapAreaBox8Tex, gWorldMapAreaBox5Tex, gWorldMapAreaBox5Tex, gWorldMapAreaBox8Tex, gWorldMapAreaBox1Tex,
        gWorldMapAreaBox3Tex, gWorldMapAreaBox5Tex, gWorldMapAreaBox4Tex, gWorldMapAreaBox3Tex, gWorldMapAreaBox3Tex,
        gWorldMapAreaBox8Tex, gWorldMapAreaBox3Tex,
    };
    const int area = gSaveContext.worldMapArea;
    if (area >= 0 && area < 22) {
        const float x = WorldX(static_cast<float>(kBoxX[area])) - (mirrored ? kBoxW[area] * s : 0);
        v.Image(Art(kBoxTex[area], kBoxW[area], kBoxH[area], FMT_IA4), x, WorldY(static_cast<float>(kBoxY[area])),
                kBoxW[area] * s, kBoxH[area] * s, IM_COL32(100, 255, 255, static_cast<int>(130 + 125 * Pulse())),
                mirrored);
    }

    for (int i = 0; i < 12; i++) {
        const int state = pauseCtx->worldMapPoints[i];
        if (state == 0) {
            continue;
        }
        const ImVec2 centre = v.P(PointX(i), PointY(i));
        const ImU32 blue = IM_COL32(40, 60, 230, 255), yellow = IM_COL32(255, 230, 40, 255);
        v.dl->AddCircleFilled(centre, 13 * v.u, state == 1 ? yellow : (Pulse() > 0.5f ? blue : yellow), 20);
        v.dl->AddCircleFilled(centre, 7 * v.u, state == 1 ? blue : (Pulse() > 0.5f ? yellow : blue), 16);
    }

    const int trade = pauseCtx->tradeQuestLocation;
    if (trade >= 0 && trade < 12) {
        const float bob = std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f) * 6.0f;
        const float x = PointX(trade), y = PointY(trade) - 36 + bob;
        v.dl->AddTriangleFilled(v.P(x - 14, y - 16), v.P(x + 14, y - 16), v.P(x, y + 8), IM_COL32(255, 180, 0, 255));
    }

    if (sPoint >= 0) {
        const float follow = 1.0f - std::exp(-ImGui::GetIO().DeltaTime * 16.0f);
        sGlideX += (PointX(sPoint) - sGlideX) * follow;
        sGlideY += (PointY(sPoint) - sGlideY) * follow;
        v.dl->AddCircle(v.P(sGlideX, sGlideY), (22 + 5 * Pulse()) * v.u, kWhite, 28, 4 * v.u);
        v.dl->AddCircle(v.P(sGlideX, sGlideY), (30 + 7 * Pulse()) * v.u, IM_COL32(200, 225, 255, 90), 28, 6 * v.u);

        // Its name on a little plate
        const float half = RemixUi::TextWidth(32, kPlaces[sPoint]) * 0.5f + 26;
        const float x = std::clamp(sGlideX, kWorldLeft + half, kWorldLeft + 216 * s - half);
        const float y = sGlideY > kWorldTop + 100 ? sGlideY - 62 : sGlideY + 62;
        v.dl->AddRectFilled(v.P(x - half, y - 26), v.P(x + half, y + 26), IM_COL32(48, 32, 20, 235), 8 * v.u);
        v.dl->AddRect(v.P(x - half, y - 26), v.P(x + half, y + 26), IM_COL32(196, 160, 100, 255), 8 * v.u, 0,
                      2 * v.u);
        v.Centered(32, x, y, kWhite, kPlaces[sPoint]);
    }
}

} // namespace

bool RemixMap_InDungeon(PlayState* play) {
    const int scene = play->sceneNum;
    return ((scene >= SCENE_DEKU_TREE && scene <= SCENE_ICE_CAVERN) ||
            (scene >= SCENE_DEKU_TREE_BOSS && scene <= SCENE_SHADOW_TEMPLE_BOSS)) &&
           gMapData != nullptr;
}

void RemixMap_Open(PlayState* play) {
    if (RemixMap_InDungeon(play)) {
        sFloor = std::clamp<int>(VREG(30), 0, 7);
        return;
    }
    KaleidoScope_UpdateWorldMapPoints(play);
    // Start on the known place nearest to where Link is
    static const int kAreaX[22] = { 7, 35, 60, 64, 73, 67, -25, 99, 96, -51, 58, -93, -60, -78, 6, 10, 35, 40, 27, -1, 45, 10 };
    static const int kAreaY[22] = { 0, 26, 28, 16, -12, 2, -50, 21, 31, 10, -6, 29, 27, 24, 28, 41, 44, 51, 47, 3, 28, 41 };
    const int area = std::clamp<int>(gSaveContext.worldMapArea, 0, 21);
    float best = 1e9f;
    sPoint = -1;
    for (int i = 0; i < 12; i++) {
        const float d = std::hypot(static_cast<float>(kDotX[i] - kAreaX[area]),
                                   static_cast<float>(kDotY[i] - kAreaY[area]));
        if (play->pauseCtx.worldMapPoints[i] != 0 && d < best) {
            best = d;
            sPoint = i;
        }
    }
    if (sPoint >= 0) {
        sGlideX = PointX(sPoint);
        sGlideY = PointY(sPoint);
    }
}

bool RemixMap_Move(PlayState* play, int dx, int dy) {
    if (RemixMap_InDungeon(play)) {
        if (dy == 0) {
            return false;
        }
        for (int floor = sFloor + dy; floor >= 0 && floor < 8; floor += dy) {
            if (FloorKnown(play, floor)) {
                sFloor = floor;
                return true;
            }
        }
        return false;
    }
    if (sPoint < 0) {
        return false;
    }
    int best = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < 12; i++) {
        const float ox = PointX(i) - PointX(sPoint), oy = PointY(i) - PointY(sPoint);
        const float ahead = ox * dx + oy * dy;
        const float aside = std::fabs(ox * dy) + std::fabs(oy * dx);
        if (i == sPoint || play->pauseCtx.worldMapPoints[i] == 0 || ahead <= 0) {
            continue;
        }
        if (ahead + aside * 1.5f < bestScore) {
            bestScore = ahead + aside * 1.5f;
            best = i;
        }
    }
    if (best < 0) {
        return false;
    }
    sPoint = best;
    return true;
}

void RemixMap_Draw(PlayState* play, ImDrawList* dl, ImVec2 origin, float u) {
    const MapCanvas v{ dl, origin, u };
    if (RemixMap_InDungeon(play)) {
        DrawDungeon(play, v);
    } else {
        DrawWorld(play, v);
    }
}
