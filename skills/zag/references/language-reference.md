# Zag language reference

This is the complete surface of Zag v0.0.6. Anything absent here is absent
from the language.

## Files and program structure

- File extension `.zag`, UTF-8 source, ASCII identifiers (`[_A-Za-z][_A-Za-z0-9]*`).
- A file contains only `import`, `struct` and `fn` declarations at top level.
  Statements at file scope are a parse error.
- Comments: `//` line, `/* ... */` block (not nested).
- Entry point: `fn main() -> i32` or `fn main() -> void`, no parameters.
- Keywords: `fn let mut struct return if else while for in break continue defer
  unsafe import as extern true false`.

## Types

| Type | Meaning |
| --- | --- |
| `bool` | `true`, `false` |
| `i8 i16 i32 i64` | signed integers, two's complement |
| `u8 u16 u32 u64` | unsigned integers |
| `isize usize` | pointer-width integers |
| `f32 f64` | IEEE-754 floats |
| `str` | `{ ptr, len }` pair; length in bytes; UTF-8 by convention |
| `void` | function return type only |
| `[T; N]` | fixed-size array of `N` elements, `N >= 1` |
| `*T`, `*mut T` | raw pointers (read-only, mutable) |
| `mod.Struct` | a struct defined in module `mod` |

There are no user-defined type aliases, no tuples, no enums, no unions, no
slices as types (slicing produces `str`), and no function types.

## Literals

```zag
let a = 42;          // i32 (i64 if it does not fit i32)
let b: u8 = 200;     // adapts to the annotation; 256 would be an error
let c = 0xFF;        // hex; also 0b1010 and 0o17, '_' separators allowed
let d = 3.5;         // f64 (f32 when the context needs f32)
let e = 1.5e-3;      // exponent form
let f = "text\n";    // escapes: \n \t \r \0 \\ \" \' \xHH
let g = true;
let h: [i32; 3] = [1, 2, 3];
let i: [i32; 3] = [0; 3];   // repeat literal
```

Integer literal adaptation is the only implicit conversion in the language:
an unannotated literal takes the type its context requires, provided it fits.

## Variables

```zag
let x: i32 = 1;      // immutable
mut y: i32 = 2;      // mutable
let mut z: i64 = 3;  // mutable, alternative spelling

y = 5;               // assignment requires `mut`
y += 1;              // += -= *= /= %=
```

A declaration must initialize. Redeclaring in the same scope is an error;
shadowing in an inner scope is allowed. Without an annotation, the type comes from the
initializer: `let x = 42;` is `i32` for the rest of the scope.

## Expressions and operators

Precedence, tightest first:

```
unary:  -x  !b  *p  &x  &mut x
  * / %
  + -
  << >>
  < <= > >=
  == !=
  &
  ^
  |
  &&
  ||
```

`as` binds tighter than any binary operator. `&&` and `||` are
right-associative and short-circuit (right operand evaluated only when needed).
All other binary operators are left-associative. Parentheses always work.

Binary operator support:

| Operands | Supported |
| --- | --- |
| integers, same type | `+ - * / % << >> & \| ^ == != < <= > >=` |
| floats, same type | `+ - * / == != < <= > >=` (no `%`, no shifts, no bitwise) |
| `bool` | `== !=` and `&& \|\| !` |
| `str` | `+` (concatenate), `==`, `!=` (byte comparison) |
| pointers, identical type | `==`, `!=` |

Mixing types is an error, including `i32 + i64` and `i32 + f64`. Use casts.

Semantics:

- Integer arithmetic wraps (no overflow trap); a literal zero divisor is a
  compile error, and dividing by a runtime zero is undefined behaviour.
- `%` follows the sign of the dividend.
- Shift counts are masked to the bit width (`x << 33` on `i32` shifts by 1).
- Float comparisons follow IEEE-754 (`NaN != NaN`).

## Statements

```zag
fn demo(n: i32) -> i32 {
    let step: i32 = 2;             // declaration
    mut total: i32 = 0;            // declaration
    total = total + n;             // assignment
    total += step;                 // compound assignment
    if total > 10 {                // if / else if / else, condition must be bool
        total -= 10;
    } else if total > 5 {
        total = 5;
    } else {
        total = 0;
    }
    while total < 100 {            // while
        total += 10;
    }
    for i in 0..5 {                // for over a half-open range
        total += i;                // `i` is immutable and loop-scoped
    }
    for j in 2..2 { }              // zero iterations
    while total < 200 {
        if total == 150 { break; }     // break exits the innermost loop
        if total % 2 == 0 { total += 1; continue; }
        total += 3;
    }
    return total;                  // or plain `return;` in a void function
}
```

