# Week 10, Day 3 — ISO 8583 Parser (C++17)

This repository begins with the **completed Day 2 TCP gateway**. Its networking
code is provided so that you can concentrate on the ISO 8583 message parser.

## What you receive

- `include/iso8583_parser.hpp`: the complete public class interface and its contracts.
- `src/iso8583_parser.cpp`: function bodies with numbered `TODO` markers.
- `include/{session,gateway,logger}.hpp` and corresponding `.cpp` files:
  the working Day 2 reference gateway.
- `CMakeLists.txt`: builds the gateway and the standalone parser library.
- `tests/parser_tests.cpp`: public tests for the parser.
- `Day_03_Student_Worksheet.md`: assignment and five secure-coding questions.

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The starter **compiles**, but the parser tests intentionally fail until the
`TODO` implementations are complete.

## Important boundaries

1. The parser receives an entire ISO **payload**. Do not include the two-byte
   TCP length header in `Iso8583Parser::parse()`.
2. Use the NIBSS POS Interface v1.16 specification supplied in the lab.
   Never assume that another ISO 8583 profile has identical field formats.
   The [official NIBSS specification](https://nibss-plc.com.ng/wp-content/uploads/2023/03/pos-interface-specification-ver-1-161.pdf)
   is also available online.
3. The bitmap in this exercise uses 16 ASCII hexadecimal characters per
   64-bit bitmap. Support primary and secondary bitmaps.
4. Only decode fields. No Luhn checks, authorization logic, SQL, or response
   generation is required today.
5. Do not silently accept truncated data, unknown fields or leftover bytes.
   Throw `ParseError` and do not return partial results.
6. The Day 2 gateway continues forwarding bytes unchanged. The parser is a
   separate component; do not modify transaction contents while parsing.

Keep the given class and function signatures. Automated grading calls them
directly, so replacing the interface will make otherwise working code harder
to grade.

## Secure Coding Questions — Answers

### 1. Short FIXED field

`substr(offset, 6)` does not fail but it quietly returns
5 bytes. If the parser accepts that, the cursor moves 6 bytes, and every later
field is read from the wrong place. A short read must count as a failed parse.

**Safe check:** first confirm the cursor is inside the payload, then compare
against the bytes remaining.

```cpp
if (offset > wire.size() || 6 > wire.size() - offset)
    throw ParseError("truncated field");
```

### 2. `offset + length` overflow

`std::size_t` is unsigned. If `length` is huge, `offset + length` can wrap
around past the largest value and become a small number. The check then passes,
and the code reads far beyond the payload.

The safe version:

```cpp
if (offset > wire.size() || length > wire.size() - offset)
    throw ParseError("truncated field");
```

Check `offset` first. Then the subtraction gives the bytes remaining, and it
cannot wrap.

### 3. 24 bytes into `char buffer[16]`

This is a **stack buffer overflow**. The extra 8 bytes are written past the end
of the buffer and overwrite whatever is next to it on the stack, such as other
local variables or the function's saved return address.

How it can become code execution:

1. The write runs past the buffer and reaches the saved return address.
2. When the function returns, the processor jumps to the corrupted address.
3. Under further conditions, the attacker can run injected code, or reuse code
   already in the program (code reuse).

**Coding-level defense:** check the length before copying
(`if (n > sizeof buffer) reject;`), or use `std::string` or `std::vector`, which
own their memory and resize automatically.

### 4. `memcpy` with `declared_length`

`declared_length` comes from the sender, so it cannot be trusted. If it is
larger than 32, `memcpy` writes past the vector's allocation. This **heap overflow**
can damage other objects or the memory allocator's own records,
leading to a crash, corrupted data or a path to code execution. If the message
is shorter than declared, the copy also reads past the end of `input`.

Checks before the copy:

1. The length prefix is digits only.
2. `declared_length` is within the specification's maximum.
3. `declared_length` is no larger than the bytes remaining in `input`.
4. `declared_length` is no larger than `buffer.size()`.

### 5. `printf(received_text)`

This is **format-string injection**: received data is treated as instructions.
`printf` treats `%` sequences in its first argument as directives. If the sender
controls the format, they can include directives like `%x` or `%p` to read
memory the program never meant to show, or `%n` to write to memory in some
cases.

`printf("%s", received_text)` is safer because the format is fixed by the
programmer. The sender controls only the data, and the text is simply printed.