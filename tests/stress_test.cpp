#include "OrderBook.h"
#include <iostream>
#include <random>
#include <vector>
#include <cstdlib>

// ---------------------------------------------------------------------------
// Property-based / fuzz testing, as discussed in Phase 5 theory: instead of
// predicting a specific outcome, we throw a large number of random operations
// at the book and check that structural invariants hold after EVERY single
// one - catching bugs that no one thought to write a specific unit test for.
//
// On top of verify_invariants() (structural), we independently track a
// GLOBAL quantity-conservation identity across the whole run:
//
//   total_submitted == total_resting_now + 2*total_traded
//                       + total_cancelled + total_market_discarded
//
// Why the factor of 2 on total_traded: a single trade of size Q reduces BOTH
// the aggressive order's remaining_qty AND the resting order's remaining_qty
// by Q. Those are two DIFFERENT orders, each of which separately contributed
// its own qty to total_submitted - so one trade "resolves" 2*Q units of
// submitted-but-unresolved quantity, not Q.
// ---------------------------------------------------------------------------

struct ConservationStats {
    Quantity total_submitted       = 0;
    Quantity total_traded          = 0;  // sum of trade.qty, counted once per trade
    Quantity total_cancelled       = 0;  // remaining_qty at the moment of cancellation
    Quantity total_market_discarded = 0; // unfilled remainder of market orders (never rests)
};

int main(int argc, char** argv) {
    int num_ops = 20000;
    unsigned seed = 42;
    if (argc > 1) num_ops = std::atoi(argv[1]);
    if (argc > 2) seed = static_cast<unsigned>(std::atoi(argv[2]));

    OrderBook book;
    std::mt19937 rng(seed);

    // Deliberately narrow price range (4950-5050) so orders frequently collide
    // and cross - a wide/sparse range would rarely exercise the matching loop.
    std::uniform_int_distribution<int> op_dist(0, 11);      // 0-5: limit, 6-7: market,
                                                              // 8-9: cancel, 10: modify_qty, 11: modify_price
    std::uniform_int_distribution<Price> price_dist(4950, 5050);
    std::uniform_int_distribution<Quantity> qty_dist(1, 50);
    std::uniform_int_distribution<int> side_dist(0, 1);

    std::vector<OrderId> known_ids;  // ids we might still be able to cancel
    ConservationStats stats;

    for (int i = 0; i < num_ops; ++i) {
        int op = op_dist(rng);
        Side side = side_dist(rng) ? Side::BUY : Side::SELL;

        if (op <= 5) {
            Price price = price_dist(rng);
            Quantity qty = qty_dist(rng);
            stats.total_submitted += qty;

            auto result = book.add_limit_order(side, price, qty);
            for (const auto& t : result.trades) stats.total_traded += t.qty;
            known_ids.push_back(result.id);

        } else if (op <= 7) {
            Quantity qty = qty_dist(rng);
            stats.total_submitted += qty;

            auto result = book.add_market_order(side, qty);
            Quantity filled_this_call = 0;
            for (const auto& t : result.trades) {
                stats.total_traded += t.qty;
                filled_this_call += t.qty;
            }
            // Whatever a market order couldn't fill is discarded, never rests.
            stats.total_market_discarded += (qty - filled_this_call);

        } else if (op <= 9 && !known_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            size_t idx = idx_dist(rng);
            OrderId id = known_ids[idx];

            auto remaining = book.remaining_qty_of(id);
            if (remaining.has_value()) {
                stats.total_cancelled += *remaining;
                bool ok = book.cancel_order(id);
                if (!ok) {
                    std::cerr << "BUG: remaining_qty_of() said order " << id
                              << " exists but cancel_order() failed\n";
                    return 1;
                }
            }
            // Whether it was still resting or already gone (filled/cancelled earlier),
            // stop tracking it - remove via swap-and-pop.
            known_ids[idx] = known_ids.back();
            known_ids.pop_back();

        } else if (op == 10 && !known_ids.empty()) {
            // modify_quantity: a decrease is accounted like a partial cancel
            // (that quantity permanently leaves without being submitted elsewhere
            // or traded); an increase is accounted like an incremental new
            // submission (brand new committed quantity that didn't exist before).
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            OrderId id = known_ids[idx_dist(rng)];
            auto current = book.remaining_qty_of(id);
            if (current.has_value()) {
                Quantity new_qty = qty_dist(rng);
                if (book.modify_quantity(id, new_qty)) {
                    if (new_qty < *current)      stats.total_cancelled += (*current - new_qty);
                    else if (new_qty > *current) stats.total_submitted += (new_qty - *current);
                }
            }

        } else if (op == 11 && !known_ids.empty()) {
            // modify_price: the commitment simply moves - no new submission, no
            // cancellation. Any trades it triggers are counted exactly like any
            // other trade. Whatever doesn't trade keeps resting (limit order).
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            OrderId id = known_ids[idx_dist(rng)];
            if (book.remaining_qty_of(id).has_value()) {
                Price new_price = price_dist(rng);
                auto result = book.modify_price(id, new_price);
                if (result.success) {
                    for (const auto& t : result.trades) stats.total_traded += t.qty;
                }
            }
        }

        // The expensive, powerful check: is the book STILL structurally valid
        // after this exact operation? Run every single iteration, not sampled -
        // we want the failure to point at the precise operation that broke it.
        std::string err;
        if (!book.verify_invariants(&err)) {
            std::cerr << "INVARIANT VIOLATION at operation " << i << " (seed=" << seed
                      << "): " << err << "\n";
            return 1;
        }
    }

    Quantity resting_now = book.total_resting_qty();
    Quantity rhs = resting_now + 2 * stats.total_traded
                   + stats.total_cancelled + stats.total_market_discarded;

    std::cout << num_ops << " random operations completed (seed=" << seed << ").\n";
    std::cout << "  total_submitted        = " << stats.total_submitted << "\n";
    std::cout << "  total_resting_now      = " << resting_now << "\n";
    std::cout << "  total_traded (x2)      = " << 2 * stats.total_traded << "\n";
    std::cout << "  total_cancelled        = " << stats.total_cancelled << "\n";
    std::cout << "  total_market_discarded = " << stats.total_market_discarded << "\n";

    if (stats.total_submitted != rhs) {
        std::cerr << "QUANTITY CONSERVATION VIOLATED: submitted=" << stats.total_submitted
                  << "  but  resting+2*traded+cancelled+discarded=" << rhs << "\n";
        return 1;
    }

    std::cout << "All invariants held for every operation. Quantity conservation OK.\n";
    return 0;
}