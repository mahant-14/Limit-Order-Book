#include "OrderBook.h"
#include <iostream>
#include <iomanip>
#include <algorithm>

// ---------------------------------------------------------------------------
// Core matching loop, shared by both sides via template (bids_/asks_ are
// different C++ types because of their different Compare template args, so
// this is templated on the opposite-side map type rather than duplicated).
//
// Consumes liquidity from `opposite_side` into `incoming` until either:
//   - incoming is fully filled, or
//   - opposite_side is empty, or
//   - (LIMIT orders only) the next best price no longer satisfies incoming's limit
//
// This is a free function (not a member) so it can be templated without
// putting the implementation in the header.
// ---------------------------------------------------------------------------
template <typename PriceMap>
static void match_against(PriceMap& opposite_side,
                           Order& incoming,
                           std::unordered_map<OrderId, OrderLocation>& order_index,
                           std::vector<Trade>& trades)
{
    while (incoming.remaining_qty > 0 && !opposite_side.empty()) {
        auto level_it = opposite_side.begin();
        PriceLevel& level = level_it->second;

        // Crossing condition. MARKET orders have no price -> always cross.
        // LIMIT orders only cross while the best opposite price still satisfies their limit.
        if (incoming.type == OrderType::LIMIT) {
            bool crosses = (incoming.side == Side::BUY)
                ? (*incoming.limit_price >= level.price())
                : (*incoming.limit_price <= level.price());
            if (!crosses) break;   // price no longer favorable -> stop walking the book
        }

        auto& orders = level.orders();
        while (incoming.remaining_qty > 0 && !orders.empty()) {
            auto resting_it = orders.begin();          // FIFO: always the front of the queue
            Order& resting = *resting_it;

            Quantity trade_qty = std::min(incoming.remaining_qty, resting.remaining_qty);
            Price trade_price = *resting.limit_price;   // ALWAYS the resting order's price

            trades.push_back(Trade{ incoming.id, resting.id, trade_price,
                                     trade_qty, incoming.arrival_time });

            incoming.remaining_qty -= trade_qty;

            if (trade_qty == resting.remaining_qty) {
                // Resting order fully filled -> remove from level AND from the id index.
                OrderId resting_id = resting.id;
                level.remove_order(resting_it);
                order_index.erase(resting_id);
            } else {
                // Partial fill -> reduce in place, KEEPS its queue position (time priority intact).
                level.reduce_order(resting_it, trade_qty);
            }
        }

        if (level.empty()) {
            opposite_side.erase(level_it);   // immediate cleanup - same invariant as Phase 2
        }
    }
}

OrderResult OrderBook::submit_limit_order(Order order) {
    OrderId id = order.id;
    Side side = order.side;
    Price price = *order.limit_price;

    std::vector<Trade> trades;
    if (side == Side::BUY) {
        match_against(asks_, order, order_index_, trades);   // BUY matches against asks_
    } else {
        match_against(bids_, order, order_index_, trades);   // SELL matches against bids_
    }

    // Whatever qty is left after matching (all of it, some of it, or none of it) rests
    // on the order's OWN side.
    if (order.remaining_qty > 0) {
        if (side == Side::BUY) {
            auto level_it = bids_.find(price);
            if (level_it == bids_.end()) {
                level_it = bids_.emplace(price, PriceLevel(price)).first;
            }
            auto order_it = level_it->second.add_order(order);
            order_index_[id] = OrderLocation{ side, order_it };
        } else {
            auto level_it = asks_.find(price);
            if (level_it == asks_.end()) {
                level_it = asks_.emplace(price, PriceLevel(price)).first;
            }
            auto order_it = level_it->second.add_order(order);
            order_index_[id] = OrderLocation{ side, order_it };
        }
    }

    trade_log_.insert(trade_log_.end(), trades.begin(), trades.end());
    return OrderResult{ id, std::move(trades) };
}

OrderResult OrderBook::add_limit_order(Side side, Price price, Quantity qty, OrderId trader_id) {
    OrderId   id = next_order_id_++;
    Timestamp ts = next_timestamp_++;
    Order order(id, side, OrderType::LIMIT, price, qty, ts, trader_id);
    return submit_limit_order(std::move(order));
}

OrderResult OrderBook::add_market_order(Side side, Quantity qty, OrderId trader_id) {
    OrderId   id = next_order_id_++;
    Timestamp ts = next_timestamp_++;
    Order order(id, side, OrderType::MARKET, std::nullopt, qty, ts, trader_id);

    std::vector<Trade> trades;
    if (side == Side::BUY) {
        match_against(asks_, order, order_index_, trades);
    } else {
        match_against(bids_, order, order_index_, trades);
    }

    // Market orders NEVER rest. If order.remaining_qty > 0 here, it means the book
    // ran out of liquidity - that leftover quantity is simply discarded (the convention
    // we chose explicitly in the Phase 3 theory discussion, not an accident).

    trade_log_.insert(trade_log_.end(), trades.begin(), trades.end());
    return OrderResult{ id, std::move(trades) };
}

