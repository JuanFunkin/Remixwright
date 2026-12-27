// Draws the recreated Link models (soh/assets/custom/remix/link, made by remix-models/link/convert.py) on top of the
// original skeleton, so every original animation keeps working. Each vertex follows one limb. Sword, shield, items and
// the hands holding them are still the original ones.

#include "RemixLinkModel.h"

#include <cstring>
#include <memory>
#include <vector>

#include <ship/Context.h>
#include <ship/resource/ResourceManager.h>
#include <ship/resource/archive/ArchiveManager.h>
#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "soh/OTRGlobals.h"
#include "soh/Enhancements/game-interactor/GameInteractor.h"
#include "soh/frame_interpolation.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "functions.h"
#include "variables.h"

extern s32 sLeftHandType;
extern s32 sRightHandType;
s32 Player_OverrideLimbDrawPause(PlayState* play, s32 limbIndex, Gfx** dList, Vec3f* pos, Vec3s* rot, void* arg);
}

namespace {

// Matrices of this draw, one per limb, reached by the model's display lists through this segment
constexpr int kMatrixSegment = 0x0B;

enum Chunk { CHUNK_BODY, CHUNK_LEFT_OPEN, CHUNK_LEFT_FIST, CHUNK_RIGHT_OPEN, CHUNK_RIGHT_FIST, CHUNK_COUNT };

struct Texture {
    uint16_t width = 0;
    uint16_t height = 0;
    bool tunic = false;
    bool cutout = false;
    std::vector<uint8_t> pixels; // RGBA5551, big endian
};

struct Model {
    bool tried = false;
    bool loaded = false;
    std::vector<Texture> textures;
    std::vector<Vtx> vertices[CHUNK_COUNT];
    std::vector<Gfx> dlist[CHUNK_COUNT];
};

class Reader {
  public:
    Reader(const char* data, size_t size) : mData(reinterpret_cast<const uint8_t*>(data)), mSize(size) {
    }

    const uint8_t* Take(size_t count) {
        if (mFailed || count > mSize - mPos) {
            mFailed = true;
            return nullptr;
        }
        const uint8_t* result = mData + mPos;
        mPos += count;
        return result;
    }

    uint8_t Byte() {
        const uint8_t* p = Take(1);
        return p ? p[0] : 0;
    }

    uint16_t Short() {
        const uint8_t* p = Take(2);
        return p ? static_cast<uint16_t>(p[0] | (p[1] << 8)) : 0;
    }

    uint32_t Word() {
        uint32_t first = Short();
        return first | (static_cast<uint32_t>(Short()) << 16);
    }

    bool Failed() const {
        return mFailed;
    }

