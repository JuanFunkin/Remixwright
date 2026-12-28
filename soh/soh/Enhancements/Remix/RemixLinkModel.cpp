// Draws the recreated Link models (soh/assets/custom/remix/link, made by remix-models/link/convert.py) on top of the
// original skeleton, so every original animation keeps working. A vertex follows one limb, or a fixed mix of two at the
// joints. The face has one set of triangles per eye state and per mouth state. Sword, shield and items stay original;
// the original hand is cut out of the display lists that hold them.
//
// The same option can put Mario there instead (remix/mario, made by remix-models/mario/convert_mario.py). His limbs
// are much shorter, so the skeleton is shortened while he is drawn.

#include "RemixLinkModel.h"

#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <ship/Context.h>
#include <ship/resource/ResourceManager.h>
#include <ship/resource/archive/ArchiveManager.h>
#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "soh/OTRGlobals.h"
#include "soh/ResourceManagerHelpers.h"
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

// Values of the "Player Model" option
constexpr int kModelLink = 1;
constexpr int kModelMario = 2;

// Factors on the skeleton's own offsets, the same as AGES in remix-models/mario/convert_mario.py
struct Shape {
    float rootY;
    float leg;
    float arm;
    float hipWidth;
};
constexpr Shape kMarioShape[2] = {
    { 0.404f, 0.35f, 0.48f, 1.49f }, // adult
    { 0.452f, 0.43f, 0.50f, 1.39f }, // child
};

constexpr int kEyeCount = 8;
constexpr int kMouthCount = 4;
constexpr int kLimbCount = PLAYER_LIMB_MAX - 1;

enum Chunk {
    CHUNK_BODY,
    CHUNK_LEFT_OPEN,
    CHUNK_LEFT_FIST,
    CHUNK_RIGHT_OPEN,
    CHUNK_RIGHT_FIST,
    CHUNK_EYES,
    CHUNK_MOUTH = CHUNK_EYES + kEyeCount,
    CHUNK_COUNT = CHUNK_MOUTH + kMouthCount,
};

