#pragma once
#include <cstdint>
#include <optional>

using OrderId   = uint64_t;
using Price     = int64_t;   // integer ticks (e.g. cents) - avoids floating point comparison bugs
using Quantity  = int64_t;
using Timestamp = uint64_t;  // monotonically increasing sequence number, used purely for FIFO tie-breaking

enum class Side { BUY, SELL };
enum class OrderType { LIMIT, MARKET };

struct Order {
    OrderId   id;
    Side      side;
    OrderType type;
    std::optional<Price> limit_price;  // nullopt for MARKET orders
    Quantity  original_qty;            // set once, never mutated - useful for fill reporting later
    Quantity  remaining_qty;           // decremented on every partial fill; matching logic operates on this
    Timestamp arrival_time;
    OrderId   trader_id;               // NOTE: not yet used for anything - placeholder for future
                                        // self-trade prevention (STP). Matching currently allows a
                                        // trader to trade against their own resting order; real
                                        // exchanges usually prevent or configure this explicitly.

    Order(OrderId id_, Side side_, OrderType type_, std::optional<Price> price_,
          Quantity qty_, Timestamp time_, OrderId trader_id_ = 0)
        : id(id_), side(side_), type(type_), limit_price(price_),
          original_qty(qty_), remaining_qty(qty_), arrival_time(time_), trader_id(trader_id_) {}

    bool is_filled() const { return remaining_qty == 0; }
};