bool OrderBook::cancel_order(OrderId id) {
    auto idx_it = order_index_.find(id);
    if (idx_it == order_index_.end()) {
        return false;
    }

    OrderLocation loc = idx_it->second;
    Price price = *loc.it->limit_price;

    if (loc.side == Side::BUY) {
        auto level_it = bids_.find(price);
        level_it->second.remove_order(loc.it);
        if (level_it->second.empty()) {
            bids_.erase(level_it);
        }
    } else {
        auto level_it = asks_.find(price);
        level_it->second.remove_order(loc.it);
        if (level_it->second.empty()) {
            asks_.erase(level_it);
        }
    }

    order_index_.erase(idx_it);
    return true;
}

bool OrderBook::modify_quantity(OrderId id, Quantity new_qty) {
    if (new_qty <= 0) {
        return false;   // use cancel_order to remove an order entirely
    }

    auto idx_it = order_index_.find(id);
    if (idx_it == order_index_.end()) {
        return false;
    }

    OrderLocation loc = idx_it->second;
    Order& order = *loc.it;
    Price price = *order.limit_price;

    if (new_qty == order.remaining_qty) {
        return true;   // no actual change - no-op, nothing to touch
    }

    if (new_qty < order.remaining_qty) {
        // DECREASE: preserves queue position. In-place mutation via the same
        // PriceLevel method a partial fill uses - correct by construction, since
        // it's the exact same "shrink this order's committed quantity" operation.
        Quantity decrease_amount = order.remaining_qty - new_qty;
        if (loc.side == Side::BUY) {
            bids_.find(price)->second.reduce_order(loc.it, decrease_amount);
        } else {
            asks_.find(price)->second.reduce_order(loc.it, decrease_amount);
        }
        // NOTE: original_qty is deliberately left unchanged here - it's the historical
        // record of what was first submitted. A decrease is a voluntary partial
        // withdrawal, conceptually closer to a partial cancel than a "new" order, so
        // unlike the increase case below it should NOT reset identity/original_qty.
        return true;
    }

    // INCREASE: loses queue position - remove from current spot, reinsert at the
    // BACK of the same price level with a fresh timestamp, exactly like a brand-new
    // order arriving. order_index_ MUST be updated, since the iterator changes.
    OrderId    trader_id = order.trader_id;
    Timestamp  new_ts    = next_timestamp_++;

    if (loc.side == Side::BUY) {
        auto level_it = bids_.find(price);
        level_it->second.remove_order(loc.it);
        Order new_order(id, Side::BUY, OrderType::LIMIT, price, new_qty, new_ts, trader_id);
        auto new_it = level_it->second.add_order(new_order);
        order_index_[id] = OrderLocation{ Side::BUY, new_it };
    } else {
        auto level_it = asks_.find(price);
        level_it->second.remove_order(loc.it);
        Order new_order(id, Side::SELL, OrderType::LIMIT, price, new_qty, new_ts, trader_id);
        auto new_it = level_it->second.add_order(new_order);
        order_index_[id] = OrderLocation{ Side::SELL, new_it };
    }
    return true;
}

ModifyResult OrderBook::modify_price(OrderId id, Price new_price) {
    auto idx_it = order_index_.find(id);
    if (idx_it == order_index_.end()) {
        return ModifyResult{ false, {} };
    }

    OrderLocation loc = idx_it->second;
    Order& order = *loc.it;

    if (new_price == *order.limit_price) {
        // See header comment: this can never prevent a spurious TRADE (a resting
        // order's price can never satisfy crossing against the current opposite
        // best, by the no-crossed-book invariant) - what it prevents is needless
        // loss of queue priority for a request that changed nothing.
        return ModifyResult{ true, {} };
    }

    // Detach completely from the book first - by the time submit_limit_order() runs,
    // this order must be fully gone from its old spot, exactly as if freshly cancelled.
    Side      side       = order.side;
    Quantity  qty        = order.remaining_qty;
    OrderId   trader_id  = order.trader_id;
    Price     old_price  = *order.limit_price;

    if (side == Side::BUY) {
        auto level_it = bids_.find(old_price);
        level_it->second.remove_order(loc.it);
        if (level_it->second.empty()) bids_.erase(level_it);
    } else {
        auto level_it = asks_.find(old_price);
        level_it->second.remove_order(loc.it);
        if (level_it->second.empty()) asks_.erase(level_it);
    }
    order_index_.erase(idx_it);

    // Re-enter through the exact same pipeline a brand-new order would use - fresh
    // timestamp (new queue position, at the new price), and it may immediately trade.
    Timestamp new_ts = next_timestamp_++;
    Order new_order(id, side, OrderType::LIMIT, new_price, qty, new_ts, trader_id);
    OrderResult result = submit_limit_order(std::move(new_order));

    return ModifyResult{ true, std::move(result.trades) };
}


std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

