# Limit Order Book & Matching Engine (C++)

A high-performance Limit Order Book (LOB) and matching engine implemented in modern C++, built from first principles to explore the core data structures and algorithms behind exchange-grade trading infrastructure.

## Overview

This project implements the core of a central limit order book: order insertion, cancellation, modification, and price-time priority matching for both limit and market orders. It is designed as a portfolio project demonstrating systems-level C++, data structure design, and performance engineering.

## Features

- **Limit & market order matching** with partial fills and multi-level book sweeps
- **Order cancellation** in O(1) via an auxiliary index
- **Order modification**
  - Quantity changes (FIFO-preserving when reduced, FIFO-losing when increased)
  - Price changes (order re-enters the full matching pipeline)
- **Correct trade price semantics** — trades execute at the resting order's price
- **Price-time priority** queueing at each price level

## Architecture

- **Book structure:** `std::map<Price, PriceLevel>` for ordered price levels
- **Order queue:** `std::list<Order>` per price level for FIFO ordering and O(1) removal
- **Order lookup:** `std::unordered_map<OrderId, iterator>` for O(1) cancel/modify access into the book
- **Custom allocator:** free-list pool allocator to reduce heap allocation overhead in the hot path

## Testing

- ~94-assertion unit test suite covering matching logic, edge cases, and order lifecycle
- Randomized stress-testing harness running 250k+ operations with quantity conservation checks

## Performance

- Percentile-based latency benchmarking (p50/p95/p99)
- Identified heap allocation as the dominant latency bottleneck
- Implemented a custom free-list pool allocator, yielding measurable improvements in median latency

## Build

```bash
mkdir build && cd build
cmake ..
make
```

## Run

```bash
./lob_engine        # run the matching engine
./lob_tests         # run the unit test suite
./lob_stress_test    # run the randomized stress harness
./lob_benchmark      # run latency benchmarks
```

*(Adjust the above to match your actual binary/target names.)*

## Project Structure

```
.
├── include/          # Header files
├── src/              # Source files
├── tests/            # Unit tests and stress test harness
├── benchmarks/       # Latency benchmarking code
├── CMakeLists.txt
└── README.md
```

## Design Notes

Key design decisions and their rationale (useful background if you're reviewing this code):

- **`std::map` over `unordered_map` for price levels:** price levels must be iterated in sorted order to find the best bid/ask and to sweep through the book during matching.
- **`std::list` over `std::deque` for order queues:** stable iterators are required so that cancellation and modification can erase a specific order in O(1) without invalidating references to other orders in the same level.
- **Trade price = resting order's price:** the order that was already in the book sets the execution price; the incoming (aggressing) order takes liquidity at that price.

## Status

Core matching engine, order lifecycle (insert/cancel/modify), testing, and performance optimization phases are complete.

## License

MIT (or update as preferred)