#include "LOB.hpp"
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

void printUsage() {
  std::cout
      << "Available Commands:\n"
      << "  ADD <ID> <SIDE:B|S> <PRICE> <QTY> - Add a limit order\n"
      << "  CANCEL <ID>                      - Cancel an existing order\n"
      << "  PRINT                             - Show top 5 levels of the book\n"
      << "  HELP                              - Show this menu\n"
      << "  EXIT                              - Quit the program\n";
}

void printBook(const LOB &engine) {
  auto bids = engine.getBidDepth(5);
  auto asks = engine.getAskDepth(5);

  std::cout << "\n--- Order Book Depth ---\n";
  std::cout << std::setw(15) << "ASKS" << "\n";
  std::cout << std::setw(10) << "Price" << " | " << std::setw(10) << "Volume"
            << "\n";
  std::cout << "-----------|-----------\n";
  // Asks are printed high price to low price (top of book at bottom)
  for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
    std::cout << std::setw(10) << it->price << " | " << std::setw(10)
              << it->volume << "\n";
  }

  std::cout << "===========|===========\n";

  for (const auto &bid : bids) {
    std::cout << std::setw(10) << bid.price << " | " << std::setw(10)
              << bid.volume << "\n";
  }
  std::cout << std::setw(10) << "Price" << " | " << std::setw(10) << "Volume"
            << "\n";
  std::cout << std::setw(15) << "BIDS" << "\n";
  std::cout << "------------------------\n";
}

int main() {
  LOB engine;
  std::string line;

  std::cout << "High-Performance LOB Interactive CLI\n";
  std::cout << "Type 'HELP' for commands.\n";

  while (true) {
    std::cout << "> ";
    if (!std::getline(std::cin, line))
      break;
    if (line.empty())
      continue;

    std::stringstream ss(line);
    std::string cmd;
    ss >> cmd;

    // Convert to uppercase
    for (auto &c : cmd)
      c = std::toupper(c);

    if (cmd == "EXIT") {
      break;
    } else if (cmd == "HELP") {
      printUsage();
    } else if (cmd == "PRINT") {
      printBook(engine);
    } else if (cmd == "ADD") {
      uint64_t id;
      std::string sideStr;
      uint32_t price, qty;
      if (ss >> id >> sideStr >> price >> qty) {
        bool side = (sideStr == "S" || sideStr == "s" || sideStr == "SELL" ||
                     sideStr == "sell");
        engine.addOrder(id, side, price, qty);
        std::cout << "Order Added: ID=" << id << "\n";
      } else {
        std::cout << "Error: Invalid ADD syntax. Usage: ADD <ID> <B|S> <PRICE> "
                     "<QTY>\n";
      }
    } else if (cmd == "CANCEL") {
      uint64_t id;
      if (ss >> id) {
        engine.cancelOrder(id);
        std::cout << "Cancel requested for ID=" << id << "\n";
      } else {
        std::cout << "Error: Invalid CANCEL syntax. Usage: CANCEL <ID>\n";
      }
    } else {
      std::cout << "Unknown command: " << cmd << ". Type 'HELP' for usage.\n";
    }
  }

  return 0;
}
