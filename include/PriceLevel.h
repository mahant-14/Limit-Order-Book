#pragma once
#include <list>
#include <utility>
#include "Order.h"
#include "PoolAllocator.h"

// All resting orders at a single price, in strict time (FIFO) priority order.
// std::list is used (not deque/vector) because we need O(1) removal from the MIDDLE
// of the queue given an iterator - a common case, since cancels rarely target the
// front of the queue. Note: std::deque's erase-via-iterator is still O(n) internally
// (it shifts elements to preserve its contiguity guarantee), so it would NOT give us
// the O(1) cancel we need even with an iterator in hand. std::list genuinely does.
//
// The list uses PoolAllocator instead of the default allocator - see PoolAllocator.h
// for why: our Phase 6 benchmark showed node allocation, not tree/list traversal, was
// the dominant per-operation cost.
class PriceLevel {
public:
    using OrderList = std::list<Order, PoolAllocator<Order>>;

    explicit PriceLevel(Price price) : price_(price), total_qty_(0) {}

    Price price() const { return price_; }
    Quantity total_qty() const { return total_qty_; }
    bool empty() const { return orders_.empty(); }

    // New order arrives -> goes to the BACK of the queue (lowest time priority at this price).
    OrderList::iterator add_order(Order order) {
        total_qty_ += order.remaining_qty;
        orders_.push_back(std::move(order));
        return std::prev(orders_.end());
    }

    // O(1) removal given a valid iterator into THIS level's list.
    void remove_order(OrderList::iterator it) {
        total_qty_ -= it->remaining_qty;
        orders_.erase(it);
    }

    // Reduces an order's remaining quantity in place (partial fill) WITHOUT touching its
    // position in the list - this is exactly how we preserve queue/time priority across fills.
    void reduce_order(OrderList::iterator it, Quantity fill_qty) {
        it->remaining_qty -= fill_qty;
        total_qty_ -= fill_qty;
    }

    OrderList& orders() { return orders_; }
    const OrderList& orders() const { return orders_; }

private:
    Price price_;
    OrderList orders_;
    Quantity total_qty_;  // cached sum - avoids an O(n) scan every time depth/liquidity is queried
};