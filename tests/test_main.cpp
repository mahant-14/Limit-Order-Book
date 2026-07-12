#include "OrderBook.h"
#include <iostream>
#include <string>

// ---------------------------------------------------------------------------
// Minimal, dependency-free test harness. Deliberately NOT using assert() -
// assert() aborts on the first failure, which means one broken test hides
// every test after it. CHECK() instead records failures and keeps going, so
// a single run tells you everything that's wrong, not just the first thing.
// ---------------------------------------------------------------------------
static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) { \
        ++g_failures; \
        std::cerr << "FAIL: " << #cond << "  (" << __FILE__ << ":" << __LINE__ << ")\n"; \
    } \
} while (0)

// Every test calls this at the end - if invariants ever break, we want the
// specific test name attached to the failure, not just a line number.
static void check_invariants(const OrderBook& book, const std::string& where) {
    std::string err;
    if (!book.verify_invariants(&err)) {
        ++g_checks; ++g_failures;
        std::cerr << "FAIL: verify_invariants() in [" << where << "]: " << err << "\n";
    } else {
        ++g_checks;
    }
}

// ---------------------------------------------------------------------------

static void test_no_cross_no_match() {
    // Case A from Phase 1: an order that doesn't cross just rests.
    OrderBook book;
    book.add_limit_order(Side::BUY, 5000, 100);
    auto result = book.add_limit_order(Side::BUY, 4998, 50);

    CHECK(result.trades.empty());
    CHECK(book.best_bid() == 5000);
    CHECK(book.depth_at(Side::BUY, 4998) == 50);
    check_invariants(book, "test_no_cross_no_match");
}

static void test_price_improvement() {
    // From our Phase 1 discussion: incoming sell at 49.98 vs resting bid at 50.00
    // must trade AT 50.00 (the resting order's price), not at the incoming limit.
    OrderBook book;
    book.add_limit_order(Side::BUY, 5000, 100);
    auto result = book.add_limit_order(Side::SELL, 4998, 50);

    CHECK(result.trades.size() == 1);
    CHECK(result.trades[0].price == 5000);   // NOT 4998
    CHECK(result.trades[0].qty == 50);
    CHECK(book.depth_at(Side::BUY, 5000) == 50);  // 100 - 50 remaining
    check_invariants(book, "test_price_improvement");
}

static void test_market_order_sweeps_multiple_levels() {
    // Quiz Q1: market buy 250 vs asks {5010->100, 5015->200}
    OrderBook book;
    book.add_limit_order(Side::SELL, 5010, 100);
    book.add_limit_order(Side::SELL, 5015, 200);

    auto result = book.add_market_order(Side::BUY, 250);

    CHECK(result.trades.size() == 2);
    CHECK(result.trades[0].price == 5010);
    CHECK(result.trades[0].qty == 100);
    CHECK(result.trades[1].price == 5015);
    CHECK(result.trades[1].qty == 150);
    CHECK(book.depth_at(Side::SELL, 5010) == 0);   // level fully gone
    CHECK(book.depth_at(Side::SELL, 5015) == 50);  // 200 - 150 remaining
    CHECK(book.best_ask() == 5015);
    check_invariants(book, "test_market_order_sweeps_multiple_levels");
}

static void test_limit_order_partial_match_then_rests() {
    // Quiz Q2: limit buy @5010 qty 250 vs asks {5010->100, 5015->200}.
    // Must NOT cross into the 5015 level (limit price doesn't satisfy it), and
    // the leftover 150 must become a NEW resting bid at 5010 - not be discarded.
    OrderBook book;
    book.add_limit_order(Side::SELL, 5010, 100);
    book.add_limit_order(Side::SELL, 5015, 200);

    auto result = book.add_limit_order(Side::BUY, 5010, 250);

    CHECK(result.trades.size() == 1);        // only ONE level touched
    CHECK(result.trades[0].qty == 100);
    CHECK(book.depth_at(Side::SELL, 5015) == 200);  // completely untouched
    CHECK(book.depth_at(Side::BUY, 5010) == 150);   // leftover now resting
    CHECK(book.remaining_qty_of(result.id).value_or(-1) == 150);
    check_invariants(book, "test_limit_order_partial_match_then_rests");
}

