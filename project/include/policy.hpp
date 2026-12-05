#pragma once
// Day 5 local rules. Pure functions: no sockets, no logging, no database writes.
// A pass means "may be forwarded", not "approved": the authorizer still decides.
#include <functional>
#include <string>

namespace payment_gateway {
struct ParsedMessage;
class Database;

// "failed" (database missing, locked, SQL error) is NOT the same as "not_found".
enum class MerchantLookup { found, not_found, failed };

struct Decision {
    bool allowed;
    std::string reason;    // e.g. "amount_limit"
    std::string response;  // DE39 when rejected, e.g. "61"
};

bool luhn_valid(const std::string& pan);
MerchantLookup lookup_merchant(Database* db, const std::string& merchant_id);

// Order (first failure wins): missing/invalid fields 30, amount 61, card 14,
// merchant 03. A failed merchant lookup gives 96, never 03.
Decision evaluate(const ParsedMessage& request,
                  const std::function<MerchantLookup(const std::string&)>& lookup);
}  // namespace payment_gateway