#pragma once

#include "MemoryPool.hpp"
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

// Forward declaration
struct Order;

/**
 * @brief Intrusive List for O(1) removal of Orders.
 *
 * Unlike std::list, the node pointers are embedded in the object itself,
 * allowing us to unlink an object knowing only its pointer.
 */
template <typename T> class IntrusiveList {
public:
  IntrusiveList() : head(nullptr), tail(nullptr) {}

  void push_back(T *node) {
    node->prev = tail;
    node->next = nullptr;
    if (tail) {
      tail->next = node;
    } else {
      head = node;
    }
    tail = node;
  }

  void remove(T *node) {
    if (node->prev) {
      node->prev->next = node->next;
    } else {
      head = node->next;
    }

    if (node->next) {
      node->next->prev = node->prev;
    } else {
      tail = node->prev;
    }

    node->prev = nullptr;
    node->next = nullptr;
  }

  bool empty() const { return head == nullptr; }
  T *front() const { return head; }

  // Iterator support for simple traversal
  class Iterator {
  public:
    Iterator(T *ptr) : m_ptr(ptr) {}
    T &operator*() { return *m_ptr; }
    T *operator->() { return m_ptr; }
    Iterator &operator++() {
      if (m_ptr)
        m_ptr = m_ptr->next;
      return *this;
    }
    bool operator!=(const Iterator &other) const {
      return m_ptr != other.m_ptr;
    }

  private:
    T *m_ptr;
  };

  Iterator begin() { return Iterator(head); }
  Iterator end() { return Iterator(nullptr); }

private:
  T *head;
  T *tail;
};

struct Order {
  uint64_t id;
  bool side; // 0 = Buy, 1 = Sell
  uint32_t price;
  uint32_t quantity;

  // Intrusive List Pointers
  Order *prev = nullptr;
  Order *next = nullptr;

  Order(uint64_t i, bool s, uint32_t p, uint32_t q)
      : id(i), side(s), price(p), quantity(q) {}
};

struct PriceLevel {
  uint32_t price;
  uint64_t totalVolume;
  IntrusiveList<Order> orders;

  PriceLevel(uint32_t p) : price(p), totalVolume(0) {}
};

class LOB {
public:
  LOB();
  ~LOB();

  void addOrder(uint64_t id, bool side, uint32_t price, uint32_t quantity);
  void cancelOrder(uint64_t id);

  // For verification/stats
  size_t getBidLevelsCount() const { return bids.size(); }
  size_t getAskLevelsCount() const { return asks.size(); }
  Order *getOrder(uint64_t id);

  // Get top N levels for visualization
  struct LevelInfo {
    uint32_t price;
    uint64_t volume;
  };
  std::vector<LevelInfo> getBidDepth(size_t n) const;
  std::vector<LevelInfo> getAskDepth(size_t n) const;

private:
  void match(Order *order);

  // Bids: High to Low
  std::map<uint32_t, PriceLevel *, std::greater<uint32_t>> bids;
  // Asks: Low to High
  std::map<uint32_t, PriceLevel *, std::less<uint32_t>> asks;

  // Global Order Map for O(1) lookup
  std::unordered_map<uint64_t, Order *> orderMap;

  // Memory Pools
  MemoryPool<Order, 10000> orderPool;
  MemoryPool<PriceLevel, 1000> priceLevelPool;
};
