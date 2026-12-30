# Zag standard library and builtins

Only what is listed here exists. `extern fn` declarations outside the standard
library are a compile error, so you cannot call arbitrary C functions.

## Builtins (no import needed)

| Builtin | Signature | Notes |
| --- | --- | --- |
| `print` | `print(x)` for `str`, `bool`, `i8`–`i64`, `u8`–`u64`, `f32`, `f64` | no newline for `str`; adds `\n` for everything else |
| `len` | `len(s: str) -> usize` | byte length |
| `alloc` | `alloc(T, n: usize) -> *mut T` | `n` elements, uninitialized; fails fast (exit 70) |
| `free` | `free(p)` | accepts `*T`, `*mut T`, or a `str` from concatenation |

```zag
fn main() -> i32 {
    print("no newline here:");
    print(42);            // "42\n"
    print(true);          // "true\n"
    print(3.5);           // "3.5\n"
    print(len("héllo"));  // 6 (bytes)
    let buf = alloc(u8, 16);
    free(buf);
    return 0;
}
```

## core

```zag
import core;

fn main() -> i32 {
    core.panic("fatal");   // prints "zag: panic: fatal", exits 1
    return 0;
}
```

## io

```zag
import io;

fn main() -> i32 {
    io.write("name: ");
    let line = io.read_line();   // without the trailing newline; "" at EOF
    io.write(line);
    io.write("\n");
    free(line);
    return 0;
}
```

## strings

```zag
import strings;

fn main() -> i32 {
    let joined = strings.concat("ab", "cd");   // "abcd", allocated
    print(strings.len(joined));                // 4
    print(strings.eq(joined, "abcd"));         // true
    print(strings.contains(joined, "bc"));     // true
    free(joined);
    return 0;
}
```

All byte-oriented. `strings.concat(a, b)` is equivalent to `a + b`.

## math

Floating-point unless the name ends in `_i` (then `i64`):

| Function | Signature |
| --- | --- |
| `sqrt` | `f64 -> f64` |
| `pow` | `f64, f64 -> f64` |
| `abs` | `f64 -> f64` |
| `floor` | `f64 -> f64` |
| `ceil` | `f64 -> f64` |
| `round` | `f64 -> f64` |
| `min` | `f64, f64 -> f64` |
| `max` | `f64, f64 -> f64` |
| `abs_i` | `i64 -> i64` |
| `min_i` | `i64, i64 -> i64` |
| `max_i` | `i64, i64 -> i64` |

```zag
import math;

fn main() -> i32 {
    print(math.sqrt(16.0));     // 4
    print(math.pow(2.0, 8.0));  // 256
    print(math.floor(-1.5));    // -2
    print(math.abs_i(-3));      // 3
    return 0;
}
```

Pass `f64` arguments: `math.sqrt(16.0)`, not `math.sqrt(16)` (an integer
literal in a `f64` parameter position adapts, but a typed integer does not).

## memory

```zag
import memory;

fn main() -> i32 {
    let n = memory.size_of(str);    // 16, compile-time constant for the target
    let p = memory.alloc_bytes(64); // *mut u8
    let q = memory.realloc(p, 128); // *mut u8
    free(q);
    print(n);
    return 0;
}
```

`size_of` takes a type: `memory.size_of(i32)`, `memory.size_of(str)`,
`memory.size_of(Point)`. Free with the `free` builtin (there is no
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

Both are compile-time constants chosen from the target triple.

## Compatibility notes

- `print` does not format: there is no `{}`/`%d` interpolation. Print pieces
  separately or build a `str` with `+`.
- Numbers print in their natural form; there is no width/precision control.
- `io.write` takes a `str` only; print numbers with `print`.
- Reading input returns an owned `str`; free it.
