#pragma once
#include <cstddef>
#include <new>

// ---------------------------------------------------------------------------
// A minimal free-list pool allocator, meant as a drop-in second template
// argument for std::list (and similar node-based containers).
//
// WHY: our benchmark showed most operation latency (100-350ns baseline)
// lines up with heap allocation cost, not algorithmic cost (tree depth
// differences barely moved the numbers). std::list allocates a brand-new
// node via the default allocator (malloc under the hood) on every
// add_order(), and frees it on every remove_order() - in a matching engine
// that's every single order submission and every full fill.
//
// HOW: instead of returning freed memory to the global allocator,
// deallocate() pushes the freed block onto an intrusive singly-linked free
// list (the freed memory itself stores the "next" pointer - no extra
// allocation needed to track it). allocate() pops from that list before
// ever calling ::operator new. Once the pool has "warmed up" (enough nodes
// have cycled through it), steady-state operation should do ZERO real heap
// allocations - just pointer manipulation.
//
// TRADEOFF: this pool never returns memory to the OS/global allocator, even
// if the book empties out completely. For a long-running matching engine
// that's the right tradeoff (nodes get reused, not wasted) - but it's worth
// stating explicitly rather than leaving it implicit.
//
// The free list is a `static inline` member, shared across every instance
// of PoolAllocator<T> for a given T (C++17 inline variables). This is
// deliberate: nodes freed by one PriceLevel's cancel are available for
// reuse by a completely different PriceLevel's next insert.
// ---------------------------------------------------------------------------
template <typename T>
class PoolAllocator {
public:
    using value_type = T;

    PoolAllocator() noexcept = default;
    template <typename U> PoolAllocator(const PoolAllocator<U>&) noexcept {}

    T* allocate(std::size_t n) {
        // The pool only handles the single-object-at-a-time case, which is
        // how std::list actually calls its allocator. Fall back to the
        // global allocator for anything else (defensive, not expected to
        // ever trigger in practice for a list-based container).
        if (n != 1) {
            return static_cast<T*>(::operator new(n * sizeof(T)));
        }
        if (free_list_ == nullptr) {
            return static_cast<T*>(::operator new(sizeof(T)));
        }
        FreeNode* node = free_list_;
        free_list_ = free_list_->next;
        return reinterpret_cast<T*>(node);
    }

    void deallocate(T* p, std::size_t n) noexcept {
        if (n != 1) {
            ::operator delete(p);
            return;
        }
        FreeNode* node = reinterpret_cast<FreeNode*>(p);
        node->next = free_list_;
        free_list_ = node;
    }

    template <typename U> bool operator==(const PoolAllocator<U>&) const noexcept { return true; }
    template <typename U> bool operator!=(const PoolAllocator<U>&) const noexcept { return false; }

private:
    struct FreeNode { FreeNode* next; };
    static_assert(sizeof(T) >= sizeof(FreeNode),
                  "PoolAllocator requires T to be at least pointer-sized (true for list/map nodes)");

    static inline FreeNode* free_list_ = nullptr;
};