`if`, `while` and `for` conditions are `bool`/range; an integer condition is a
type error. A bare block `{ ... }` is a statement and introduces a scope.

## Functions

```zag
fn add(a: i32, b: i32) -> i32 {
    return a + b;
}

fn log(text: str) { }             // `-> void` may be omitted

fn bump(mut n: i32) -> i32 {      // `mut` parameter: mutable copy
    n += 1;
    return n;
}

fn main() -> i32 {
    print(add(1, 2));
    print(bump(1));
    return 0;
}
```

- Parameters are immutable unless declared `mut`; `mut` copies the argument.
- Every non-void function must return on every path.
- Recursion, mutual recursion and cross-module recursion are supported.
- Functions are called as `name(...)` or `module.name(...)`; there are no
  default arguments, varargs, overloading or nested functions.

## Structs

```zag
struct Point {
    x: f64,
    y: f64
}

fn main() -> i32 {
    let p = Point { x: 1.0, y: 2.0 };
    print(p.x);
    mut q = p;          // full copy
    q.x = 3.0;          // p.x is unchanged
    let arr: [Point; 2] = [p, q];
    print(arr[1].x);
    return 0;
}
```

- Struct literals must initialize every field exactly once, in any order:
  `Point { y: 2.0, x: 1.0 }` is valid.
- Field access through a pointer needs a dereference: `(*p).x`.
- Structs are values: assignment, argument passing and returns copy.
- A struct cannot contain itself by value.
- Struct names are scoped to their module. Inside a module its own structs
  resolve by the unqualified name; two modules may declare the same struct
  name, and from outside they are distinct types (`a.Item`, `b.Item`).
  Qualified names are valid wherever a type is written, including
  `alloc(a.Item, 4)` and `memory.size_of(a.Item)`.
- Struct literals are not allowed directly in `if`/`while` conditions or `for`
  bounds (the `{` would start the body), and parentheses do not help. Bind the
  value first: `let p = Point { x: 1.0, y: 0.0 }; if p.x > 0.0 { ... }`.

## Arrays

```zag
let a: [i32; 5] = [10, 20, 30, 40, 50];
let zeros: [i32; 4] = [0; 4];
mut grid: [[i32; 2]; 2] = [[1, 2], [3, 4]];

print(a[0]);            // bounds-checked at runtime in safe code
grid[1][0] = 9;         // mutation requires `mut`
print(len(a));          // 5 (element count, not bytes)

let heap = alloc(i32, 16);   // *mut i32 with 16 elements
unsafe {
    heap[0] = 7;             // pointer indexing: no bounds check
    print(heap[0]);
}
free(heap);
```

- The index may be any integer type.
- Out-of-range access prints `zag: array index out of bounds: index I, length
  L (at file.zag:N)` and exits with status 1.
- Arrays copy on assignment.

## Strings

```zag
let s: str = "hello";
print(len(s));                 // 5, bytes
let t: str = s + " world";     // allocates; caller owns `t`
print(t == "hello world");     // true
let slice: str = t[0..5];      // bounds-checked, no copy
print(slice);                  // hello
free(t);
```

- Lengths and indices are bytes, not characters.
- `s[a..b]` requires `0 <= a <= b <= len(s)`; otherwise
  `zag: invalid slice bounds: [a..b] (at file.zag:N)` and exit status 1.
- `+` allocates. Free the result unless it is a literal or a slice.
- `s = s + x` on the same variable is compiled as an in-place append (grows
  the buffer); it is still owned by `s` and must be freed once.
- There are no string methods and no indexing of single bytes; use slicing and
  `strings.*` helpers.

## Pointers, `unsafe`, allocation

```zag
fn main() -> i32 {
    mut value: i32 = 100;
    let ro: *i32 = &value;          // address-of is safe
    let rw: *mut i32 = &mut value;  // mutable address-of is safe
    unsafe {
        print(*ro);                 // dereference requires unsafe
        *rw = 200;
        print(*rw);
    }

    let buf = alloc(u8, 64);        // *mut u8, 64 bytes, uninitialized
    defer free(buf);                // runs on every exit from the scope
    unsafe {
        buf[0] = 65;
        print(buf[0]);
    }
    return 0;
}
```

