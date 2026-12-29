# Zag Language Specification — v0.0.2

This document specifies **exactly what the reference compiler implements**.
Anything not listed here is not implemented in v0.0.2.

## 1. Source files and lexical structure

- Source encoding is **UTF-8**. Identifiers are ASCII: `[_A-Za-z][_A-Za-z0-9]*`.
  Non-ASCII bytes are allowed inside strings and comments, rejected as tokens.
- Extensions: `.zag`.
- Whitespace separates tokens; newlines are not significant.
- Comments: `//` to end of line; `/* ... */` block comments (**not nested**).
- Integer literals: decimal (`42`), hex (`0x1F`), binary (`0b101`), octal
  (`0o17`), with `_` separators (`1_000_000`). No type suffixes.
- Float literals: `3.14`, `1e5`, `2.5e-3` (decimal digits required around
  the dot; no leading-dot literals).
- String literals: `"..."` with escapes `\n \t \r \0 \\ \" \' \xHH`.
  No multi-line strings in v0.0.2. `str` is UTF-8; the byte length is
  available via `len(s)`.
- Keywords: `fn let mut struct return if else while for in break continue
  defer unsafe import as extern true false`.

## 2. Types

| Type | Width | Notes |
| ---- | ----- | ----- |
| `bool` | 8-bit storage | `true` / `false` |
| `i8 i16 i32 i64` | 8/16/32/64 | signed two's complement |
| `u8 u16 u32 u64` | 8/16/32/64 | unsigned |
| `isize` | 64-bit on supported targets | pointer-sized signed |
| `usize` | 64-bit on supported targets | pointer-sized unsigned |
| `f32` / `f64` | IEEE binary32/64 | |
| `str` | `{ ptr, len }` | UTF-8 slice, len in bytes |
| `void` | — | only as function return type |
| `[T; N]` | N × T | fixed-size array, N ≥ 1 |
| `*T`, `*mut T` | pointer | read-only / mutable raw pointer |
| `struct` | declared | nominal, value semantics |

- Integer literal typing: literals adapt to the annotated type when they fit
  (`let x: u8 = 200;` works; `= 256` or `= -1` for unsigned is an error).
  Without context a literal is `i32` if it fits, else `i64`.
- Float literals default to `f64`, adapt to `f32` in annotated contexts.
- **No implicit conversions** between any distinct types; use `e as T`.

## 3. Top-level declarations

Only `fn`, `struct`, and `import` at file scope.

```zag
struct Player { name: str, health: i32, speed: f32 }

fn add(a: i32, b: i32) -> i32 { return a + b; }

import math;
```

- Structs: named fields with types, comma-separated (trailing comma allowed).
  A struct cannot contain itself by value (use a pointer); duplicate fields
  are rejected.
- Functions: `fn name(params) [-> type] { body }`. Parameters are immutable
  by default; `mut a: i32` makes a mutable copy.
- `-> i32` omitted means `void`.
- Entry point: `fn main() -> i32` (also allows `-> void`). No parameters.
- `extern fn name(params) -> T;` declares a runtime function; **only allowed
  in standard-library modules**, not user files.
- Duplicate function/struct names in the program (including modules) are errors.

## 4. Variables

```zag
let name: str = "Zag";   // immutable
let x = 42;               // inferred i32
mut counter: i32 = 0;     // mutable (also: `let mut counter: i32 = 0;`)
counter = counter + 1;
counter += 1;             // += -= *= /= %=
```

- Declarations **must** initialize (v0.0.2 has no deferred initialization).
- Shadowing in an inner scope is allowed; redeclaration in the same scope is
  an error.
- Assignment requires a mutable lvalue and matching types.

## 5. Operators

Arithmetic `+ - * / %`; comparison `== != < > <= >=`; logical `&& || !`
(short-circuit, bool only); bitwise `& | ^ ~ << >>`; assignment `= += -= *= /= %=`.

Precedence (tightest first):
`* / %` → `+ -` → `<< >>` → `< <= > >=` → `== !=` → `&` → `^` → `|` → `&&` → `||`.
Unary binds tighter than binary; `as`-casts bind tighter than binary operators.
`&&`/`||` are right-associative, everything else left-associative.

Defined-behavior notes:

