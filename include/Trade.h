#pragma once
#include "Order.h"

// One execution between an incoming (aggressive) order and a resting (passive) order.
// Trade price is ALWAYS the resting order's price - never the incoming order's price/limit -
// this is the price-improvement rule established in Phase 1.
struct Trade {
    OrderId   aggressive_order_id;
    OrderId   resting_order_id;
    Price     price;
    Quantity  qty;
    Timestamp timestamp;
};