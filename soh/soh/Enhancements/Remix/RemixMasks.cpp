#include "RemixMasks.h"

#include <libultraship/bridge/consolevariablebridge.h>

#include "soh/OTRGlobals.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "functions.h"
#include "variables.h"
}

namespace {

bool IsMaskItem(int32_t item) {
    return item >= ITEM_MASK_KEATON && item <= ITEM_MASK_TRUTH;
}

} // namespace

extern "C" int32_t RemixMasks_Enabled(void) {
    // The randomizer hands out masks by its own rules
    return !IS_RANDO && CVarGetInteger(CVAR_ENHANCEMENT("RemixEightMasks"), 0);
}

extern "C" void RemixMasks_Set(int32_t item, int32_t owned) {
    if (!IsMaskItem(item)) {
        return;
    }
    const u8 bit = 1 << (item - ITEM_MASK_KEATON);
    if (owned) {
        gSaveContext.ship.remixMasks |= bit;
    } else {
        gSaveContext.ship.remixMasks &= ~bit;
    }
}

extern "C" int32_t RemixMasks_Has(int32_t item) {
    if (!IsMaskItem(item)) {
        return false;
    }
    // The one in the trade slot counts even if it was obtained before the option was turned on
    return gSaveContext.inventory.items[SLOT_TRADE_CHILD] == item ||
           (gSaveContext.ship.remixMasks & (1 << (item - ITEM_MASK_KEATON))) != 0;
}

extern "C" void RemixMasks_OnTradeItem(int32_t oldItem, int32_t newItem) {
    if (!RemixMasks_Enabled()) {
        return;
    }
    if (newItem == ITEM_SOLD_OUT) {
        // Sold to someone: that mask is gone until it is borrowed again
        RemixMasks_Set(oldItem, false);
    } else {
        RemixMasks_Set(oldItem, true);
        RemixMasks_Set(newItem, true);
    }
}

extern "C" int32_t RemixMasks_PendingPayment(void) {
    return (Flags_GetItemGetInf(ITEMGETINF_38) && !Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_KEATON_MASK_FEE)) ||
           (Flags_GetItemGetInf(ITEMGETINF_39) && !Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_SKULL_MASK_FEE)) ||
           (Flags_GetItemGetInf(ITEMGETINF_3A) && !Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_SPOOKY_MASK_FEE)) ||
           (Flags_GetItemGetInf(ITEMGETINF_3B) && !Flags_GetEventChkInf(EVENTCHKINF_PAID_BACK_BUNNY_HOOD_FEE));
}
