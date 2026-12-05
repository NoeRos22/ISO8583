# Week 10 Day 5 – Written answers

## 1. Why can a gateway reject a request locally while an upstream authorization remains necessary for allowed requests?

The gateway's rules only check what is inside the message: the amount limit, the card
number format (Luhn) and the merchant table. If one of them fails, the request can never
succeed, so it is safe to reject it locally. Passing them does not mean the payment is
valid: the gateway does not know the account's balance, status, PIN or fraud risk. Only
the authorizer has that information, so a local pass means "may forward", not "approved".

## 2. Explain how backpressure differs from a transaction policy check.

Backpressure protects the gateway's resources. It depends on load: when work arrives
faster than it can be handled, the gateway slows down or stops reading. The same request
could be accepted later. A policy check is a business decision about one transaction
(amount, card, merchant). It gives the same answer under any load and returns a response
code such as 61, 14 or 03. In this gateway, backpressure means a session only reads more
data after the previous data has been written; policy is `evaluate()`.

## 3. Why should policy evaluation return an explicit result and reason instead of mixing database writes into every rule?

A rule that only returns a decision and a reason is simple, predictable and easy to test.
The session then saves the record, sends the reply and logs the event once, in one place.
If each rule wrote to the database, one request could create duplicate or partial records,
and the rules would depend on the database. The reason (for example `amount_limit`) also
makes every decision easy to audit.

## 4. What is the risk of treating an SQL lookup failure as "merchant not registered"?

It hides a technical problem behind a false business answer. If the database is locked or
missing, every valid merchant would be declined with 03, the records would show the wrong
reason, and operators would not see that there is an outage. A lookup failure must be
handled as "could not check": this gateway responds with 96 and never forwards the request
or reports 03.

## 5. Why is a monotonic clock preferable to wall-clock time when measuring gateway latency?

The wall clock can be changed while the program runs, for example by time synchronization
or by an administrator. If it changes during a measurement, the elapsed time can be wrong
or even negative. `std::chrono::steady_clock` only moves forward at a steady rate, so the
difference between two readings is always a reliable duration.