static void test_fifo_priority_preserved_across_partial_fill() {
    // Quiz Q3: two resting orders at the same price; a partial sweep must fill
    // the earlier one FIRST and FULLY before touching the later one, and the
    // later one must keep its queue position (not lose priority) after a partial fill.
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;
    OrderId b = book.add_limit_order(Side::BUY, 5000, 100).id;

    auto result = book.add_market_order(Side::SELL, 120);

    CHECK(result.trades.size() == 2);
    CHECK(result.trades[0].resting_order_id == a);
    CHECK(result.trades[0].qty == 100);
    CHECK(result.trades[1].resting_order_id == b);
    CHECK(result.trades[1].qty == 20);
    CHECK(!book.remaining_qty_of(a).has_value());     // A fully gone
    CHECK(book.remaining_qty_of(b).value_or(-1) == 80); // B still there, reduced

    // B must still be independently cancellable - proves order_index_ stayed correct
    // through a partial fill that only mutated qty in place.
    CHECK(book.cancel_order(b) == true);
    CHECK(book.depth_at(Side::BUY, 5000) == 0);
    check_invariants(book, "test_fifo_priority_preserved_across_partial_fill");
}

static void test_empty_level_removed_not_left_stale() {
    OrderBook book;
    OrderId a1 = book.add_limit_order(Side::SELL, 5010, 150).id;
    book.add_limit_order(Side::SELL, 5015, 300);

    CHECK(book.best_ask() == 5010);
    book.cancel_order(a1);

    // The level must be GONE, not present with qty 0.
    CHECK(book.depth_at(Side::SELL, 5010) == 0);
    CHECK(book.best_ask() == 5015);   // jumps straight to next level
    check_invariants(book, "test_empty_level_removed_not_left_stale");
}

static void test_market_order_partial_liquidity_discards_remainder() {
    // Market order asks for more than the book can supply - remainder is
    // discarded (our chosen convention), NOT left resting anywhere.
    OrderBook book;
    book.add_limit_order(Side::SELL, 5010, 50);

    auto result = book.add_market_order(Side::BUY, 200);

    CHECK(result.trades.size() == 1);
    CHECK(result.trades[0].qty == 50);
    CHECK(book.best_ask() == std::nullopt);   // book fully swept
    CHECK(book.best_bid() == std::nullopt);   // nothing rested - it's a market order
    check_invariants(book, "test_market_order_partial_liquidity_discards_remainder");
}

static void test_cancel_nonexistent_order_fails_cleanly() {
    OrderBook book;
    CHECK(book.cancel_order(99999) == false);
    check_invariants(book, "test_cancel_nonexistent_order_fails_cleanly");
}

static void test_modify_quantity_decrease_preserves_priority() {
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;
    OrderId b = book.add_limit_order(Side::BUY, 5000, 100).id;

    bool ok = book.modify_quantity(a, 40);   // A: 100 -> 40, should KEEP front position
    CHECK(ok);
    CHECK(book.remaining_qty_of(a).value_or(-1) == 40);
    CHECK(book.depth_at(Side::BUY, 5000) == 140);  // 40 + 100

    // A market sell for 60 should still hit A first (fully, 40) then B (partially, 20) -
    // proving A did NOT lose its front-of-queue position after the decrease.
    auto result = book.add_market_order(Side::SELL, 60);
    CHECK(result.trades.size() == 2);
    CHECK(result.trades[0].resting_order_id == a);
    CHECK(result.trades[0].qty == 40);
    CHECK(result.trades[1].resting_order_id == b);
    CHECK(result.trades[1].qty == 20);
    check_invariants(book, "test_modify_quantity_decrease_preserves_priority");
}

static void test_modify_quantity_increase_loses_priority() {
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;
    OrderId b = book.add_limit_order(Side::BUY, 5000, 100).id;

    bool ok = book.modify_quantity(a, 150);   // A: 100 -> 150, should LOSE front position to B
    CHECK(ok);
    CHECK(book.remaining_qty_of(a).value_or(-1) == 150);
    CHECK(book.depth_at(Side::BUY, 5000) == 250);  // 150 + 100

    // A market sell for 120 should now hit B FIRST (fully, 100), then A (partially, 20) -
    // proving A moved to the back of the queue after increasing.
    auto result = book.add_market_order(Side::SELL, 120);
    CHECK(result.trades.size() == 2);
    CHECK(result.trades[0].resting_order_id == b);
    CHECK(result.trades[0].qty == 100);
    CHECK(result.trades[1].resting_order_id == a);
    CHECK(result.trades[1].qty == 20);
    check_invariants(book, "test_modify_quantity_increase_loses_priority");
}

static void test_modify_quantity_noop_and_invalid() {
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;

    CHECK(book.modify_quantity(a, 100) == true);   // exact same qty -> no-op success
    CHECK(book.remaining_qty_of(a).value_or(-1) == 100);

    CHECK(book.modify_quantity(a, 0) == false);    // invalid - must use cancel_order instead
    CHECK(book.modify_quantity(a, -5) == false);   // invalid
    CHECK(book.modify_quantity(999999, 50) == false); // unknown id
    check_invariants(book, "test_modify_quantity_noop_and_invalid");
}

