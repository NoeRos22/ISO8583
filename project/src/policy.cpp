#include "policy.hpp"
#include "database.hpp"
#include "iso8583_parser.hpp"
#include <exception>

namespace payment_gateway {
namespace {
bool digits_only(const std::string& s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}
Decision reject(const char* reason, const char* code) { return {false, reason, code}; }
}  // namespace

bool luhn_valid(const std::string& pan) {
    int sum = 0;
    bool double_it = false;
    for (std::size_t i = pan.size(); i-- > 0;) {
        const char c = pan[i];
        if (c < '0' || c > '9') return false;
        int digit = c - '0';
        if (double_it) {
            digit *= 2;
            if (digit > 9) digit -= 9;
        }
        sum += digit;
        double_it = !double_it;
    }
    return sum % 10 == 0;
}

MerchantLookup lookup_merchant(Database* db, const std::string& merchant_id) {
    if (!db) return MerchantLookup::failed;
    try {
        auto query = db->prepare("SELECT 1 FROM authorized_merchants WHERE merchant_ref = :id");
        query.bind(":id", std::string_view(merchant_id));  // bound, never concatenated
        return query.step() ? MerchantLookup::found : MerchantLookup::not_found;
    } catch (const std::exception&) {
        return MerchantLookup::failed;
    }
}

Decision evaluate(const ParsedMessage& request,
                  const std::function<MerchantLookup(const std::string&)>& lookup) {
    // Without these fields the rules cannot be applied: format error, not a business decline.
    if (!request.present[2] || !request.present[4] || !request.present[42] ||
        !digits_only(request.fields[4]))
        return reject("missing_or_invalid_field", "30");

    // Rule 1: whole minor units (DE4 is 12 digits, fits in long long), strictly below 10,000.00.
    if (std::stoll(request.fields[4]) >= 1000000) return reject("amount_limit", "61");

    // Rule 2: digits and length (12..19), then Luhn. The length check also rejects "".
    const std::string& pan = request.fields[2];
    if (pan.size() < 12 || pan.size() > 19 || !luhn_valid(pan)) return reject("invalid_pan", "14");

    // Rule 3: merchant, with three distinct results.
    switch (lookup(request.fields[42])) {
    case MerchantLookup::found: return {true, "all_rules_passed", ""};
    case MerchantLookup::not_found: return reject("unknown_merchant", "03");
    case MerchantLookup::failed: break;
    }
    return reject("merchant_lookup_failed", "96");  // technical failure, never 03
}
}  // namespace payment_gateway