  private:
    const uint8_t* mData;
    size_t mSize;
    size_t mPos = 0;
    bool mFailed = false;
};

struct Run {
    uint8_t limb;
    uint8_t count;
};

struct Batch {
    uint16_t texture;
    std::vector<Run> runs;
    size_t firstVertex;
    std::vector<uint8_t> triangles;
};

void SetMaterial(Gfx*& g, const Texture& texture) {
    int32_t mask = texture.width == 256 ? 8 : texture.width == 128 ? 7 : texture.width == 64 ? 6 : 5;

    gDPPipeSync(g++);
    if (texture.tunic) {
        // Gray texture, coloured by the tunic the game put in the environment colour
        gDPSetCombineLERP(g++, TEXEL0, 0, ENVIRONMENT, 0, 0, 0, 0, TEXEL0, COMBINED, 0, SHADE, 0, 0, 0, 0, COMBINED);
    } else {
        gDPSetCombineLERP(g++, TEXEL0, 0, SHADE, 0, 0, 0, 0, TEXEL0, 0, 0, 0, COMBINED, 0, 0, 0, COMBINED);
    }
    if (texture.cutout) {
        gDPSetRenderMode(g++, G_RM_FOG_SHADE_A, G_RM_AA_ZB_TEX_EDGE2);
    } else {
        gDPSetRenderMode(g++, G_RM_FOG_SHADE_A, G_RM_AA_ZB_OPA_SURF2);
    }
    gDPLoadTextureTile(g++, texture.pixels.data(), G_IM_FMT_RGBA, G_IM_SIZ_16b, texture.width, texture.height, 0, 0,
                       texture.width - 1, texture.height - 1, 0, G_TX_WRAP, G_TX_WRAP, mask, mask, G_TX_NOLOD,
                       G_TX_NOLOD);
}

bool ReadChunk(Reader& reader, Model& model, int chunk) {
    std::vector<Batch> batches(reader.Word());
    if (reader.Failed() || batches.size() > 10000) {
        return false;
    }

    std::vector<Vtx>& vertices = model.vertices[chunk];
    size_t commands = 16;

    for (Batch& batch : batches) {
        batch.texture = reader.Short();
        batch.runs.resize(reader.Byte());
        uint8_t vertexCount = reader.Byte();
        uint16_t triangleCount = reader.Short();

        size_t covered = 0;
        for (Run& run : batch.runs) {
            run.limb = reader.Byte();
            run.count = reader.Byte();
            covered += run.count;
            if (run.limb >= PLAYER_LIMB_MAX - 1) {
                return false;
            }
        }
        if (batch.texture >= model.textures.size() || covered != vertexCount || vertexCount > 32) {
            return false;
        }

        batch.firstVertex = vertices.size();
        for (int i = 0; i < vertexCount; i++) {
            Vtx vtx = {};
            vtx.n.ob[0] = static_cast<int16_t>(reader.Short());
            vtx.n.ob[1] = static_cast<int16_t>(reader.Short());
            vtx.n.ob[2] = static_cast<int16_t>(reader.Short());
            vtx.n.tc[0] = static_cast<int16_t>(reader.Short());
            vtx.n.tc[1] = static_cast<int16_t>(reader.Short());
            vtx.n.n[0] = static_cast<int8_t>(reader.Byte());
            vtx.n.n[1] = static_cast<int8_t>(reader.Byte());
            vtx.n.n[2] = static_cast<int8_t>(reader.Byte());
            vtx.n.a = reader.Byte();
            vertices.push_back(vtx);
        }

        const uint8_t* triangles = reader.Take(triangleCount * 3);
        if (triangles == nullptr) {
            return false;
        }
        batch.triangles.assign(triangles, triangles + triangleCount * 3);
        for (uint8_t index : batch.triangles) {
            if (index >= vertexCount) {
                return false;
            }
        }

        commands += 24 + batch.runs.size() * 2 + triangleCount;
    }

    // The vertex array is complete now, so pointers into it stay valid
    std::vector<Gfx>& dlist = model.dlist[chunk];
    dlist.resize(commands);
    Gfx* g = dlist.data();

    gDPPipeSync(g++);
    gDPSetCycleType(g++, G_CYC_2CYCLE);
    gDPSetTextureLUT(g++, G_TT_NONE);
    gSPTexture(g++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    // The model has single sided sheets (hair, cap, belts)
    gSPClearGeometryMode(g++, G_CULL_BACK);

    int current = -1;
    for (const Batch& batch : batches) {
        if (batch.texture != current) {
            current = batch.texture;
            SetMaterial(g, model.textures[current]);
        }

        size_t first = 0;
        for (const Run& run : batch.runs) {
            uint32_t address = (kMatrixSegment << 24) | (run.limb * static_cast<uint32_t>(sizeof(Mtx))) | 1;
            gSPMatrix(g++, reinterpret_cast<Mtx*>(static_cast<uintptr_t>(address)),
                      G_MTX_LOAD | G_MTX_NOPUSH | G_MTX_MODELVIEW);
            gSPVertex(g++, reinterpret_cast<uintptr_t>(&vertices[batch.firstVertex + first]), run.count, static_cast<int>(first));
            first += run.count;
        }

        for (size_t i = 0; i < batch.triangles.size(); i += 3) {
            gSP1Triangle(g++, batch.triangles[i], batch.triangles[i + 1], batch.triangles[i + 2], 0);
        }
    }

    gDPPipeSync(g++);
    gSPSetGeometryMode(g++, G_CULL_BACK);
    gDPSetRenderMode(g++, G_RM_FOG_SHADE_A, G_RM_AA_ZB_OPA_SURF2);
    gSPEndDisplayList(g++);
    return true;
}

bool ReadModel(const char* data, size_t size, Model& model) {
    Reader reader(data, size);
    const uint8_t* magic = reader.Take(4);
    if (magic == nullptr || std::memcmp(magic, "RLNK", 4) != 0 || reader.Word() != 1) {
        return false;
    }

    uint32_t textureCount = reader.Word();
    if (reader.Failed() || textureCount > 256) {
        return false;
    }
    model.textures.resize(textureCount);
    for (Texture& texture : model.textures) {
        texture.width = reader.Short();
        texture.height = reader.Short();
        texture.tunic = reader.Byte() != 0;
        texture.cutout = reader.Byte() != 0;
        size_t bytes = static_cast<size_t>(texture.width) * texture.height * 2;
        const uint8_t* pixels = reader.Take(bytes);
        if (pixels == nullptr || bytes == 0) {
            return false;
        }
        texture.pixels.assign(pixels, pixels + bytes);
    }

    for (int chunk = 0; chunk < CHUNK_COUNT; chunk++) {
        if (!ReadChunk(reader, model, chunk)) {
            return false;
        }
    }
    return true;
}

// Loaded the first time it is needed and kept: the renderer holds on to pointers into it
const Model* GetModel(bool adult) {
    static Model models[2];
    Model& model = models[adult ? 0 : 1];

    if (!model.tried) {
        model.tried = true;
        const char* path = adult ? "remix/link/adult.rlnk" : "remix/link/child.rlnk";
        auto file = Ship::Context::GetRawInstance()->GetResourceManager()->GetArchiveManager()->LoadFile(path);

        if (file != nullptr && file->Buffer != nullptr) {
            model.loaded = ReadModel(file->Buffer->data(), file->Buffer->size(), model);
        }
        if (!model.loaded) {
            SPDLOG_ERROR("Remix: could not load {}, keeping the original Link", path);
        }
    }

    return model.loaded ? &model : nullptr;
}

// State of the skeleton being drawn
const Model* sModel = nullptr;
Mtx* sMatrices = nullptr;
OverrideLimbDrawOpa sOverride = nullptr;
PostLimbDrawOpa sPost = nullptr;
bool sDrawLeftHand = false;
bool sDrawRightHand = false;
bool sLeftFist = false;
bool sRightFist = false;

Gfx sEmptyDList[] = {
    gsSPEndDisplayList(),
};

s32 OverrideLimb(PlayState* play, s32 limbIndex, Gfx** dList, Vec3f* pos, Vec3s* rot, void* data) {
    s32 skip = sOverride(play, limbIndex, dList, pos, rot, data);

    if (skip || *dList == nullptr) {
        return skip;
    }

    // An empty list instead of none: the original skeleton still needs a matrix for this limb
    switch (limbIndex) {
        case PLAYER_LIMB_WAIST:
        case PLAYER_LIMB_R_THIGH:
        case PLAYER_LIMB_R_SHIN:
        case PLAYER_LIMB_R_FOOT:
        case PLAYER_LIMB_L_THIGH:
        case PLAYER_LIMB_L_SHIN:
        case PLAYER_LIMB_L_FOOT:
        case PLAYER_LIMB_HEAD:
        case PLAYER_LIMB_HAT:
        case PLAYER_LIMB_COLLAR:
        case PLAYER_LIMB_L_SHOULDER:
        case PLAYER_LIMB_L_FOREARM:
        case PLAYER_LIMB_R_SHOULDER:
        case PLAYER_LIMB_R_FOREARM:
        case PLAYER_LIMB_TORSO:
            *dList = sEmptyDList;
            break;
        case PLAYER_LIMB_L_HAND:
            // Only empty hands are replaced: the others come with what they hold
            if (sLeftHandType == PLAYER_MODELTYPE_LH_OPEN || sLeftHandType == PLAYER_MODELTYPE_LH_CLOSED) {
                sDrawLeftHand = true;
                sLeftFist = sLeftHandType == PLAYER_MODELTYPE_LH_CLOSED;
                *dList = sEmptyDList;
            }
            break;
        case PLAYER_LIMB_R_HAND:
            if (sRightHandType == PLAYER_MODELTYPE_RH_OPEN || sRightHandType == PLAYER_MODELTYPE_RH_CLOSED) {
                sDrawRightHand = true;
                sRightFist = sRightHandType == PLAYER_MODELTYPE_RH_CLOSED;
                *dList = sEmptyDList;
            }
            break;
        default:
            break;
    }

    return skip;
}

void PostLimb(PlayState* play, s32 limbIndex, Gfx** dList, Vec3s* rot, void* data) {
    // Before the original callback, which is free to move the matrix around
    if (limbIndex >= 1 && limbIndex < PLAYER_LIMB_MAX) {
        Matrix_ToMtx(&sMatrices[limbIndex - 1], const_cast<char*>(__FILE__), __LINE__);
    }
    if (sPost != nullptr) {
        sPost(play, limbIndex, dList, rot, data);
    }
}

} // namespace

extern "C" s32 RemixLinkModel_Begin(PlayState* play, OverrideLimbDrawOpa* overrideLimbDraw,
                                    PostLimbDrawOpa* postLimbDraw) {
    // First person and crawling keep the original arms and body
    if (!CVarGetInteger(CVAR_ENHANCEMENT("RemixLinkModel"), 0) || GameInteractor_InvisibleLinkActive() ||
        (*overrideLimbDraw != Player_OverrideLimbDrawGameplayDefault &&
         *overrideLimbDraw != Player_OverrideLimbDrawPause)) {
        return false;
    }

    sModel = GetModel(LINK_IS_ADULT);
    if (sModel == nullptr) {
        return false;
    }

    sMatrices = static_cast<Mtx*>(Graph_Alloc(play->state.gfxCtx, PLAYER_LIMB_MAX * sizeof(Mtx)));
    std::memset(sMatrices, 0, PLAYER_LIMB_MAX * sizeof(Mtx));
    sOverride = *overrideLimbDraw;
    sPost = *postLimbDraw;
    sDrawLeftHand = false;
    sDrawRightHand = false;
    *overrideLimbDraw = OverrideLimb;
    *postLimbDraw = PostLimb;
    return true;
}

extern "C" void RemixLinkModel_End(PlayState* play) {
    auto draw = [&](int chunk) {
        OPEN_DISPS(play->state.gfxCtx);
        gSPDisplayList(POLY_OPA_DISP++, const_cast<Gfx*>(sModel->dlist[chunk].data()));
        CLOSE_DISPS(play->state.gfxCtx);
    };

    {
        OPEN_DISPS(play->state.gfxCtx);
        gSPSegment(POLY_OPA_DISP++, kMatrixSegment, reinterpret_cast<uintptr_t>(sMatrices));
        CLOSE_DISPS(play->state.gfxCtx);
    }

    draw(CHUNK_BODY);
    if (sDrawLeftHand) {
        draw(sLeftFist ? CHUNK_LEFT_FIST : CHUNK_LEFT_OPEN);
    }
    if (sDrawRightHand) {
        draw(sRightFist ? CHUNK_RIGHT_FIST : CHUNK_RIGHT_OPEN);
    }
}