- `alloc(T, n)` allocates `n * sizeof(T)` bytes aligned for `T`.
- `free(p)` accepts `*T`, `*mut T`, or a `str` produced by concatenation.
- Allocation failure prints `zag: out of memory: allocation of N bytes failed`
  and exits with status 70; it never returns null.
- `unsafe { ... }` is a block; dereference (`*p`) and pointer indexing (`p[i]`)
  outside it are compile errors. It disables the ownership checks and nothing
  else.

## Ownership and borrow checking

The checker is intraprocedural and runs on `check`, `build` and `run`.

It reports as errors:

| Diagnostic | Trigger |
| --- | --- |
| `double free of 'p'` | freeing the same value twice |
| `use of freed value 'p'` | using a value after `free` |
| `use after move of 'p'` | using a value after it was moved by assignment |
| `cannot return a reference to a local` | returning `&local` |
| `conflicting mutable borrows` | `f(&mut x, &mut x)` |
| `use of 'x' while mutably borrowed` | mixing `&mut x` and a read in one call |
| `owned value 'p' is never freed` | warning for an allocation that is never freed |

Not tracked: ownership through parameters/returns, struct fields, array
elements or globals. Borrows last one statement. It is not Rust's borrow
checker; do not promise Rust-level guarantees.

## defer

```zag
fn write_file() -> i32 {
    let p = alloc(u8, 4);
    defer free(p);          // reverse order, innermost scope first
    defer print("done");
    return 0;               // both defers run
}
```

`defer` accepts a call/expression statement, an assignment, a compound
assignment or a block. `return` inside a deferred block is rejected. Defers do
not run if the process exits abnormally (`exit`, `SIGFPE`).

## Casts

```zag
let i: i32 = 300;
let u: u8 = i as u8;        // truncates to 44
let f: f64 = i as f64;
let b: bool = i as bool;    // i != 0
let back: i32 = 3.9 as i32; // truncates toward zero -> 3
```

Allowed: numeric ↔ numeric, integer → `bool`. Rejected: anything involving
`str`, structs, arrays, pointers or `void`.

## Modules

```zag
import math;   // standard-library module
import util;   // ./util.zag, next to the importing file
import helper; // ./helper.zag
```

Resolution order: already loaded → `<std>/name/name.zag` → sibling
`<dir of importer>/name.zag`. Use declarations as `math.sqrt(2.0)`,
`util.helper()`, `util.Data { value: 1 }`, `*util.Data`.

The std directory is found from `ZAG_STD_DIR` when set, otherwise next to the
compiler binary (`../std`, `../share/zag/std`, ...), otherwise by walking up
from the root source file to a directory containing `std/core/core.zag`.

```zag
// a.zag and b.zag may both declare `struct Item`
import a;
import b;
import memory;

fn main() -> i32 {
    let x = a.make(7);          // a.Item
    let y: b.Item = b.make("hi");
    print(a.get(x));
    print(memory.size_of(a.Item));   // 4
    print(memory.size_of(b.Item));   // 24 (str is 16 bytes, i64 is 8)
    return 0;
}
```

Circular imports produce a warning and are tolerated because all declarations
are registered before bodies are checked. `extern fn` declarations are only
allowed in standard-library modules.

## Builtins and the standard library

Builtins: `print(x)`, `len(str)`, `alloc(T, n)`, `free(p)`.
Modules: `core`, `io`, `strings`, `math`, `memory`, `platform`.
See [standard-library.md](standard-library.md).

## Not in the language

Generics, traits/interfaces, closures, lambdas, threads, `match`, `switch`,
enums, unions, tuples, named types/aliases, operator overloading, exceptions,
`try`/`catch`, `?`, macros, attributes, lifetimes, `const`, `static`/globals,
`main(argc, argv)`, string formatting (`printf`-style), string interpolation,
method-call syntax (`s.len()`), array `.length`, `while let`, `loop`,
multi-line string literals, and a package manager.

If a task requires one of these, implement the closest equivalent with what
exists (for example, a `while` loop instead of `match`, manual comparisons
instead of operator overloading) and state the limitation.
