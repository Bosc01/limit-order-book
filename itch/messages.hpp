#pragma once
// NASDAQ TotalView-ITCH 5.0 messages, decoded from one length-delimited
// payload. Offsets and lengths follow the published specification:
// https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "lob/types.hpp"

namespace itch {

enum class ParseStatus {
    Ok,
    UnknownType, // not in the specification; the framing still delimits it
    BadLength,   // length does not match the type
    BadField     // a side or printable flag outside its allowed values
};

// One flat record for every type. A field is meaningful only for the types
// named next to it; the rest stay zero.
struct Msg {
    char          type      = 0;
    std::uint16_t locate    = 0; // all types; 0 when not about one stock
    std::uint64_t ts        = 0; // all types; nanoseconds since midnight
    std::uint64_t ref       = 0; // A F E C X D, and U: the order replaced
    std::uint64_t new_ref   = 0; // U
    std::uint64_t shares    = 0; // A F E C X U P Q
    std::uint64_t match     = 0; // E C P Q B
    std::uint32_t price     = 0; // A F U: display price. C P Q: trade price.
                                 // Four implied decimals.
    lob::Side     side      = lob::Side::Bid; // A F
    bool          printable = true;           // C
    char          code      = 0; // S: event. H: trading state. Q: cross type.
    char          stock[9]  = {}; // R H A F P Q, trailing spaces removed
};

// Payload length of each type, 0 for a type the specification does not have.
constexpr std::size_t message_length(char type) {
    switch (type) {
        case 'S': return 12; // system event
        case 'R': return 39; // stock directory
        case 'H': return 25; // stock trading action
        case 'Y': return 20; // Reg SHO restriction
        case 'L': return 26; // market participant position
        case 'V': return 35; // circuit breaker levels
        case 'W': return 12; // circuit breaker status
        case 'K': return 28; // IPO quoting period
        case 'J': return 35; // LULD auction collar
        case 'h': return 21; // operational halt
        case 'A': return 36; // add order
        case 'F': return 40; // add order with attribution
        case 'E': return 31; // order executed
        case 'C': return 36; // order executed with price
        case 'X': return 23; // order cancel (partial)
        case 'D': return 19; // order delete
        case 'U': return 35; // order replace
        case 'P': return 44; // trade, non-displayed order
        case 'Q': return 40; // cross trade
        case 'B': return 19; // broken trade
        case 'I': return 50; // net order imbalance
        case 'N': return 20; // retail price improvement
        case 'O': return 48; // direct listing price discovery
        default:  return 0;
    }
}

namespace detail {
inline std::uint64_t be(const std::uint8_t* p, int bytes) {
    std::uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v = (v << 8) | p[i];
    return v;
}
inline void stock(char (&out)[9], const std::uint8_t* p) {
    std::memcpy(out, p, 8);
    for (int i = 7; i >= 0 && out[i] == ' '; --i) out[i] = '\0';
}
} // namespace detail

// Reads only within [p, p + len). `m` is valid when the result is Ok; for
// UnknownType only m.type is set.
inline ParseStatus parse(const std::uint8_t* p, std::size_t len, Msg& m) {
    using detail::be;
    m = Msg{};
    if (len == 0) return ParseStatus::BadLength;
    m.type = static_cast<char>(p[0]);
    const std::size_t want = message_length(m.type);
    if (want == 0) return ParseStatus::UnknownType;
    if (len != want) return ParseStatus::BadLength;

    m.locate = static_cast<std::uint16_t>(be(p + 1, 2));
    m.ts     = be(p + 5, 6);
    switch (m.type) {
        case 'S':
            m.code = static_cast<char>(p[11]);
            break;
        case 'R':
            detail::stock(m.stock, p + 11);
            break;
        case 'H':
            detail::stock(m.stock, p + 11);
            m.code = static_cast<char>(p[19]);
            break;
        case 'A':
        case 'F':
            m.ref = be(p + 11, 8);
            if (p[19] != 'B' && p[19] != 'S') return ParseStatus::BadField;
            m.side   = p[19] == 'B' ? lob::Side::Bid : lob::Side::Ask;
            m.shares = be(p + 20, 4);
            detail::stock(m.stock, p + 24);
            m.price = static_cast<std::uint32_t>(be(p + 32, 4));
            break;
        case 'E':
        case 'C':
            m.ref    = be(p + 11, 8);
            m.shares = be(p + 19, 4);
            m.match  = be(p + 23, 8);
            if (m.type == 'C') {
                if (p[31] != 'Y' && p[31] != 'N') return ParseStatus::BadField;
                m.printable = p[31] == 'Y';
                m.price     = static_cast<std::uint32_t>(be(p + 32, 4));
            }
            break;
        case 'X':
            m.ref    = be(p + 11, 8);
            m.shares = be(p + 19, 4);
            break;
        case 'D':
            m.ref = be(p + 11, 8);
            break;
        case 'U':
            m.ref     = be(p + 11, 8);
            m.new_ref = be(p + 19, 8);
            m.shares  = be(p + 27, 4);
            m.price   = static_cast<std::uint32_t>(be(p + 31, 4));
            break;
        case 'P':
            m.shares = be(p + 20, 4);
            detail::stock(m.stock, p + 24);
            m.price = static_cast<std::uint32_t>(be(p + 32, 4));
            m.match = be(p + 36, 8);
            break;
        case 'Q':
            m.shares = be(p + 11, 8);
            detail::stock(m.stock, p + 19);
            m.price = static_cast<std::uint32_t>(be(p + 27, 4));
            m.match = be(p + 31, 8);
            m.code  = static_cast<char>(p[39]);
            break;
        case 'B':
            m.match = be(p + 11, 8);
            break;
        default: // counted by type; nothing else is used
            break;
    }
    return ParseStatus::Ok;
}

} // namespace itch