Quantity OrderBook::depth_at(Side side, Price price) const {
    if (side == Side::BUY) {
        auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total_qty();
    } else {
        auto it = asks_.find(price);
        return it == asks_.end() ? 0 : it->second.total_qty();
    }
}

std::optional<Quantity> OrderBook::remaining_qty_of(OrderId id) const {
    auto it = order_index_.find(id);
    if (it == order_index_.end()) return std::nullopt;
    return it->second.it->remaining_qty;
}

Quantity OrderBook::total_resting_qty() const {
    Quantity sum = 0;
    for (const auto& [price, level] : bids_) sum += level.total_qty();
    for (const auto& [price, level] : asks_) sum += level.total_qty();
    return sum;
}

std::optional<OrderBook::OrderInfo> OrderBook::get_order_info(OrderId id) const {
    auto it = order_index_.find(id);
    if (it == order_index_.end()) return std::nullopt;
    const Order& order = *it->second.it;
    return OrderInfo{ order.side, *order.limit_price, order.remaining_qty };
}


bool OrderBook::verify_invariants(std::string* error) const {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };

    // Invariant 1: no crossed book. If both sides have liquidity, best_bid must be
    // strictly less than best_ask - equality or inversion means a trade should have
    // happened but didn't (a matching bug, not a valid market state).
    if (!bids_.empty() && !asks_.empty()) {
        if (bids_.begin()->first >= asks_.begin()->first) {
            return fail("crossed book: best_bid >= best_ask");
        }
    }

    size_t total_orders_seen = 0;

    // Shared checker for one side of the book (bids_ and asks_ are different C++ types,
    // so this is a lambda template rather than a single ordinary function).
    auto check_side = [&](const auto& side_map, Side expected_side) -> bool {
        for (const auto& [price, level] : side_map) {
            // Invariant 3: no stale empty levels.
            if (level.empty()) {
                return fail("stale empty price level at price " + std::to_string(price));
            }

            Quantity summed_qty = 0;
            bool first = true;
            Timestamp prev_ts = 0;

            for (const auto& order : level.orders()) {
                if (order.remaining_qty <= 0) {
                    return fail("resting order with non-positive remaining_qty, id="
                                 + std::to_string(order.id));
                }
                summed_qty += order.remaining_qty;

                // Invariant 6: strict FIFO/time-priority ordering within a level.
                if (!first && order.arrival_time <= prev_ts) {
                    return fail("FIFO ordering violated at price " + std::to_string(price));
                }
                prev_ts = order.arrival_time;
                first = false;

                if (order.side != expected_side) {
                    return fail("order side does not match its containing book side, id="
                                 + std::to_string(order.id));
                }
                if (!order.limit_price.has_value() || *order.limit_price != price) {
                    return fail("order's limit_price does not match its containing level, id="
                                 + std::to_string(order.id));
                }

                // Invariant 5: index consistency - every resting order must be reachable
                // via order_index_, on the correct side, pointing at THIS exact order.
                auto idx_it = order_index_.find(order.id);
                if (idx_it == order_index_.end()) {
                    return fail("order in book but missing from order_index_, id="
                                 + std::to_string(order.id));
                }
                if (idx_it->second.side != expected_side) {
                    return fail("order_index_ side mismatch for id=" + std::to_string(order.id));
                }
                if (&(*idx_it->second.it) != &order) {
                    return fail("order_index_ iterator does not point at the actual resting "
                                 "order, id=" + std::to_string(order.id));
                }

                ++total_orders_seen;
            }

            // Invariant 4: cached total_qty_ must equal the true sum of remaining_qty.
            if (summed_qty != level.total_qty()) {
                return fail("cached total_qty_ mismatch at price " + std::to_string(price));
            }
        }
        return true;
    };

    if (!check_side(bids_, Side::BUY))  return false;
    if (!check_side(asks_, Side::SELL)) return false;

    // Reverse direction of invariant 5: order_index_ must not contain any entries that
    // DON'T correspond to a real resting order. Cardinality equality + the forward check
    // above together prove a bijection (no id assignment collisions, since ids are unique).
    if (total_orders_seen != order_index_.size()) {
        return fail("order_index_ size does not match total resting orders (index leak or "
                     "dangling entry)");
    }

    return true;
}

void OrderBook::print_book(int depth) const {
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "----- BIDS -----          ----- ASKS -----\n";

    auto bid_it = bids_.begin();
    auto ask_it = asks_.begin();

    for (int i = 0; i < depth; ++i) {
        if (bid_it != bids_.end()) {
            std::cout << std::setw(8) << bid_it->first
                       << " <- " << std::setw(6) << bid_it->second.total_qty();
            ++bid_it;
        } else {
            std::cout << std::setw(20) << " ";
        }

        std::cout << "      ";

        if (ask_it != asks_.end()) {
            std::cout << std::setw(8) << ask_it->first
                       << " -> " << std::setw(6) << ask_it->second.total_qty();
            ++ask_it;
        }

        std::cout << "\n";

        if (bid_it == bids_.end() && ask_it == asks_.end()) break;
    }
}