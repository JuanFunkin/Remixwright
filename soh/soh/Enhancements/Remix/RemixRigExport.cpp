#include "RemixRigExport.h"

#include <fstream>
#include <string>

#include <nlohmann/json.hpp>
#include <ship/Context.h>
#include <libultraship/bridge/resourcebridge.h>

#include "soh/Notification/Notification.h"
#include "objects/gameplay_keep/gameplay_keep.h"
#include "soh/ResourceManagerHelpers.h"

extern "C" {
#include "z64.h"
#include "functions.h"
#include "macros.h"
#include "variables.h"
}

namespace {

std::string Name(const void* asset) {
    const char* path = static_cast<const char*>(asset);
    return path != nullptr && ResourceMgr_OTRSigCheck(const_cast<char*>(path)) ? std::string(path) : std::string();
}

nlohmann::json Skeleton(int age) {
    nlohmann::json out;
    const char* path = reinterpret_cast<const char*>(gPlayerSkelHeaders[age]);
    const auto* header =
        reinterpret_cast<const FlexSkeletonHeader*>(ResourceMgr_LoadSkeletonByName(path, nullptr));
    if (header == nullptr) {
        return out;
    }
    void** segment = header->sh.segment;
    for (int i = 0; i < header->sh.limbCount; i++) {
        const auto* limb = static_cast<const LodLimb*>(segment[i]);
        out["limbs"].push_back({ { "position", { limb->jointPos.x, limb->jointPos.y, limb->jointPos.z } },
                                 { "child", limb->child },
                                 { "sibling", limb->sibling },
                                 { "displayList", Name(limb->dLists[0]) },
                                 { "farDisplayList", Name(limb->dLists[1]) } });
    }
    out["matrices"] = header->dListCount;

    // The first frame of the idle animation: the root position, then one rotation per limb
    const char* idle = reinterpret_cast<const char*>(gPlayerAnim_link_normal_wait);
    const auto* animation = reinterpret_cast<const LinkAnimationHeader*>(ResourceMgr_LoadAnimByName(idle));
    if (animation != nullptr && animation->segment != nullptr) {
        const auto* frame = static_cast<const Vec3s*>(static_cast<const void*>(animation->segment));
        for (int i = 0; i <= header->sh.limbCount; i++) {
            out["idle"].push_back({ frame[i].x, frame[i].y, frame[i].z });
        }
    }
    return out;
}

} // namespace

void RemixRigExport_Write() {
    nlohmann::json rig;
    rig["adult"] = Skeleton(LINK_AGE_ADULT);
    rig["child"] = Skeleton(LINK_AGE_CHILD);
    const std::string file = Ship::Context::GetPathRelativeToAppDirectory("link_rig.json");
    std::ofstream stream(file);
    stream << rig.dump(1);
    Notification::Emit({ .message = stream.good() ? "Saved " + file : "Could not write link_rig.json" });
}
