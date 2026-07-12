#include "OrderBook.h"
#include <iostream>

static void print_trades(const std::vector<Trade>& trades) {
    if (trades.empty()) {
        std::cout << "  (no trades)\n";
        return;
    }
    for (const auto& t : trades) {
        std::cout << "  TRADE: aggressive #" << t.aggressive_order_id
                   << " x resting #" << t.resting_order_id
                   << "  price=" << t.price << "  qty=" << t.qty << "\n";
    }
}

int main() {
    // ---------------- Scenario Q1: market order sweeping two ask levels ----------------
    {
        std::cout << "=== Scenario Q1: market buy qty 250 vs asks {5010->100, 5015->200} ===\n";
        OrderBook book;
        book.add_limit_order(Side::SELL, 5010, 100);   // order X
        book.add_limit_order(Side::SELL, 5015, 200);   // order Y

        auto result = book.add_market_order(Side::BUY, 250);
        print_trades(result.trades);
        book.print_book();
        std::cout << "\n";
    }

    // ---------------- Scenario Q2: limit order that partially matches, then rests ------
    {
        std::cout << "=== Scenario Q2: limit buy @5010 qty 250 vs asks {5010->100, 5015->200} ===\n";
        OrderBook book;
        book.add_limit_order(Side::SELL, 5010, 100);
        book.add_limit_order(Side::SELL, 5015, 200);

        auto result = book.add_limit_order(Side::BUY, 5010, 250);
        print_trades(result.trades);
        std::cout << "Expect: 100 traded @5010, 150 resting as a NEW bid @5010\n";
        book.print_book();
        std::cout << "\n";
    }

    // ---------------- Scenario Q3: partial fill preserves FIFO position ----------------
    {
        std::cout << "=== Scenario Q3: market sell qty 120 vs bids{5000: A=100 then B=100} ===\n";
        OrderBook book;
        OrderId a = book.add_limit_order(Side::BUY, 5000, 100).id;
        OrderId b = book.add_limit_order(Side::BUY, 5000, 100).id;

        auto result = book.add_market_order(Side::SELL, 120);
        print_trades(result.trades);
        std::cout << "Expect: A(#" << a << ") fully filled (100), B(#" << b
                  << ") partially filled, 20 traded, 80 remaining, B stays at front\n";
        book.print_book();

        // Prove B is still cancellable (i.e. still in the book, still tracked)
        bool cancelled = book.cancel_order(b);
        std::cout << "cancel_order(B) succeeded: " << std::boolalpha << cancelled << "\n";
        book.print_book();
    }

    return 0;
}