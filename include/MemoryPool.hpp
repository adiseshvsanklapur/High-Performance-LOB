#pragma once

#include <vector>
#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <iostream>

/**
 * @brief High-performance fixed-size memory pool (Arena/Slab allocator).
 * 
 * Pre-allocates a large block of memory to avoid malloc/free on the hot path.
 * Uses a free-list to manage available slots in O(1).
 */
template <typename T, size_t BlockSize = 1024>
class MemoryPool {
public:
    struct Block {
        T data[BlockSize];
    };

    union Slot {
        T element;
        Slot* next;
    };

    MemoryPool(size_t initialBlocks = 1) : m_head(nullptr) {
        expand(initialBlocks);
    }

    ~MemoryPool() {
        for (void* block : m_blocks) {
            ::operator delete(block);
        }
    }

    // Allocate a new object from the pool (O(1))
    template <typename... Args>
    T* acquire(Args&&... args) {
        if (!m_head) {
             expand(); // Should rarely happen if sized correctly
        }

        Slot* slot = m_head;
        m_head = slot->next;

        T* obj = reinterpret_cast<T*>(&slot->element);
        new (obj) T(std::forward<Args>(args)...); // Placement new
        return obj;
    }

    // Return object to the pool (O(1))
    void release(T* ptr) {
        if (!ptr) return;

        ptr->~T(); // Destruct

        Slot* slot = reinterpret_cast<Slot*>(ptr);
        slot->next = m_head;
        m_head = slot;
    }

private:
    void expand(size_t count = 1) {
        for (size_t i = 0; i < count; ++i) {
            // Allocate raw memory for the block
            void* raw_mem = ::operator new(sizeof(T) * BlockSize);
            m_blocks.push_back(raw_mem);

            // Link all slots in the new block
            Slot* slots = reinterpret_cast<Slot*>(raw_mem);
            for (size_t j = 0; j < BlockSize - 1; ++j) {
                slots[j].next = &slots[j + 1];
            }
            slots[BlockSize - 1].next = m_head;
            m_head = &slots[0];
        }
        // std::cout << "MemoryPool Expanded. Total Blocks: " << m_blocks.size() << std::endl;
    }

    Slot* m_head;
    std::vector<void*> m_blocks;
};
