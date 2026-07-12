#include "OrderBook.h"
#include <iostream>
#include <iomanip>
#include <chrono>
#include <random>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <string>
#include <map>

// ---------------------------------------------------------------------------
// Per-operation latency benchmark. Deliberately timing EACH call individually
// (not wall-clock / N) so we can report percentiles, not just a mean - see
// the Phase 6 theory discussion for why the mean alone hides tail behavior.
//
// Every operation is classified by TYPE so we can test our specific
// hypotheses (Q1: list/map node allocation cost; Q2: cancel-that-empties
// vs cancel-that-doesn't) with real numbers instead of intuition.
// ---------------------------------------------------------------------------

using Clock = std::chrono::steady_clock;

struct LatencySample {
    std::string category;
    long long ns;
};

static double percentile(std::vector<long long>& sorted_ns, double p) {
    if (sorted_ns.empty()) return 0.0;
    size_t idx = static_cast<size_t>(p / 100.0 * (sorted_ns.size() - 1));
    return static_cast<double>(sorted_ns[idx]);
}

static void report(const std::string& scenario_name, std::vector<LatencySample>& samples) {
    // Group by category
    std::map<std::string, std::vector<long long>> by_category;
    for (auto& s : samples) by_category[s.category].push_back(s.ns);

    std::cout << "\n=== " << scenario_name << " ===\n";
    std::cout << std::left << std::setw(20) << "category"
              << std::right << std::setw(10) << "count"
              << std::setw(10) << "mean(ns)"
              << std::setw(10) << "p50"
              << std::setw(10) << "p90"
              << std::setw(10) << "p99"
              << std::setw(12) << "p99.9"
              << std::setw(10) << "max" << "\n";

    for (auto& [cat, vec] : by_category) {
        std::sort(vec.begin(), vec.end());
        long long sum = 0;
        for (auto v : vec) sum += v;
        double mean = vec.empty() ? 0.0 : static_cast<double>(sum) / vec.size();

        std::cout << std::left << std::setw(20) << cat
                  << std::right << std::setw(10) << vec.size()
                  << std::setw(10) << static_cast<long long>(mean)
                  << std::setw(10) << static_cast<long long>(percentile(vec, 50))
                  << std::setw(10) << static_cast<long long>(percentile(vec, 90))
                  << std::setw(10) << static_cast<long long>(percentile(vec, 99))
                  << std::setw(12) << static_cast<long long>(percentile(vec, 99.9))
                  << std::setw(10) << vec.back() << "\n";
    }
}

// Runs one full scenario: pre-populates the book (untimed warm-up), then runs
// `num_timed_ops` operations, timing each individually and classifying it.
static void run_scenario(const std::string& name, Price price_lo, Price price_hi,
                          int warmup_ops, int num_timed_ops, unsigned seed) {
    OrderBook book;
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> op_dist(0, 11);
    std::uniform_int_distribution<Price> price_dist(price_lo, price_hi);
    std::uniform_int_distribution<Quantity> qty_dist(1, 50);
    std::uniform_int_distribution<int> side_dist(0, 1);

    std::vector<OrderId> known_ids;

    // --- Untimed warm-up: populate the book, warm the cache, avoid measuring
    // the unrealistic "book is empty" fast path for the first N operations. ---
    for (int i = 0; i < warmup_ops; ++i) {
        Side side = side_dist(rng) ? Side::BUY : Side::SELL;
        Price price = price_dist(rng);
        Quantity qty = qty_dist(rng);
        auto result = book.add_limit_order(side, price, qty);
        known_ids.push_back(result.id);
    }

    std::vector<LatencySample> samples;
    samples.reserve(num_timed_ops);

    for (int i = 0; i < num_timed_ops; ++i) {
        int op = op_dist(rng);
        Side side = side_dist(rng) ? Side::BUY : Side::SELL;

        if (op <= 5) {
            Price price = price_dist(rng);
            Quantity qty = qty_dist(rng);

            auto start = Clock::now();
            auto result = book.add_limit_order(side, price, qty);
            auto end = Clock::now();

            std::string cat = result.trades.empty() ? "limit_no_match" : "limit_matched";
            samples.push_back({ cat, std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count() });
            known_ids.push_back(result.id);

        } else if (op <= 7) {
            Quantity qty = qty_dist(rng);

            auto start = Clock::now();
            auto result = book.add_market_order(side, qty);
            auto end = Clock::now();

            samples.push_back({ "market_order", std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count() });

        } else if (op <= 9 && !known_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            size_t idx = idx_dist(rng);
            OrderId id = known_ids[idx];

            auto info = book.get_order_info(id);
            if (info.has_value()) {
                // Classify BEFORE timing: will this cancel empty the level?
                bool will_empty = (book.depth_at(info->side, info->price) == info->remaining_qty);
                std::string cat = will_empty ? "cancel_emptying" : "cancel_nonempty";

                auto start = Clock::now();
                book.cancel_order(id);
                auto end = Clock::now();

                samples.push_back({ cat, std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count() });
            }
            known_ids[idx] = known_ids.back();
            known_ids.pop_back();

        } else if (op == 10 && !known_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            OrderId id = known_ids[idx_dist(rng)];
            auto current = book.remaining_qty_of(id);
            if (current.has_value()) {
                Quantity new_qty = qty_dist(rng);
                std::string cat = new_qty < *current ? "modify_qty_decrease"
                                 : new_qty > *current ? "modify_qty_increase"
                                                       : "modify_qty_noop";
                auto start = Clock::now();
                book.modify_quantity(id, new_qty);
                auto end = Clock::now();
                samples.push_back({ cat, std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count() });
            }

        } else if (op == 11 && !known_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, known_ids.size() - 1);
            OrderId id = known_ids[idx_dist(rng)];
            if (book.remaining_qty_of(id).has_value()) {
                Price new_price = price_dist(rng);
                auto start = Clock::now();
                book.modify_price(id, new_price);
                auto end = Clock::now();
                samples.push_back({ "modify_price", std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count() });
            }
        }
    }

    report(name, samples);
}

int main(int argc, char** argv) {
    int num_ops = 200000;
    if (argc > 1) num_ops = std::atoi(argv[1]);

    // Scenario A: narrow/dense - ~100 distinct prices. Models a single hyper-liquid
    // instrument trading tightly around its mid-price. Tree stays shallow regardless
    // of load; levels rarely fully empty (many orders queue per level).
    run_scenario("Scenario A: narrow/dense range [4950-5050]", 4950, 5050,
                 5000, num_ops, 42);

    // Scenario B: wide/sparse - ~1,000,000 distinct prices. Most orders land on a
    // price no one else is at -> many single-order levels created and destroyed
    // constantly. Stresses map/tree insert-erase and level lifecycle churn far more.
    run_scenario("Scenario B: wide/sparse range [1000-1000000]", 1000, 1000000,
                 5000, num_ops, 42);

    return 0;
}