#pragma once
//
// Itch.hpp — a Nasdaq TotalView-ITCH 5.0 parser (and a matching encoder for
// wire-accurate round-trip testing).
//
// LOBSTER is a cleaned, derived, single-symbol dataset. Raw ITCH is the actual
// binary the exchange emits: every symbol, every message type, real cancel-heavy
// bursty flow, auctions, halts. Writing the parser yourself is part of the
// demonstration. This handles the book-affecting message set:
//
//   S  System Event            R  Stock Directory
//   A  Add Order               F  Add Order w/ MPID
//   E  Order Executed          C  Order Executed w/ Price
//   X  Order Cancel            D  Order Delete
//   U  Order Replace           P  Trade (non-cross, non-book)
//
// Wire format: each message is framed by a 2-byte big-endian length, then that
// many bytes, the first of which is the message type. All integers are
// big-endian. Prices are 4-byte integers in units of $0.0001 (four decimals).
//
// Reconstruction is NOT matching — Nasdaq already matched. Adds rest, executes
// and cancels reduce, deletes remove, replaces relocate. The replay driver
// feeds these to a book's place()/reduce()/cancel() API.
//
#include "Types.hpp"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <array>
#include <unordered_map>

namespace lob {

// ---- Big-endian field readers ----------------------------------------------
inline uint16_t be16(const uint8_t* p) { return (uint16_t(p[0]) << 8) | p[1]; }
inline uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | p[3];
}
inline uint64_t be48(const uint8_t* p) {
    uint64_t v = 0; for (int i = 0; i < 6; ++i) v = (v << 8) | p[i]; return v;
}
inline uint64_t be64(const uint8_t* p) {
    uint64_t v = 0; for (int i = 0; i < 8; ++i) v = (v << 8) | p[i]; return v;
}
inline void wbe16(uint8_t* p, uint16_t v){ p[0]=v>>8; p[1]=v; }
inline void wbe32(uint8_t* p, uint32_t v){ p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v; }
inline void wbe48(uint8_t* p, uint64_t v){ for(int i=5;i>=0;--i){p[i]=v&0xff;v>>=8;} }
inline void wbe64(uint8_t* p, uint64_t v){ for(int i=7;i>=0;--i){p[i]=v&0xff;v>>=8;} }

// A decoded, book-relevant ITCH message (only the fields we use).
struct ItchMsg {
    char     type = 0;
    uint16_t stock_locate = 0;
    uint64_t timestamp = 0;    // ns since midnight
    uint64_t order_ref = 0;
    uint64_t new_order_ref = 0;// U only
    uint32_t shares = 0;
    uint32_t price = 0;        // units of $0.0001
    char     side = 0;         // 'B' / 'S' (A/F only)
    std::array<char, 8> stock{}; // A/F/R
};

// Parse one framed message body of length `len` at `body` (excludes the 2-byte
// length prefix). Returns false if the type is not one we track (still valid).
inline bool decode_itch(const uint8_t* body, size_t len, ItchMsg& m) {
    if (len < 1) return false;
    m = ItchMsg{};
    m.type = static_cast<char>(body[0]);
    switch (m.type) {
        case 'A': case 'F':
            if (len < 36) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);
            m.side = static_cast<char>(body[19]);
            m.shares = be32(body + 20);
            std::memcpy(m.stock.data(), body + 24, 8);
            m.price = be32(body + 32);
            return true;
        case 'E':
            if (len < 31) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);
            m.shares = be32(body + 19);
            return true;
        case 'C':
            if (len < 36) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);
            m.shares = be32(body + 19);
            m.price = be32(body + 32);   // execution price (printable flag @31)
            return true;
        case 'X':
            if (len < 23) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);
            m.shares = be32(body + 19);   // cancelled shares
            return true;
        case 'D':
            if (len < 19) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);
            return true;
        case 'U':
            if (len < 35) return false;
            m.stock_locate = be16(body + 1);
            m.timestamp = be48(body + 5);
            m.order_ref = be64(body + 11);      // original
            m.new_order_ref = be64(body + 19);  // new
            m.shares = be32(body + 27);
            m.price = be32(body + 31);
            return true;
        case 'R':
            if (len < 39) return false;
            m.stock_locate = be16(body + 1);
            std::memcpy(m.stock.data(), body + 11, 8);
            return true;
        case 'S': case 'P': case 'Q':
            m.stock_locate = (len >= 3) ? be16(body + 1) : 0;
            return true;
        default:
            return false;  // message type we don't model; caller skips it
    }
}

