# DEBUG_REPORT — Local declines stored as `PENDING`

## 1. Symptom and reproduction

`normal` passes, but `local` fails. Locally declined transactions (RC 61/14/03) send the correct ISO response to the
client, but their database row stays `PENDING` with no outcome code.

```
$ python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario local
AssertionError: SQLite mismatch:
expected=[('005001', 'DECLINED', '61'), ('005002', 'DECLINED', '14'), ('005003', 'DECLINED', '03')]
actual=[('005001', 'PENDING', None), ('005002', 'PENDING', None), ('005003', 'PENDING', None)]
```

**Test command:**

```bash
cmake -S gateway -B build -DCMAKE_BUILD_TYPE=Debug && cmake --build build -j2
python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario local
```

For the GDB session I loaded the schema into `/tmp/gateway.sqlite` and sent a single `0100` from a Python terminal
command. The amount is `000001000000`, so the gateway must decline it locally with RC 61. The result was
`rows: [('005001', 'PENDING', None)]`.


## 2. GDB commands and evidence

`grep -n "DECLINED" gateway/src/session.cpp` shows that only the UPDATE branch of `record_transaction()` (line 100)
writes the final status. My hypothesis was that this branch is never reached for local declines.

```
gdb -q --args ./build/gateway 127.0.0.1:8500 127.0.0.1:8501
(gdb) set environment ISO8583_DB_PATH /tmp/gateway.sqlite
(gdb) break payment_gateway::Session::record_transaction
(gdb) break session.cpp:100          # UPDATE branch
(gdb) run
```

In another terminal

```
python3 - 8500 /tmp/gateway.sqlite <<'EOF'
import socket, sqlite3, sys, time
from datetime import datetime, timezone

port, db = int(sys.argv[1]), sys.argv[2]

f = {
    2: "164111111111111111",
    4: "000001000000",
    11: "005001",
    13: datetime.now(timezone.utc).strftime("%m%d"),
    37: "000000005001",
    42: "MERCHANT0000001"
}

p = (
    "0100"
    + f"{sum(1 << (64 - d) for d in f):016X}"
    + "".join(v for _, v in sorted(f.items()))
).encode()

with socket.create_connection(("127.0.0.1", port), timeout=600) as s:
    s.sendall(len(p).to_bytes(2, "big") + p)

    n = int.from_bytes(s.recv(2), "big")
    b = b""

    while len(b) < n:
        b += s.recv(n - len(b))

print("response:", b.decode())
time.sleep(0.3)

print(
    "rows:",
    sqlite3.connect(db).execute(
        "SELECT stan,status,outcome_code FROM transactions"
    ).fetchall()
)
EOF
```

**1st call: the request (works)**

```
(gdb) bt 2
#1  Session::start (...) at session.cpp:302
(gdb) frame 1
(gdb) list
302                     record_transaction(request,"request");
303                     record_transaction(response,"request");
(gdb) print request.mti        $1 = "0100"
(gdb) print reason             $2 = "61"
(gdb) frame 0
(gdb) until 68
(gdb) print operation          $3 = "AUTHORIZATION"    -> INSERT, row created as PENDING
(gdb) continue
```

**2nd call: the decline response (fails)**

```
(gdb) bt 2
#1  Session::start (...) at session.cpp:303
(gdb) frame 1
(gdb) print response.mti       $4 = "0110"
(gdb) print response.fields[39] $5 = "61"
(gdb) frame 0
(gdb) print direction          $6 = "request"          <- wrong label for a response
(gdb) until 68
(gdb) print is_request         $7 = true
(gdb) print operation          $8 = 0x0                <- 0110 not found among request MTIs
(gdb) next
118     }                                              <- returns early, no UPDATE
(gdb) continue
```

Breakpoint 2 (line 100) was **never hit**. For comparison, `list session.cpp:336,341` shows that the forwarded path
(line 340) calls `record_transaction(response,"response")`, and that path works.

## 3. Root cause and fix

On a local decline, `Session::start()` records the request (INSERT, `PENDING`) and then the decline response, which
should UPDATE that row to `DECLINED`. Line 303 labelled the response as `"request"`.

`record_transaction()` uses that label to choose which MTI column to search and whether to INSERT or UPDATE. The
lookup searched for `0110` among request MTIs, found nothing, left `operation` as `nullptr`, and returned silently at
line 68. The row was never completed.

The bug went unnoticed for three reasons:

- The client still received the correct response.
- The function fails without logging anything.
- CTest only tests the parser.

**Fix** (`gateway/src/session.cpp:303`):

```diff
-                    record_transaction(response,"request");
+                    record_transaction(response,"response");
```

This makes the local-decline path match the forwarded path at line 340, which already worked. `make_decline()` copies
STAN, date and RRN, so the UPDATE finds the right row. No other code or test was changed.

## 4. Final results

After the fix, the same GDB session shows `direction = "response"`, `operation = "AUTHORIZATION"`, and breakpoint 2
(line 100) is hit. The row is stored as `('005001', 'DECLINED', '61')`.

```
$ ctest --test-dir build --output-on-failure
1/1 Test #1: parser_complete ..................   Passed
100% tests passed, 0 tests failed out of 1

$ python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario normal
PASS normal: ISO responses, routing and persistence

$ python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario local
PASS local: ISO responses, routing and persistence
```
 