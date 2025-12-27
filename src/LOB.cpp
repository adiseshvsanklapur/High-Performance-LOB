#include "LOB.hpp"
#include <iostream>

LOB::LOB() {
  // Reserve space in map to avoid rehashes if possible (though for
  // unordered_map)
  orderMap.reserve(1000000); // Pre-reserve for 1M orders
}

LOB::~LOB() {
  // MemoryPool cleans up itself
}

void LOB::addOrder(uint64_t id, bool side, uint32_t price, uint32_t quantity) {
  if (quantity == 0) [[unlikely]]
    return;

  // Check if order ID already exists
  if (orderMap.find(id) != orderMap.end()) [[unlikely]] {
    return;
  }

  // Allocate Order from Pool (O(1))
  Order *order = orderPool.acquire(id, side, price, quantity);

  // Store in global lookup
  orderMap[id] = order;

  // Try to match immediately
  match(order);

  // If matches complete and order filled, we are done
  // If order still has quantity, it must be added to the book (Resting Order)
  if (order->quantity > 0) {
    if (side == 0) { // Buy Order -> Add to Bids
      PriceLevel *level = nullptr;
      auto it = bids.find(price);
      if (it == bids.end()) {
        level = priceLevelPool.acquire(price);
        bids[price] = level;
      } else {
        level = it->second;
      }

      level->orders.push_back(order);
      level->totalVolume += order->quantity;
    } else { // Sell Order -> Add to Asks
      PriceLevel *level = nullptr;
      auto it = asks.find(price);
      if (it == asks.end()) {
        level = priceLevelPool.acquire(price);
        asks[price] = level;
      } else {
        level = it->second;
      }

      level->orders.push_back(order);
      level->totalVolume += order->quantity;
    }
  } else {
    // Order fully executed, remove from map and release
    // (Note: match() reduces quantity but doesn't remove from map if it was
    // never in the book. But we added it to map above. So we must remove it.)
    orderMap.erase(id);
    orderPool.release(order);
  }
}

void LOB::match(Order *incoming) {
  // If Buying, check Asks (Lowest Sell First)
  // If Selling, check Bids (Highest Buy First)

  if (incoming->side == 0) { // Buy
    while (incoming->quantity > 0 && !asks.empty()) {
      auto bestAskIt = asks.begin();
      PriceLevel *level = bestAskIt->second;

      if (incoming->price >= level->price) { // Match!
        // Iterate through orders in FIFO
        while (incoming->quantity > 0 && !level->orders.empty()) {
          Order *bookOrder = level->orders.front();

          uint32_t tradeQty = std::min(incoming->quantity, bookOrder->quantity);

          // Execute Trade (in real system, log to trade file/callback)
          // std::cout << "Trade: " << tradeQty << " @ " << level->price <<
          // std::endl;

          incoming->quantity -= tradeQty;
          bookOrder->quantity -= tradeQty;
          level->totalVolume -= tradeQty;

          if (bookOrder->quantity == 0) {
            // Remove bookOrder
            level->orders.remove(bookOrder);
            orderMap.erase(bookOrder->id);
            orderPool.release(bookOrder);
          }
        }

        // If level empty, remove it
        if (level->orders.empty()) {
          asks.erase(bestAskIt);
          priceLevelPool.release(level);
        }
      } else {
        break; // No more matches possible (Best Ask is too high)
      }
    }
  } else { // Sell
    while (incoming->quantity > 0 && !bids.empty()) {
      auto bestBidIt = bids.begin();
      PriceLevel *level = bestBidIt->second;

      if (incoming->price <= level->price) { // Match! (Sell Price <= Best Bid)
        while (incoming->quantity > 0 && !level->orders.empty()) {
          Order *bookOrder = level->orders.front();

          uint32_t tradeQty = std::min(incoming->quantity, bookOrder->quantity);

          // Execute Trade
          // std::cout << "Trade: " << tradeQty << " @ " << level->price <<
          // std::endl;

          incoming->quantity -= tradeQty;
          bookOrder->quantity -= tradeQty;
          level->totalVolume -= tradeQty;

          if (bookOrder->quantity == 0) {
            level->orders.remove(bookOrder);
            orderMap.erase(bookOrder->id);
            orderPool.release(bookOrder);
          }
        }

        if (level->orders.empty()) {
          bids.erase(bestBidIt);
          priceLevelPool.release(level);
        }
      } else {
        break; // No more matches possible
      }
    }
  }
}

void LOB::cancelOrder(uint64_t id) {
  auto it = orderMap.find(id);
  if (it == orderMap.end()) [[unlikely]]
    return;

  Order *order = it->second;

  // We need to find the PriceLevel to update volume and list
  // Since Order doesn't point to PriceLevel, look it up.
  if (order->side == 0) { // Buy -> check Bids
    auto pit = bids.find(order->price);
    if (pit != bids.end()) {
      PriceLevel *level = pit->second;
      level->orders.remove(order);
      level->totalVolume -= order->quantity;

      if (level->orders.empty()) {
        bids.erase(pit);
        priceLevelPool.release(level);
      }
    }
  } else { // Sell -> check Asks
    auto pit = asks.find(order->price);
    if (pit != asks.end()) {
      PriceLevel *level = pit->second;
      level->orders.remove(order);
      level->totalVolume -= order->quantity;

      if (level->orders.empty()) {
        asks.erase(pit);
        priceLevelPool.release(level);
      }
    }
  }

  orderMap.erase(it);
  orderPool.release(order);
}

Order *LOB::getOrder(uint64_t id) {
  auto it = orderMap.find(id);
  if (it != orderMap.end())
    return it->second;
  return nullptr;
}

std::vector<LOB::LevelInfo> LOB::getBidDepth(size_t n) const {
  std::vector<LevelInfo> depth;
  size_t count = 0;
  for (auto it = bids.begin(); it != bids.end() && count < n; ++it, ++count) {
    depth.push_back({it->first, it->second->totalVolume});
  }
  return depth;
}

std::vector<LOB::LevelInfo> LOB::getAskDepth(size_t n) const {
  std::vector<LevelInfo> depth;
  size_t count = 0;
  for (auto it = asks.begin(); it != asks.end() && count < n; ++it, ++count) {
    depth.push_back({it->first, it->second->totalVolume});
  }
  return depth;
}