// ---- Encoder (subset), for round-trip self-test -----------------------------
// Appends a framed message to `out`.
inline void encode_frame(std::vector<uint8_t>& out, const std::vector<uint8_t>& body) {
    uint8_t len[2]; wbe16(len, static_cast<uint16_t>(body.size()));
    out.insert(out.end(), len, len + 2);
    out.insert(out.end(), body.begin(), body.end());
}
inline void enc_add(std::vector<uint8_t>& out, uint16_t locate, uint64_t ts,
                    uint64_t ref, char side, uint32_t shares,
                    const char stock[8], uint32_t price) {
    std::vector<uint8_t> b(36, 0);
    b[0] = 'A'; wbe16(&b[1], locate); wbe48(&b[5], ts); wbe64(&b[11], ref);
    b[19] = static_cast<uint8_t>(side); wbe32(&b[20], shares);
    std::memcpy(&b[24], stock, 8); wbe32(&b[32], price);
    encode_frame(out, b);
}
inline void enc_exec(std::vector<uint8_t>& out, uint16_t locate, uint64_t ts,
                     uint64_t ref, uint32_t shares) {
    std::vector<uint8_t> b(31, 0);
    b[0] = 'E'; wbe16(&b[1], locate); wbe48(&b[5], ts); wbe64(&b[11], ref);
    wbe32(&b[19], shares);
    encode_frame(out, b);
}
inline void enc_cancel(std::vector<uint8_t>& out, uint16_t locate, uint64_t ts,
                       uint64_t ref, uint32_t shares) {
    std::vector<uint8_t> b(23, 0);
    b[0] = 'X'; wbe16(&b[1], locate); wbe48(&b[5], ts); wbe64(&b[11], ref);
    wbe32(&b[19], shares);
    encode_frame(out, b);
}
inline void enc_delete(std::vector<uint8_t>& out, uint16_t locate, uint64_t ts,
                       uint64_t ref) {
    std::vector<uint8_t> b(19, 0);
    b[0] = 'D'; wbe16(&b[1], locate); wbe48(&b[5], ts); wbe64(&b[11], ref);
    encode_frame(out, b);
}
inline void enc_replace(std::vector<uint8_t>& out, uint16_t locate, uint64_t ts,
                        uint64_t oref, uint64_t nref, uint32_t shares, uint32_t price) {
    std::vector<uint8_t> b(35, 0);
    b[0] = 'U'; wbe16(&b[1], locate); wbe48(&b[5], ts);
    wbe64(&b[11], oref); wbe64(&b[19], nref); wbe32(&b[27], shares); wbe32(&b[31], price);
    encode_frame(out, b);
}

// ---- Reconstruction driver --------------------------------------------------
// Replays a framed ITCH buffer into `book` for a single target stock locate.
// `book` must expose place()/reduce()/cancel(). Tracks side/price per order-ref
// so executes/cancels/replaces can be applied (ITCH reduce messages don't carry
// side or price). tick_div maps ITCH price ($0.0001) to the book's tick unit
// (100 -> cents). Returns number of book-affecting messages applied.
struct RefInfo { Side side; uint32_t tick; };

template <class Book>
struct ItchReplayer {
    Book& book;
    uint16_t target_locate;
    uint32_t tick_div;
    std::unordered_map<uint64_t, RefInfo> refs;  // order_ref -> side/price
    uint64_t applied = 0, msgs = 0, sys_events = 0;

    ItchReplayer(Book& b, uint16_t locate, uint32_t td = 100)
        : book(b), target_locate(locate), tick_div(td) {}

    void on(const ItchMsg& m) {
        ++msgs;
        if (m.type == 'S') { ++sys_events; return; }
        if (m.stock_locate != target_locate) return;   // other symbol
        switch (m.type) {
            case 'A': case 'F': {
                const Side s = (m.side == 'B') ? Side::Buy : Side::Sell;
                const uint32_t tick = m.price / tick_div;
                book.place(m.order_ref, s, tick, m.shares);
                refs[m.order_ref] = {s, tick};
                ++applied; break;
            }
            case 'E': case 'C': case 'X': {
                book.reduce(m.order_ref, m.shares);
                // If fully consumed the book erases it; drop our ref lazily.
                ++applied; break;
            }
            case 'D': {
                book.cancel(m.order_ref);
                refs.erase(m.order_ref);
                ++applied; break;
            }
            case 'U': {
                auto it = refs.find(m.order_ref);
                Side s = (it != refs.end()) ? it->second.side : Side::Buy;
                book.cancel(m.order_ref);
                refs.erase(m.order_ref);
                const uint32_t tick = m.price / tick_div;
                book.place(m.new_order_ref, s, tick, m.shares);
                refs[m.new_order_ref] = {s, tick};
                ++applied; break;
            }
            default: break;
        }
    }

    // Iterate a framed buffer.
    void run(const uint8_t* data, size_t n) {
        size_t off = 0; ItchMsg m;
        while (off + 2 <= n) {
            const uint16_t len = be16(data + off); off += 2;
            if (len == 0 || off + len > n) break;
            if (decode_itch(data + off, len, m)) on(m);
            else { ItchMsg t; t.type = 0; ++msgs; (void)t; }
            off += len;
        }
    }
};

} // namespace lob