// A matrix between two neighbouring limbs, for the vertices of their joint
struct Blend {
    uint8_t a;
    uint8_t b;
    float t;     // share of b
    MtxF toB;    // from a's space to b's
};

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
    std::vector<Blend> blends;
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

    float Float() {
        uint32_t bits = Word();
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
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
            if (run.limb >= kLimbCount + model.blends.size()) {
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
    // Some of the original lists drawn before leave lighting off, which would show the normals as colours.
    // The model has single sided sheets (hair, cap, belts), so no culling either.
    gSPSetGeometryMode(g++, G_ZBUFFER | G_SHADE | G_LIGHTING | G_SHADING_SMOOTH | G_FOG);
    gSPClearGeometryMode(g++, G_CULL_BOTH | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);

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
    if (magic == nullptr || std::memcmp(magic, "RLNK", 4) != 0 || reader.Word() != 3) {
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

    uint32_t blendCount = reader.Word();
    // A run names its limb or blend in one byte
    if (reader.Failed() || blendCount > 255 - kLimbCount) {
        return false;
    }
    model.blends.resize(blendCount);
    for (Blend& blend : model.blends) {
        blend.a = reader.Byte();
        blend.b = reader.Byte();
        blend.t = reader.Byte() / 8.0f;
        reader.Byte();
        if (blend.a >= kLimbCount || blend.b >= kLimbCount) {
            return false;
        }
        std::memset(&blend.toB, 0, sizeof(blend.toB));
        // MtxF is indexed [column][row]
        for (int row = 0; row < 3; row++) {
            for (int column = 0; column < 4; column++) {
                blend.toB.mf[column][row] = reader.Float();
            }
        }
        blend.toB.mf[3][3] = 1.0f;
    }

    for (int chunk = 0; chunk < CHUNK_COUNT; chunk++) {
        if (!ReadChunk(reader, model, chunk)) {
            return false;
        }
    }
    return true;
}

// Loaded the first time it is needed and kept: the renderer holds on to pointers into it
const Model* GetModel(bool mario, bool adult) {
    static Model models[2][2];
    Model& model = models[mario ? 1 : 0][adult ? 0 : 1];

    if (!model.tried) {
        model.tried = true;
        const char* path = mario ? (adult ? "remix/mario/adult.rlnk" : "remix/mario/child.rlnk")
                                 : (adult ? "remix/link/adult.rlnk" : "remix/link/child.rlnk");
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

// Copies of the original "hand holding something" lists, without the hand
struct HandCopy {
    std::list<std::vector<Gfx>> lists; // a list never moves once built
    Gfx* root = nullptr;
    int removed = 0;
};

bool IsHandTexture(const char* name) {
    return std::strstr(name, "HandTex") != nullptr || std::strstr(name, "ClosedHand") != nullptr;
}

Gfx* CopyWithoutHand(const Gfx* source, HandCopy& copy, bool& inHand, int depth) {
    auto resources = Ship::Context::GetRawInstance()->GetResourceManager();

    // The length first: these lists end with G_ENDDL or with a branch
    std::vector<Gfx> list;
    for (size_t i = 0; i < 4096; i++) {
        Gfx command = source[i];
        uint8_t opcode = static_cast<uint8_t>(command.words.w0 >> 24);
        bool wide = opcode == G_SETTIMG_OTR_HASH || opcode == G_DL_OTR_HASH || opcode == G_VTX_OTR_HASH ||
                    opcode == G_BRANCH_Z_OTR || opcode == G_MARKER || opcode == G_MTX_OTR || opcode == G_MOVEMEM_OTR;
        bool ends = opcode == static_cast<uint8_t>(G_ENDDL);
        const char* texture = nullptr;
        const Gfx* child = nullptr;

        if (opcode == G_SETTIMG_OTR_HASH) {
            uint64_t hash = (static_cast<uint64_t>(source[i + 1].words.w0) << 32) +
                            static_cast<uint32_t>(source[i + 1].words.w1);
            texture = resources->GetArchiveManager()->HashToCString(hash);
        } else if (opcode == G_SETTIMG_OTR_FILEPATH) {
            texture = reinterpret_cast<const char*>(command.words.w1);
        } else if (opcode == static_cast<uint8_t>(G_SETTIMG)) {
            char* name = reinterpret_cast<char*>(command.words.w1);
            if ((command.words.w1 & 1) == 0 && name != nullptr && ResourceMgr_OTRSigCheck(name)) {
                texture = name;
            } else {
                inHand = false;
            }
        } else if (opcode == G_DL_OTR_HASH) {
            uint64_t hash = (static_cast<uint64_t>(source[i + 1].words.w0) << 32) +
                            static_cast<uint32_t>(source[i + 1].words.w1);
            child = static_cast<const Gfx*>(resources->GetResourceRawPointer(hash));
        } else if (opcode == G_DL_OTR_FILEPATH) {
            child = static_cast<const Gfx*>(
                resources->GetResourceRawPointer(reinterpret_cast<const char*>(command.words.w1)));
        }

        // Palettes are loaded in between and say nothing about what gets drawn
        if (texture != nullptr && std::strstr(texture, "TLUT") == nullptr && std::strstr(texture, "Tlut") == nullptr) {
            inHand = IsHandTexture(texture);
        }

        if (inHand && (opcode == static_cast<uint8_t>(G_TRI1) || opcode == static_cast<uint8_t>(G_TRI2) ||
                       opcode == static_cast<uint8_t>(G_QUAD) || opcode == G_TRI1_OTR)) {
            Gfx nothing = gsDPNoOp();
            list.push_back(nothing);
            copy.removed++;
            continue;
        }

        if (child != nullptr && depth < 4) {
            bool branch = ((command.words.w0 >> 16) & 1) != 0;
            Gfx* copied = CopyWithoutHand(child, copy, inHand, depth + 1);
            Gfx call;
            if (branch) {
                gSPBranchList(&call, copied);
            } else {
                __gSPDisplayList(&call, copied);
            }
            list.push_back(call);
            if (wide) {
                Gfx nothing = gsDPNoOp();
                list.push_back(nothing);
                i++;
            }
            if (branch) {
                break;
            }
            continue;
        }

        list.push_back(command);
        if (wide) {
            list.push_back(source[++i]);
        }
        if (ends || (opcode == static_cast<uint8_t>(G_DL) && ((command.words.w0 >> 16) & 1) != 0)) {
            break;
        }
    }

    Gfx end = gsSPEndDisplayList();
    list.push_back(end);
    copy.lists.push_back(std::move(list));
    return copy.lists.back().data();
}

// nullptr if there is no hand to cut out of it
Gfx* WithoutHand(Gfx* dList) {
    static std::map<const Gfx*, std::unique_ptr<HandCopy>> copies;

    // The pause screen passes the name of the list
    if (ResourceMgr_OTRSigCheck(reinterpret_cast<char*>(dList))) {
        dList = ResourceMgr_LoadGfxByName(reinterpret_cast<const char*>(dList));
        if (dList == nullptr) {
            return nullptr;
        }
    }

    std::unique_ptr<HandCopy>& copy = copies[dList];
    if (copy == nullptr) {
        copy = std::make_unique<HandCopy>();
        bool inHand = false;
        copy->root = CopyWithoutHand(dList, *copy, inHand, 0);
    }
    return copy->removed > 0 ? copy->root : nullptr;
}

// State of the skeleton being drawn
const Model* sModel = nullptr;
const Shape* sShape = nullptr; // nullptr keeps Link's proportions
Mtx* sMatrices = nullptr;
MtxF sLimbs[kLimbCount];
OverrideLimbDrawOpa sOverride = nullptr;
PostLimbDrawOpa sPost = nullptr;
bool sDrawLeftHand = false;
bool sDrawRightHand = false;
bool sLeftFist = false;
bool sRightFist = false;

Gfx sEmptyDList[] = {
    gsSPEndDisplayList(),
};

// Open and empty closed hands are simply replaced. The others come with what they hold, which stays.
void ReplaceHand(Gfx** dList, bool empty, bool closed, bool& draw, bool& fist) {
    if (empty) {
        draw = true;
        fist = closed;
        *dList = sEmptyDList;
        return;
    }

    Gfx* item = WithoutHand(*dList);
    if (item != nullptr) {
        draw = true;
        fist = true;
        *dList = item;
    }
}

// Moves a limb closer to its parent. The offset is a copy made for this draw, the skeleton itself is untouched.
void ReshapeLimb(const Shape& shape, s32 limbIndex, Vec3f* pos) {
    float factor;

    switch (limbIndex) {
        case PLAYER_LIMB_ROOT:
            pos->y *= shape.rootY;
            return;
        case PLAYER_LIMB_R_THIGH:
        case PLAYER_LIMB_L_THIGH:
            pos->x *= shape.leg;
            pos->y *= shape.leg;
            pos->z *= shape.hipWidth;
            return;
        case PLAYER_LIMB_LOWER:
        case PLAYER_LIMB_R_SHIN:
        case PLAYER_LIMB_R_FOOT:
        case PLAYER_LIMB_L_SHIN:
        case PLAYER_LIMB_L_FOOT:
            factor = shape.leg;
            break;
        case PLAYER_LIMB_L_FOREARM:
        case PLAYER_LIMB_L_HAND:
        case PLAYER_LIMB_R_FOREARM:
        case PLAYER_LIMB_R_HAND:
            factor = shape.arm;
            break;
        default:
            return;
    }

    pos->x *= factor;
    pos->y *= factor;
    pos->z *= factor;
}

s32 OverrideLimb(PlayState* play, s32 limbIndex, Gfx** dList, Vec3f* pos, Vec3s* rot, void* data) {
    s32 skip = sOverride(play, limbIndex, dList, pos, rot, data);

    // Before the check below: some of the limbs to move have nothing to draw
    if (sShape != nullptr && !skip) {
        ReshapeLimb(*sShape, limbIndex, pos);
    }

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
            ReplaceHand(dList, sLeftHandType == PLAYER_MODELTYPE_LH_OPEN || sLeftHandType == PLAYER_MODELTYPE_LH_CLOSED,
                        sLeftHandType == PLAYER_MODELTYPE_LH_CLOSED, sDrawLeftHand, sLeftFist);
            break;
        case PLAYER_LIMB_R_HAND:
            ReplaceHand(dList,
                        sRightHandType == PLAYER_MODELTYPE_RH_OPEN || sRightHandType == PLAYER_MODELTYPE_RH_CLOSED,
                        sRightHandType == PLAYER_MODELTYPE_RH_CLOSED, sDrawRightHand, sRightFist);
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
        Matrix_Get(&sLimbs[limbIndex - 1]);
    }
    if (sPost != nullptr) {
        sPost(play, limbIndex, dList, rot, data);
    }
}

} // namespace

extern "C" s32 RemixLinkModel_Begin(PlayState* play, OverrideLimbDrawOpa* overrideLimbDraw,
                                    PostLimbDrawOpa* postLimbDraw) {
    // First person and crawling keep the original arms and body
    int choice = CVarGetInteger(CVAR_ENHANCEMENT("RemixLinkModel"), 0);
    if ((choice != kModelLink && choice != kModelMario) || GameInteractor_InvisibleLinkActive() ||
        (*overrideLimbDraw != Player_OverrideLimbDrawGameplayDefault &&
         *overrideLimbDraw != Player_OverrideLimbDrawPause)) {
        return false;
    }

    sModel = GetModel(choice == kModelMario, LINK_IS_ADULT);
    if (sModel == nullptr) {
        return false;
    }
    sShape = choice == kModelMario ? &kMarioShape[LINK_IS_ADULT ? 0 : 1] : nullptr;

    size_t matrixCount = kLimbCount + sModel->blends.size();
    sMatrices = static_cast<Mtx*>(Graph_Alloc(play->state.gfxCtx, matrixCount * sizeof(Mtx)));
    std::memset(sMatrices, 0, matrixCount * sizeof(Mtx));
    std::memset(sLimbs, 0, sizeof(sLimbs));
    sOverride = *overrideLimbDraw;
    sPost = *postLimbDraw;
    sDrawLeftHand = false;
    sDrawRightHand = false;
    *overrideLimbDraw = OverrideLimb;
    *postLimbDraw = PostLimb;
    return true;
}

extern "C" void RemixLinkModel_End(PlayState* play, s32 eyeIndex, s32 mouthIndex) {
    GraphicsContext* gfxCtx = play->state.gfxCtx;

    // Through Matrix_MtxFToMtx, so that frame interpolation smooths these like the limbs
    for (size_t i = 0; i < sModel->blends.size(); i++) {
        Blend blend = sModel->blends[i];
        MtxF inB;
        MtxF mixed;

        Matrix_Push();
        Matrix_Put(&sLimbs[blend.b]);
        Matrix_Mult(&blend.toB, MTXMODE_APPLY);
        Matrix_Get(&inB);
        Matrix_Pop();

        for (int column = 0; column < 4; column++) {
            for (int row = 0; row < 4; row++) {
                float a = sLimbs[blend.a].mf[column][row];
                mixed.mf[column][row] = a + (inB.mf[column][row] - a) * blend.t;
            }
        }
        Matrix_MtxFToMtx(&mixed, &sMatrices[kLimbCount + i]);
    }

    gSPSegment(gfxCtx->polyOpa.p++, kMatrixSegment, reinterpret_cast<uintptr_t>(sMatrices));

    auto draw = [&](int chunk) {
        gSPDisplayList(gfxCtx->polyOpa.p++, const_cast<Gfx*>(sModel->dlist[chunk].data()));
    };

    draw(CHUNK_BODY);
    draw(CHUNK_EYES + CLAMP(eyeIndex, 0, kEyeCount - 1));
    draw(CHUNK_MOUTH + CLAMP(mouthIndex, 0, kMouthCount - 1));
    if (sDrawLeftHand) {
        draw(sLeftFist ? CHUNK_LEFT_FIST : CHUNK_LEFT_OPEN);
    }
    if (sDrawRightHand) {
        draw(sRightFist ? CHUNK_RIGHT_FIST : CHUNK_RIGHT_OPEN);
    }
}
