# Week 10 Day 4 - SQL and relational database questions

## 1. What is SQL injection? Explain the difference between the SQL statement and its bound parameter values, and why parameterized queries protect against this vulnerability.

**SQL injection** happens when untrusted input is pasted into the text of a SQL
statement, so the input can change what the statement does. For example:

```cpp
std::string sql = "SELECT * FROM users WHERE name = '" + input + "'";
```

With the input `' OR 1=1 --`, the query becomes
`... WHERE name = '' OR 1=1 --'`. The quote ends the string, `OR 1=1` is always
true, and `--` comments out the rest, so every row is returned.

- The **SQL statement** is the fixed command written by the developer, with
  placeholders: `SELECT id FROM transactions WHERE stan = :stan AND rrn = :rrn`.
- The **bound parameter values** are the data sent separately to fill those
  placeholders, e.g. `bind(":stan", stan)`.

A **parameterized query** is prepared (compiled) before any input is seen, so
its structure is fixed. The input is then bound only as a value: quotes and
keywords in it are plain characters, never SQL. A parameter cannot become a
table name, a column or a keyword, so the attacker cannot change the query.

## 2. Explain the purpose of a primary key and a foreign key in a relational database. Give an example of how each could be used in a transaction-processing system.

A **primary key** uniquely identifies each row; it must be unique and not NULL.
Example: `transactions.id` identifies one payment operation, even when two
operations share a merchant, an amount, or a STAN/RRN on different days.

A **foreign key** is a column that must match the primary key of a row in
another table. It creates relationships between entities. Example:
`transactions.terminal_id REFERENCES terminals(terminal_id)`, so a transaction
cannot be recorded for an unknown terminal. 

## 3. A transaction requires two related database updates, but the second one fails. Explain atomicity and how COMMIT and ROLLBACK preserve a consistent result.

**Atomicity** means a transaction is all or nothing: either every change is
saved, or none is.

Example: approving a payment needs (1) an `UPDATE` of the status to
`APPROVED` and (2) an `INSERT` of the `APPROVED` event. Both run after `BEGIN`,
and their changes stay provisional until the transaction ends.

- If both succeed, **COMMIT** makes both changes permanent at the same time.
- If the second fails, **ROLLBACK** undoes every change since `BEGIN`,
  including the first update.

## 4. Two database clients read the same record and both attempt to update it. What is a lost update? Explain one database-level method of preventing it.

A **lost update** happens when two clients read the same row, each computes a
new value, and each writes it back. The second write silently overwrites the
first.

One way to prevent it is an **atomic conditional update**: include the
expected current value in the `WHERE` clause and check how many rows changed.

```sql
UPDATE transactions SET status = 'APPROVED'
WHERE id = :id AND status = 'PENDING';
```

## 5. A database contains millions of transaction records. Explain how an index can speed up searches by a transaction reference and date, and identify one cost of maintaining indexes.

An **index** is a separate sorted structure that stores the
indexed values with a pointer to each row, like the index at the back of a
book. Without an index, a search such as
`WHERE rrn = :rrn AND transaction_date = :day` must read every row (a full
table scan), which is slow with millions of records.

**Cost:** every `INSERT`, `DELETE`, and `UPDATE` of an indexed column must also
update the index, which slows writes. Indexes also use extra storage.