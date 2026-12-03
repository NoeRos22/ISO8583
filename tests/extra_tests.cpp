// Additional tests: a realistic NIBSS 0200 message plus malformed-input,
// overflow and boundary cases. Run: extra_tests [case-name]
#include "iso8583_parser.hpp"

#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using payment_gateway::FieldFormat;
using payment_gateway::Iso8583Parser;
using payment_gateway::ParseError;

namespace {

void require(bool condition, const std::string& explanation) {
    if (!condition) throw std::runtime_error(explanation);
}

// Require that fn throws ParseError (and not some other exception).
template <typename Fn>
void require_parse_error(Fn fn, const std::string& explanation) {
    try {
        fn();
    } catch (const ParseError&) {
        return;
    }
    throw std::runtime_error("accepted invalid input: " + explanation);
}

// Build an ASCII-hex bitmap string (16 or 32 chars) from a list of DEs.
std::string bitmap_for(const std::vector<int>& des) {
    bool secondary = false;
    for (int de : des) if (de > 64) secondary = true;
    std::vector<int> bits(secondary ? 128 : 64, 0);
    if (secondary) bits[0] = 1;
    for (int de : des) bits[static_cast<std::size_t>(de - 1)] = 1;
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (std::size_t i = 0; i < bits.size(); i += 4) {
        int v = bits[i] * 8 + bits[i + 1] * 4 + bits[i + 2] * 2 + bits[i + 3];
        out += hex[v];
    }
    return out;
}

// A complete NIBSS 0200 request using all 20 configured DEs.
std::string sample_0200() {
    const std::vector<int> des = {2, 3, 4, 7, 11, 12, 13, 14, 18, 22, 25, 32,
                                  35, 37, 41, 42, 49, 55, 123};
    std::string m = "0200" + bitmap_for(des);
    m += "16" "5399831234567890";           // DE2   LLVAR
    m += "000000";                          // DE3
    m += "000000001500";                    // DE4
    m += "1203120530";                      // DE7
    m += "123456";                          // DE11
    m += "120530";                          // DE12
    m += "1203";                            // DE13
    m += "2812";                            // DE14
    m += "5411";                            // DE18
    m += "051";                             // DE22
    m += "00";                              // DE25
    m += "06" "539983";                     // DE32  LLVAR
    m += "32" "5399831234567890D281222100000000"; // DE35 LLVAR (32 chars)
    m += "000000123456";                    // DE37
    m += "2033ABCD";                        // DE41
    m += "2033LA000000001";                 // DE42
    m += "566";                             // DE49
    m += "018" "9F2608A1B2C3D4E5F6"; // DE55 LLLVAR (opaque, 18 chars)
    m += "015" "510101511344101";           // DE123 LLLVAR
    return m;
}

void full_message() {
    Iso8583Parser parser;
    const auto msg = parser.parse(sample_0200());
    require(msg.mti == "0200", "MTI");
    require(msg.fields[2] == "5399831234567890", "DE2");
    require(msg.fields[4] == "000000001500", "DE4");
    require(msg.fields[35] == "5399831234567890D281222100000000", "DE35");
    require(msg.fields[41] == "2033ABCD", "DE41");
    require(msg.fields[55] == "9F2608A1B2C3D4E5F6", "DE55");
    require(msg.present[123] && msg.fields[123] == "510101511344101", "DE123");
    require(!msg.present[39] && !msg.present[1], "absent DEs flagged present");
    int count = 0;
    for (bool p : msg.present) count += p ? 1 : 0;
    require(count == 19, "wrong number of present DEs");
}

void response_with_de39() {
    // 0210 with only DE39 present: bitmap bit 39.
    Iso8583Parser parser;
    const auto msg = parser.parse("0210" + bitmap_for({39}) + "00");
    require(msg.present[39] && msg.fields[39] == "00", "DE39");
}

void nibss_table() {
    const auto t = Iso8583Parser::nibss_fields();
    struct Row { int de; FieldFormat f; std::size_t max; };
    const Row expected[] = {
        {2, FieldFormat::llvar, 19},   {3, FieldFormat::fixed, 6},
        {4, FieldFormat::fixed, 12},   {7, FieldFormat::fixed, 10},
        {11, FieldFormat::fixed, 6},   {12, FieldFormat::fixed, 6},
        {13, FieldFormat::fixed, 4},   {14, FieldFormat::fixed, 4},
        {18, FieldFormat::fixed, 4},   {22, FieldFormat::fixed, 3},
        {25, FieldFormat::fixed, 2},   {32, FieldFormat::llvar, 11},
        {35, FieldFormat::llvar, 37},  {37, FieldFormat::fixed, 12},
        {39, FieldFormat::fixed, 2},   {41, FieldFormat::fixed, 8},
        {42, FieldFormat::fixed, 15},  {49, FieldFormat::fixed, 3},
        {55, FieldFormat::lllvar, 510}, {123, FieldFormat::lllvar, 15},
    };
    int configured = 0;
    for (const auto& spec : t) configured += spec.format != FieldFormat::unused;
    require(configured == 20, "table must define exactly 20 DEs");
    for (const auto& r : expected) {
        const auto& s = t[static_cast<std::size_t>(r.de)];
        require(s.format == r.f && s.maximum == r.max,
                "DE" + std::to_string(r.de) + " misconfigured");
    }
}

void malformed() {
    Iso8583Parser parser;
    const std::string good = sample_0200();

    require_parse_error([&] { parser.parse(""); }, "empty payload");
    require_parse_error([&] { parser.parse("020"); }, "short MTI");
    require_parse_error([&] { parser.parse("02X0" + bitmap_for({39}) + "00"); },
                        "non-digit MTI");
    require_parse_error([&] { parser.parse("0200" + std::string("40000000")); },
                        "truncated primary bitmap");
    require_parse_error([&] { parser.parse("0200G000000000000000"); },
                        "non-hex bitmap");
    require_parse_error([&] { parser.parse("0200800000000000000040000000"); },
                        "truncated secondary bitmap");
    require_parse_error([&] { parser.parse(good + "X"); }, "trailing byte");
    require_parse_error([&] { parser.parse(good.substr(0, good.size() - 1)); },
                        "truncated last field");
    // Every possible truncation must be rejected, never crash.
    for (std::size_t n = 0; n < good.size(); ++n)
        require_parse_error([&] { parser.parse(good.substr(0, n)); },
                            "truncated at " + std::to_string(n));
    // DE5 is not in the table.
    require_parse_error([&] { parser.parse("0200" + bitmap_for({5}) + "000000000001"); },
                        "unknown DE5");
    // DE65 (secondary) is not in the table.
    require_parse_error([&] { parser.parse("0200" + bitmap_for({65}) + "X"); },
                        "unknown DE65");
    // LLVAR above maximum: DE2 declares 20 > 19.
    require_parse_error([&] {
        parser.parse("0200" + bitmap_for({2}) + "20" + std::string(20, '1'));
    }, "DE2 over maximum");
    // Non-digit and signed/space prefixes.
    require_parse_error([&] { parser.parse("0200" + bitmap_for({2}) + "1A123"); },
                        "non-digit LLVAR prefix");
    require_parse_error([&] { parser.parse("0200" + bitmap_for({2}) + " 1X"); },
                        "space in LLVAR prefix");
    require_parse_error([&] { parser.parse("0200" + bitmap_for({2}) + "-1X"); },
                        "sign in LLVAR prefix");
}

void boundaries() {
    // Exact remaining length is valid; zero-length read at the end is valid.
    std::size_t pos = 0;
    require(Iso8583Parser::parse_fixed("ABC", pos, 3) == "ABC" && pos == 3, "exact fit");
    require(Iso8583Parser::parse_fixed("ABC", pos, 0).empty() && pos == 3, "zero read at end");

    // Offset already beyond the buffer.
    pos = 10;
    require_parse_error([&] { Iso8583Parser::parse_fixed("ABC", pos, 0); }, "offset > size");

    // Huge length must not overflow offset + length.
    pos = 1;
    require_parse_error([&] {
        Iso8583Parser::parse_fixed("ABC", pos, std::numeric_limits<std::size_t>::max());
    }, "SIZE_MAX length");

    // Cursor must not move on failure.
    pos = 1;
    try { Iso8583Parser::parse_fixed("ABC", pos, 5); } catch (const ParseError&) {}
    require(pos == 1, "cursor moved on failed FIXED");
    pos = 0;
    try { Iso8583Parser::parse_llvar("05AB", pos, 10); } catch (const ParseError&) {}
    require(pos == 0, "cursor moved on failed LLVAR");
    pos = 0;
    try { Iso8583Parser::parse_bitmaps("8000000000000000", pos); } catch (const ParseError&) {}
    require(pos == 0, "cursor moved on failed bitmap");

    // Length equal to maximum is valid; zero-length variable field is valid.
    pos = 0;
    require(Iso8583Parser::parse_llvar("05HELLO", pos, 5) == "HELLO", "LLVAR == maximum");
    pos = 0;
    require(Iso8583Parser::parse_lllvar("000", pos, 5).empty() && pos == 3, "empty LLLVAR");

    // Lower-case hex and all bits set.
    pos = 0;
    auto all = Iso8583Parser::parse_bitmaps("ffffffffffffffffFFFFFFFFFFFFFFFF", pos);
    require(pos == 32 && !all[1] && all[2] && all[64] && all[65] && all[128], "all bits");
}

void binary_bytes() {
    // Payload values may contain NUL bytes; the parser must not stop at them.
    Iso8583Parser::FieldTable t{};
    t[55] = {FieldFormat::lllvar, 510};
    Iso8583Parser parser(t);
    std::string value("\x01\x00\x9F\x26", 4);
    auto msg = parser.parse("0200" + bitmap_for({55}) + "004" + value);
    require(msg.fields[55] == value && msg.fields[55].size() == 4, "binary DE55");

    // High (negative char) bytes in a prefix or bitmap are rejected cleanly.
    std::size_t pos = 0;
    require_parse_error([&] { Iso8583Parser::parse_llvar(std::string("\xB0\xB3" "abc"), pos, 9); },
                        "high-bit prefix");
    pos = 0;
    require_parse_error([&] { Iso8583Parser::parse_bitmaps(std::string(16, '\xC1'), pos); },
                        "high-bit bitmap");
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, std::function<void()>>> cases = {
        {"full_message", full_message}, {"response", response_with_de39},
        {"nibss_table", nibss_table},   {"malformed", malformed},
        {"boundaries", boundaries},     {"binary", binary_bytes},
    };
    int failures = 0;
    bool selected = false;
    for (const auto& test : cases) {
        if (argc > 1 && test.first != argv[1]) continue;
        selected = true;
        try {
            test.second();
            std::cout << "PASS " << test.first << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
            ++failures;
        }
    }
    return selected && failures == 0 ? 0 : 1;
}