static void test_modify_price_reprice_crosses_immediately() {
    // Resting buy at 4990 (doesn't cross); repriced up to 5010 should immediately
    // trade against the resting ask at 5005 - a reprice re-enters full matching.
    OrderBook book;
    book.add_limit_order(Side::SELL, 5005, 80);
    OrderId buy_id = book.add_limit_order(Side::BUY, 4990, 100).id;

    CHECK(book.trade_log().empty());  // confirm nothing traded yet

    auto result = book.modify_price(buy_id, 5010);
    CHECK(result.success);
    CHECK(result.trades.size() == 1);
    CHECK(result.trades[0].price == 5005);   // resting order's price, price improvement intact
    CHECK(result.trades[0].qty == 80);
    CHECK(book.remaining_qty_of(buy_id).value_or(-1) == 20);  // 100 - 80 leftover, now resting @5010
    CHECK(book.depth_at(Side::BUY, 5010) == 20);
    CHECK(book.best_ask() == std::nullopt);   // ask side fully consumed
    check_invariants(book, "test_modify_price_reprice_crosses_immediately");
}

static void test_modify_price_same_price_preserves_priority() {
    // CORRECTED reasoning (see chat): given the no-crossed-book invariant, a resting
    // order's price can NEVER satisfy the crossing condition against the current
    // opposite best (if it could, it would already have matched) - so re-running
    // full matching on an UNCHANGED price cannot cause a spurious trade. The real
    // risk without a short-circuit is different: remove+reinsert would still hand
    // the order a fresh timestamp, silently sending it to the BACK of its price
    // level's queue - a fairness/priority bug for a request that changed nothing.
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;
    OrderId b = book.add_limit_order(Side::BUY, 5000, 100).id;

    auto result = book.modify_price(a, 5000);   // "modify" to the price A already has
    CHECK(result.success);
    CHECK(result.trades.empty());

    // A must still be FIRST in queue - proves no priority was lost.
    auto sweep = book.add_market_order(Side::SELL, 120);
    CHECK(sweep.trades.size() == 2);
    CHECK(sweep.trades[0].resting_order_id == a);
    CHECK(sweep.trades[0].qty == 100);
    CHECK(sweep.trades[1].resting_order_id == b);
    CHECK(sweep.trades[1].qty == 20);
    check_invariants(book, "test_modify_price_same_price_preserves_priority");
}

static void test_modify_price_unknown_id_fails() {
    OrderBook book;
    auto result = book.modify_price(99999, 5000);
    CHECK(result.success == false);
    CHECK(result.trades.empty());
}

static void test_modify_price_index_stays_consistent_after_reprice() {
    // The Q4 trap: after modify_price, order_index_ must point at the NEW list
    // position, not the old (now-erased) one. Prove it by cancelling afterward.
    OrderBook book;
    OrderId a = book.add_limit_order(Side::BUY, 4990, 100).id;

    auto result = book.modify_price(a, 4995);
    CHECK(result.success);
    CHECK(book.depth_at(Side::BUY, 4990) == 0);   // gone from old level
    CHECK(book.depth_at(Side::BUY, 4995) == 100); // present at new level

    // If order_index_ were stale, this would corrupt the book or crash.
    bool cancelled = book.cancel_order(a);
    CHECK(cancelled);
    CHECK(book.depth_at(Side::BUY, 4995) == 0);
    check_invariants(book, "test_modify_price_index_stays_consistent_after_reprice");
}

int main() {
    test_no_cross_no_match();
    test_price_improvement();
    test_market_order_sweeps_multiple_levels();
    test_limit_order_partial_match_then_rests();
    test_fifo_priority_preserved_across_partial_fill();
    test_empty_level_removed_not_left_stale();
    test_market_order_partial_liquidity_discards_remainder();
    test_cancel_nonexistent_order_fails_cleanly();

    test_modify_quantity_decrease_preserves_priority();
    test_modify_quantity_increase_loses_priority();
    test_modify_quantity_noop_and_invalid();
    test_modify_price_reprice_crosses_immediately();
    test_modify_price_same_price_preserves_priority();
    test_modify_price_unknown_id_fails();
    test_modify_price_index_stays_consistent_after_reprice();

    std::cout << g_checks << " checks run, " << g_failures << " failed.\n";
    return g_failures == 0 ? 0 : 1;
}