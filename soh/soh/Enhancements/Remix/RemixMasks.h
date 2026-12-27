#pragma once

// "Carry All Masks": Link keeps every mask he gets from the Happy Mask Shop instead of only one. The masks he owns are
// saved in the file (ship.remixMasks, one bit per mask). The trade slot still says which one is selected.

#include <libultraship/libultra.h>

#ifdef __cplusplus
extern "C" {
#endif

int32_t RemixMasks_Enabled(void);
// Link owns this mask (ITEM_MASK_*) right now, so he can select it without going back to the shop
int32_t RemixMasks_Has(int32_t item);
// Called when the child trade slot changes from oldItem to newItem (Item_Give)
void RemixMasks_OnTradeItem(int32_t oldItem, int32_t newItem);
void RemixMasks_Set(int32_t item, int32_t owned);
// A mask was sold and the shop has not been paid yet
int32_t RemixMasks_PendingPayment(void);

#ifdef __cplusplus
}
#endif
