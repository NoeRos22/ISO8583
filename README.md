# Week 11 — Day 1: Debugging Fundamentals

## Contents

- `gateway/` — C++17 ISO 8583 gateway, CMake configuration, SQLite schema, and parser unit tests.
- `lecture/` — GDB lecture slides (PPTX).
- `worksheet/` — exercise instructions and five theory questions (PDF).
- `week11/day01/test_acceptance.py` — public integration tests.

## Prerequisites

Linux or the course development container with C++17, CMake, Boost headers, SQLite3 development files, Python 3 and GDB.

## Build

```bash
cmake -S gateway -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

## Public acceptance tests

```bash
python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario normal
python3 week11/day01/test_acceptance.py build/gateway gateway/schema.sql --scenario local
```

One of the acceptance scenarios is intentionally failing in the starting version. Do not modify the provided tests to force a passing result. Follow the worksheet instructions and submit the corrected source with `DEBUG_REPORT.md`.

No remote repository or cloud service is required to run this project.
