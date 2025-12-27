#include "LOB.hpp"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>

// Benchmark Constants
const int NUM_ORDERS = 2'000'000; // 2 Million
const uint32_t MID_PRICE = 10000; // Mean price
const uint32_t STD_DEV = 100;     // Price standard deviation

struct MockOrder {
  uint64_t id;
  bool side;
  uint32_t price;
  uint32_t quantity;
};

int main() {
  std::cout << "Generating " << NUM_ORDERS << " orders..." << std::endl;

  // Random Number Generation
  std::mt19937 gen(42); // Fixed seed for reproducibility
  std::normal_distribution<> priceDist(MID_PRICE, STD_DEV);
  std::uniform_int_distribution<> sideDist(0, 1);
  std::uniform_int_distribution<> qtyDist(1, 100);

  // Pre-generate orders to measure ONLY processing time (not RNG time)
  std::vector<MockOrder> orders;
  orders.reserve(NUM_ORDERS);

  for (int i = 0; i < NUM_ORDERS; ++i) {
    uint32_t price = static_cast<uint32_t>(priceDist(gen));
    if (price == 0)
      price = 1; // logical lower bound

    orders.push_back({static_cast<uint64_t>(i + 1), // ID starts at 1
                      static_cast<bool>(sideDist(gen)), price,
                      static_cast<uint32_t>(qtyDist(gen))});
  }

  std::cout << "Initializing Engine..." << std::endl;
  LOB engine;

  std::cout << "Starting Benchmark..." << std::endl;
  auto start = std::chrono::high_resolution_clock::now();

  for (const auto &o : orders) {
    engine.addOrder(o.id, o.side, o.price, o.quantity);
  }

  auto end = std::chrono::high_resolution_clock::now();
  std::chrono::duration<double> diff = end - start;

  double seconds = diff.count();
  double throughput = NUM_ORDERS / seconds;
  double latencyns = (seconds * 1e9) / NUM_ORDERS;

  std::cout << "------------------------------------------------" << std::endl;
  std::cout << "Processed " << NUM_ORDERS << " orders in " << seconds
            << " seconds." << std::endl;
  std::cout << "Throughput: " << std::fixed << std::setprecision(2)
            << throughput << " orders/sec" << std::endl;
  std::cout << "Avg Latency: " << std::fixed << std::setprecision(2)
            << latencyns << " ns/order" << std::endl;
  std::cout << "------------------------------------------------" << std::endl;

  // Verify book state (optional)
  std::cout << "Final Book Levels: Bids=" << engine.getBidLevelsCount()
            << ", Asks=" << engine.getAskLevelsCount() << std::endl;

  return 0;
}
