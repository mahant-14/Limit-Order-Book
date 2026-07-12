#pragma once
#include <map>
#include <unordered_map>
#include <functional>
#include <optional>
#include <list>
#include <vector>
#include <string>
#include "Order.h"
#include "PriceLevel.h"
#include "Trade.h"

// Where a resting order lives, so cancel_order() doesn't need to search anything.
struct OrderLocation {
    Side side;
    PriceLevel::OrderList::iterator it;  // points directly at the order inside its PriceLevel's list
};

// Returned by every order-submission call: the id assigned to the order, plus every
// trade that resulted from it (empty if nothing crossed).
struct OrderResult {
    OrderId id;
    std::vector<Trade> trades;
};

// Returned by modification calls. `success == false` means the order id wasn't found
// (or the requested change was invalid, e.g. new_qty <= 0). trades is only ever
// non-empty for modify_price, since a reprice can immediately cross the book.
struct ModifyResult {
    bool success;
    std::vector<Trade> trades;
};

class OrderBook {
public:
    OrderResult add_limit_order(Side side, Price price, Quantity qty, OrderId trader_id = 0);
    OrderResult add_market_order(Side side, Quantity qty, OrderId trader_id = 0);
    bool cancel_order(OrderId id);

    // Decrease: in-place, keeps queue position. Increase: loses queue position
    // (moves to the back of the same price level) - see Phase 4 theory discussion.
    // new_qty == current remaining_qty is a no-op (returns true, nothing changes).
    // new_qty <= 0 is invalid (use cancel_order to remove an order entirely).
    bool modify_quantity(OrderId id, Quantity new_qty);

    // Always loses queue position on an ACTUAL price change: removes the order and
    // re-enters it through full matching, since a new price may now cross the book.
    // new_price == current price is detected and short-circuited as a no-op BEFORE
    // re-entering the pipeline. Given the no-crossed-book invariant, an unchanged
    // price could never actually cause a spurious trade if rematched - but WITHOUT
    // the short-circuit, remove+reinsert would still hand the order a fresh
    // timestamp, silently sending it to the back of its price level's queue. That's
    // the real bug this guards against: priority loss on a request that changed nothing.
    ModifyResult modify_price(OrderId id, Price new_price);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;

    // Narrow, representation-independent read access - deliberately NOT exposing bids_/asks_
    // or any iterator into them, so the internal container can change (e.g. to the tick-array
    // design from Phase 2) without breaking anything that calls these.
    Quantity depth_at(Side side, Price price) const;          // 0 if no such level exists
    std::optional<Quantity> remaining_qty_of(OrderId id) const; // nullopt if not currently resting
    Quantity total_resting_qty() const;                        // sum of ALL resting quantity, both sides

    // Order status query - standard exchange-client functionality (also used by the
    // benchmark harness to classify cancels without adding benchmark-only API surface).
    struct OrderInfo { Side side; Price price; Quantity remaining_qty; };
    std::optional<OrderInfo> get_order_info(OrderId id) const;

    // Structural correctness check - see Phase 5 discussion. Returns true iff every invariant
    // holds. On failure, if `error` is non-null, a human-readable description is written to it.
    bool verify_invariants(std::string* error = nullptr) const;

    const std::vector<Trade>& trade_log() const { return trade_log_; }
    void print_book(int depth = 5) const;

private:
    // Shared by add_limit_order AND modify_price: matches `order` against the opposite
    // side, then rests any leftover on its own side. `order` must already have its id,
    // side, type, limit_price, and timestamp set by the caller. Factored out so a
    // repriced order goes through EXACTLY the same matching logic a brand-new order
    // would - no risk of the two code paths silently drifting apart.
    OrderResult submit_limit_order(Order order);

    std::vector<Trade> trade_log_;


    // greater<Price> for bids, less<Price> (default) for asks -> begin() is ALWAYS
    // "the best price" on both sides. This symmetry avoids special-casing bid vs ask
    // logic anywhere else that reads from the book.
    std::map<Price, PriceLevel, std::greater<Price>> bids_;
    std::map<Price, PriceLevel, std::less<Price>>    asks_;

    std::unordered_map<OrderId, OrderLocation> order_index_;

    OrderId   next_order_id_  = 1;
    Timestamp next_timestamp_ = 1;
};