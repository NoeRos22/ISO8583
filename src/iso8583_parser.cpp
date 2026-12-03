#include "iso8583_parser.hpp"

#include <utility>

namespace payment_gateway {

Iso8583Parser::Iso8583Parser(FieldTable fields)
    : fields_(std::move(fields)) {}

Iso8583Parser::FieldTable Iso8583Parser::nibss_fields() {
    FieldTable table{};

    // TODO 4: Describe the supported NIBSS Data Elements.
    // Example syntax (check the specification before entering a DE):
    // table[3] = {FieldFormat::fixed, 6};
    // For FIXED, 'maximum' is the exact field width.
    // For LLVAR/LLLVAR, 'maximum' is the largest allowed data length.

    table[2]   = {FieldFormat::llvar,  19};  // PAN
    table[3]   = {FieldFormat::fixed,   6};  // Processing code
    table[4]   = {FieldFormat::fixed,  12};  // Amount
    table[7]   = {FieldFormat::fixed,  10};  // Transmission date/time
    table[11]  = {FieldFormat::fixed,   6};  // STAN
    table[12]  = {FieldFormat::fixed,   6};  // Time, local transaction
    table[13]  = {FieldFormat::fixed,   4};  // Date, local transaction
    table[14]  = {FieldFormat::fixed,   4};  // Date, expiration
    table[18]  = {FieldFormat::fixed,   4};  // Merchant type
    table[22]  = {FieldFormat::fixed,   3};  // POS entry mode
    table[25]  = {FieldFormat::fixed,   2};  // POS condition code
    table[32]  = {FieldFormat::llvar,  11};  // Acquiring institution ID
    table[35]  = {FieldFormat::llvar,  37};  // Track 2 data
    table[37]  = {FieldFormat::fixed,  12};  // Retrieval reference number
    table[39]  = {FieldFormat::fixed,   2};  // Response code
    table[41]  = {FieldFormat::fixed,   8};  // Card acceptor terminal ID
    table[42]  = {FieldFormat::fixed,  15};  // Card acceptor ID code
    table[49]  = {FieldFormat::fixed,   3};  // Currency code, transaction
    table[55]  = {FieldFormat::lllvar, 510}; // ICC data
    table[123] = {FieldFormat::lllvar, 15};  // POS data code

    return table;
}

std::string Iso8583Parser::parse_fixed(const std::string& wire,
                                       std::size_t& offset,
                                       std::size_t length) {
    // TODO 1: Check the remaining bytes, extract and advance the offset.
    // Secure coding hint: check 'offset > wire.size()' FIRST. Then compare
    // 'length > wire.size() - offset' to avoid addition overflow.
    if (offset > wire.size())
        throw ParseError("cursor is beyond the end of the message");
    if (length > wire.size() - offset)
        throw ParseError("truncated field: need " + std::to_string(length) +
                         " bytes, " + std::to_string(wire.size() - offset) +
                         " available");

    std::string value = wire.substr(offset, length);
    offset += length;
    return value;
}

std::string Iso8583Parser::parse_llvar(const std::string& wire,
                                       std::size_t& offset,
                                       std::size_t maximum) {
    // TODO 2: Read and validate a TWO-digit decimal length prefix.
    // Reject non-digits, oversized lengths and truncated values.
    std::size_t cursor = offset;
    const std::string prefix = parse_fixed(wire, cursor, 2);

    // Two ASCII digits (max 99), so the value cannot overflow.
    std::size_t declared = 0;
    for (char c : prefix) {
        if (c < '0' || c > '9')
            throw ParseError("LLVAR: length prefix is not decimal");
        declared = declared * 10 + static_cast<std::size_t>(c - '0');
    }
    if (declared > maximum)
        throw ParseError("LLVAR: declared length " + std::to_string(declared) +
                         " exceeds maximum " + std::to_string(maximum));

    // parse_fixed() rejects a value that runs past the end of the buffer.
    std::string value = parse_fixed(wire, cursor, declared);
    offset = cursor;
    return value;
}

std::string Iso8583Parser::parse_lllvar(const std::string& wire,
                                        std::size_t& offset,
                                        std::size_t maximum) {
    // TODO 2: Same operation, with a THREE-digit decimal length prefix.
    // Consider sharing a private helper with parse_llvar.
    std::size_t cursor = offset;
    const std::string prefix = parse_fixed(wire, cursor, 3);

    std::size_t declared = 0;
    for (char c : prefix) {
        if (c < '0' || c > '9')
            throw ParseError("LLLVAR: length prefix is not decimal");
        declared = declared * 10 + static_cast<std::size_t>(c - '0');
    }
    if (declared > maximum)
        throw ParseError("LLLVAR: declared length " + std::to_string(declared) +
                         " exceeds maximum " + std::to_string(maximum));

    std::string value = parse_fixed(wire, cursor, declared);
    offset = cursor;
    return value;
}

Iso8583Parser::PresenceMap Iso8583Parser::parse_bitmaps(
    const std::string& wire, std::size_t& offset) {
    // TODO 3: Decode primary and optional secondary ASCII-hex bitmaps.
    // Validate hex characters and guard every read against truncation.
    std::size_t cursor = offset;
    PresenceMap present{};

    // Bitmap 0 covers DE1..DE64. If its bit 1 is set, bitmap 1 follows and
    // covers DE65..DE128.
    std::size_t bitmap_count = 1;
    for (std::size_t b = 0; b < bitmap_count; ++b) {
        const std::string hex = parse_fixed(wire, cursor, 16);

        for (std::size_t i = 0; i < hex.size(); ++i) {
            const char c = hex[i];
            unsigned nibble = 0;
            if (c >= '0' && c <= '9')      nibble = static_cast<unsigned>(c - '0');
            else if (c >= 'A' && c <= 'F') nibble = static_cast<unsigned>(c - 'A' + 10);
            else if (c >= 'a' && c <= 'f') nibble = static_cast<unsigned>(c - 'a' + 10);
            else throw ParseError("bitmap: invalid hexadecimal character");

            // Bits are numbered MSB first: 0x8 in the first nibble is bit 1.
            for (std::size_t bit = 0; bit < 4; ++bit) {
                if ((nibble & (0x8u >> bit)) != 0)
                    present[b * 64 + i * 4 + bit + 1] = true;
            }
        }

        if (b == 0 && present[1]) bitmap_count = 2;
    }

    // Bit 1 is the secondary-bitmap indicator, not a data element.
    present[1] = false;

    offset = cursor;
    return present;
}

ParsedMessage Iso8583Parser::parse(const std::string& payload) const {
    // TODO 5:
    // 1. Extract exactly four bytes of MTI.
    // 2. Decode bitmap(s).
    // 3. For each present DE, look up fields_[de].
    // 4. Dispatch to FIXED, LLVAR or LLLVAR.
    // 5. Reject unsupported DEs and extra bytes after the last field.
    // 6. Return only a complete ParsedMessage.
    ParsedMessage message;
    std::size_t cursor = 0;

    // 1. MTI: exactly four decimal digits.
    message.mti = parse_fixed(payload, cursor, 4);
    for (char c : message.mti) {
        if (c < '0' || c > '9')
            throw ParseError("MTI is not four decimal digits");
    }

    // 2. Bitmap(s).
    const PresenceMap present = parse_bitmaps(payload, cursor);

    // 3-4. Fields in ascending DE order, dispatched by format.
    for (std::size_t de = 2; de < present.size(); ++de) {
        if (!present[de]) continue;

        const FieldSpec& spec = fields_[de];
        std::string value;
        switch (spec.format) {
        case FieldFormat::fixed:
            value = parse_fixed(payload, cursor, spec.maximum);
            break;
        case FieldFormat::llvar:
            value = parse_llvar(payload, cursor, spec.maximum);
            break;
        case FieldFormat::lllvar:
            value = parse_lllvar(payload, cursor, spec.maximum);
            break;
        case FieldFormat::unused:
        default:
            // 5. Without a definition we cannot know where the field ends.
            throw ParseError("DE" + std::to_string(de) +
                             " is present but not defined in the field table");
        }

        message.present[de] = true;
        message.fields[de] = std::move(value);
    }

    // 5. The last field must end exactly at the end of the payload.
    if (cursor != payload.size())
        throw ParseError(std::to_string(payload.size() - cursor) +
                         " unexpected trailing byte(s) after the last field");

    // 6. Only a complete message is returned.
    return message;
}

} // namespace payment_gateway