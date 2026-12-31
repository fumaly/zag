# Standard library

The standard library is written in Zag (`std/*/*.zag`) and declares `extern`
functions implemented by the C runtime (`runtime/`). Builtins that need no
import are listed at the end.

## Module summary

| Module | Contents |
| --- | --- |
| `core` | `panic(message: str)` |
| `io` | `write(s: str)`, `read_line() -> str`, `read_all() -> str` |
| `strings` | `len`, `concat`, `eq`, `contains`, `byte_at` |
| `math` | `sqrt`, `pow`, `abs`, `abs_i`, `floor`, `ceil`, `round`, `min`, `max`, `min_i`, `max_i` |
| `memory` | `alloc_bytes(n)`, `realloc(p, n)`, `size_of(T)` |
| `platform` | `os()`, `arch()` |

## core

```zag
import core;

fn fail() -> void {
    core.panic("unreachable");   // prints "zag: panic: unreachable", exits 1
}
```

## io

```zag
import io;

fn main() -> i32 {
    io.write("Enter a name: ");
    let name = io.read_line();   // excludes the trailing newline
    io.write("Hello, ");
    io.write(name);
    io.write("\n");
    return 0;
}
```

`read_line` returns `""` at end of input. `read_all` reads the whole of stdin
including newlines, which is what the self-hosted lexer driver uses. Both
return an allocated `str`; free it when you are done with it.

## strings

```zag
import strings;

fn main() -> i32 {
    let a = "abc";
    let b = "def";
    let c = strings.concat(a, b);     // "abcdef", allocated
    print(strings.len(c));            // 6 (bytes)
    print(strings.eq(c, "abcdef"));   // true
    print(strings.contains(c, "cd")); // true
    free(c);
    return 0;
}
```

`strings.*` functions work on bytes. `len` counts bytes, and `contains`
performs a byte-substring search. `byte_at(s, i)` returns byte `i` as `u8`, or
`0` when `i` is out of range; it avoids allocating a one-byte slice in byte
scanners.

## math

All functions take and return `f64` unless the name ends in `_i`, which means
`i64`:

```zag
import math;

fn main() -> i32 {
    print(math.sqrt(9.0));      // 3
    print(math.pow(2.0, 10.0)); // 1024
    print(math.abs(-2.5));      // 2.5
    print(math.floor(3.7));     // 3
    print(math.ceil(3.2));      // 4
    print(math.round(3.5));     // 4
    print(math.min(1.5, 2.5));  // 1.5
    print(math.max_i(3, 9));    // 9
    print(math.abs_i(-7));      // 7
    return 0;
}
```

## memory

```zag
import memory;

fn main() -> i32 {
    let n = memory.size_of(str);      // 16, compile-time constant
    let p = memory.alloc_bytes(64);   // *mut u8
    let q = memory.realloc(p, 128);   // *mut u8
    free(q);
    print(n);
    return 0;
}
```

`size_of` accepts a type, not an expression: `memory.size_of(i32)`,
`memory.size_of(str)`. It is resolved at compile time from the target data
layout, so a cross-compiled program reports the target's sizes.

Free `alloc_bytes`/`realloc` results with the `free` builtin (there is no
`memory.free`).

## platform

```zag
import platform;

fn main() -> i32 {
    print(platform.os());    // "linux", "macos" or "windows"
    print(platform.arch());  // "x86_64" or "aarch64"
    return 0;
}
```

Both are compile-time constants derived from the target triple, so a
`--target aarch64-linux` build prints `linux` / `aarch64` even on an x86-64
host.

## Builtins

| Builtin | Type | Notes |
| --- | --- | --- |
| `print(x)` | depends on `x` | `i8..i64`, `u8..u64`, `f32`, `f64`, `bool`, `str`; appends a newline for numeric and `bool` values, none for `str` |
| `len(s)` | `str -> usize` | byte length; also accepts a fixed array and yields its element count as a constant |
| `alloc(T, n)` | `T -> usize -> *mut T` | `n` elements of `T`; contents are uninitialized |
| `free(p)` | pointer or `str` | releases memory obtained from `alloc`, `realloc` or string concatenation |

`alloc` does not zero memory. `print` on a `str` writes the exact bytes with
no trailing newline; `print` on numbers and `bool` adds `\n`.