- **Integer overflow wraps** (two's complement; no `nsw` flags are emitted).
- **Shift counts are masked** to the bit width (`x << 33` on i32 shifts by 1).
- **Division/remainder by zero traps at runtime** (SIGFPE on most platforms);
  a literal zero divisor is rejected at compile time.
- `%` takes the sign of the dividend (C semantics).
- Mixed integer types (`i32 + i64`) are compile errors — cast explicitly.
- `str + str` concatenates (allocates); `str ==/!= str` compares bytes.
- Pointer `==`/`!=` requires identical pointer types.

## 6. Control flow

```zag
if x > 10 { }
if x > 10 { } else if x > 5 { } else { }

while cond { }

for i in 0..10 { }       // i is immutable, scoped to the loop, i32 here
for i in a..b { }        // bounds must be one integer type (literals adapt)

break;
continue;
return;                  // void functions
return expr;
```

- Conditions must be `bool` — integers are not accepted.
- `for` ranges are half-open `[lo, hi)`; an empty range runs zero iterations.
- Struct literals are not allowed directly in `if`/`while` conditions and
  `for` bounds (parenthesize them) — mirrors Rust's rule for `if x { }`.

## 7. Functions and calls

- Calls: `name(args)` or `module.fn(args)`.
- Argument counts and types are checked; literal adaptation applies.
- Recursion is supported; mutual recursion across modules works.
- Non-void functions must return on **every** path (missing `else` counts).

## 8. Structs

```zag
let player = Player { name: "Zag", health: 100, speed: 5.5 };
print(player.health);
mut p2 = player;      // full copy
p2.health = 50;       // player.health is unchanged
```

- Literals require every field exactly once, in any order.
- Field types must match exactly.
- Structs are values: assignment copies; passing copies.
- Nested structs and arrays-in-structs work.
- Field access through a pointer needs an explicit dereference: `(*p).field`.

## 9. Arrays

```zag
let numbers: [i32; 5] = [10, 20, 30, 40, 50];
let zeros: [i32; 5] = [0; 5];        // repeat literal
print(numbers[0]);
mut a: [i32; 3] = [1, 2, 3];
a[1] = 9;                              // mutation requires mut
let n: i64 = 3;
let heap = alloc(i64, 16);             // *mut i64
unsafe { heap[0] = 5; }                // pointer indexing: no bounds check
```

- Index type: any integer. **Bounds-checked at runtime**; out-of-bounds
  prints `zag: array index out of bounds: ...` and exits with code 1 — never
  silent memory corruption.
- Pointer indexing has no bounds check and therefore requires `unsafe`.
- Arrays are values; literals must match the declared length exactly.

## 10. Strings

```zag
let s: str = "héllo";            // UTF-8, len == 6 bytes
let t: str = s + " world";
print(len(t));                   // 12 (bytes)
let part: str = t[0..6];        // slice, bounds-checked
print(part == "héllo");         // byte comparison
```

- `str` = UTF-8 slice `{ ptr, len }`; **`len` is bytes, not characters**.
- Slices `s[a..b]` require `a <= b <= len`, with `a` also checked when
  signed; violations trap with a clear message and exit code 1.
- Slices **borrow** from the original (no copy): they must not outlive it
  (not enforced at compile time in v0.0.2).
- Concatenation normally allocates a fresh buffer; freeing it is the caller's
  job (`free(s)`). The self-append form `s = s + x` is recognized as an owned
  append and grows `s` in place when possible.

## 11. Pointers and unsafe

```zag
mut value: i32 = 100;
let ptr: *mut i32 = &mut value;    // &mut requires a mutable lvalue
let ro: *i32 = &value;
unsafe {
    *ptr = 200;
    print(*ro);
    ptr[0] = 1;                    // indexing a raw pointer
}
```

- `&e` → `*T`, `&mut e` → `*mut T` (requires `e` mutable).
- **Any dereference (`*p` for read or write) and pointer indexing requires an
  `unsafe` block.** Taking an address does not.
- `unsafe` blocks nest and may contain any statements.
- v0.0.2 adds an intraprocedural ownership and borrow analysis: use after
  free, double free, use after move, returned references to locals, and
  conflicting `&mut` borrows are diagnosed. `unsafe` suppresses these checks.
  The analysis does not cover lifetimes of slices, struct fields, parameters,
  or globals. See `docs/MEMORY_SAFETY.md`.

## 12. defer

```zag
fn work(early: bool) -> i32 {
    let buf = alloc(u8, 1024);
    defer free(buf);
    defer print("second");
    if early { return 1; }
    return 0;
}
```

- Deferred statements run when their scope exits: normal fallthrough,
  `return`, `break`, and `continue` — innermost-first (LIFO).
- Multiple defers in one scope run in reverse declaration order.
- Deferred actions are expression statements, assignments, compound
  assignments, or blocks; `return` inside a deferred block is rejected.

## 13. Casting

```zag
let a: i32 = 42;
let b: f64 = a as f64;      // int -> float (signed or unsigned semantics)
let c: i8  = a as i8;       // truncating
let d: bool = a as bool;    // != 0
let e: i32  = true as i32;  // 1
let f: f64  = 97.5 as f64;  // identity
let g: i32  = 97.5 as i32;  // truncates toward zero (LLVM fptosi)
```

Numeric and bool casts only. `str`, structs, arrays, pointers, `void` cannot
be cast in v0.0.2.

## 14. Modules

```zag
import math;
fn main() -> i32 { return math.sqrt(2.0) as i32; }
```

- `import name;` loads, in order: (1) already-loaded module, (2) the standard
  library (`<std>/name/name.zag`), (3) a local file (`<dir>/name.zag`).
- Standard modules (see `std/`): `core`, `io`, `strings`, `math`, `memory`,
  `platform`.
- Module functions are called `mod.fn(...)`; module structs `mod.Name { .. }`.
- Duplicate imports are no-ops. **Circular imports are detected and reported
  as a warning** — cycles are tolerated because all declarations register
  before any body is analyzed; use it for mutual recursion.
- Builtins that need no import: `print`, `len`, `alloc`, `free`.

## 15. Standard library surface (v0.0.2)

```
core:     panic(msg)
io:       write(s), read_line() -> str
strings:  len(s) -> usize, concat(a, b) -> str, eq(a, b) -> bool,
          contains(haystack, needle) -> bool
math:     sqrt, pow, abs, abs_i, floor, ceil, round, min, max, min_i, max_i
memory:   alloc_bytes(n) -> *mut u8, realloc(p, n) -> *mut u8,
          size_of(TYPE) -> usize   (compile-time constant)
platform: os() -> str, arch() -> str   (compile-time constants of the TARGET)
```

`memory.size_of(i32)` = 4; `memory.size_of(str)` = 16; `platform.os()` on a
`--target aarch64-linux` build returns `"linux"` — the constants describe the
target, not the host.

## 16. Diagnostics

Errors print `file:line:col: error: message` with a hint line when helpful;
compilation stops after the first failing stage; up to 64 errors are reported
per file. Exit code is 1 on any error, 2 on CLI misuse, 0 otherwise.
