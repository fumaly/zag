# Zag syntax

Everything on this page is implemented by the reference compiler. If a
construct is not described here, it is not part of the language.

## Source files

- Encoding: UTF-8. Identifiers are ASCII: `[_A-Za-z][_A-Za-z0-9]*`.
- Extension: `.zag`. Whitespace separates tokens; newlines are not significant.
- Comments: `//` to end of line, `/* ... */` (not nested).
- Integer literals: decimal, `0x1F`, `0b101`, `0o17`, with `_` separators.
- Float literals: `3.14`, `1e5`, `2.5e-3` (digits are required around the dot).
- String literals: `"..."` with escapes `\n \t \r \0 \\ \" \' \xHH`. No
  multi-line strings.
- Keywords: `fn let mut struct return if else while for in break continue
  defer unsafe import as extern true false`.

## Program structure

A file contains only `fn`, `struct` and `import` declarations.

```zag
struct Point { x: f64, y: f64 }

import math;

fn main() -> i32 {
    print("hello");
    return 0;
}
```

The entry point is `fn main() -> i32` or `fn main() -> void`. It takes no
parameters.

## Variables

```zag
let name: str = "Zag";     // immutable, annotated
let x = 42;                // immutable, inferred i32
mut counter: i32 = 0;      // mutable
let mut total: i64 = 0;    // mutable, alternative spelling
counter += 1;              // += -= *= /= %=
```

- A declaration must initialize its variable.
- Redeclaring a name in the same scope is an error; shadowing in a nested
  scope is allowed.
- Assignment requires a mutable lvalue and identical types.

## Operators

Arithmetic `+ - * / %`, comparison `== != < > <= >=`, logical `&& || !`
(short-circuit, `bool` only), bitwise `& | ^ ~ << >>`, assignment
`= += -= *= /= %=`.

Precedence, tightest first:

```
* / %   + -   << >>   < <= > >=   == !=   &   ^   |   &&   ||
```

Unary operators bind tighter than binary operators, and `as` binds tighter
than any binary operator. `&&` and `||` are right-associative; all other
binary operators are left-associative.

Numeric behaviour:

- Integer overflow wraps (two's complement); no `nsw` flags are emitted.
- Shift counts are masked to the bit width (`x << 33` on `i32` shifts by 1).
- A literal zero divisor is a compile error. Division or remainder by a
  runtime zero is undefined behaviour: it traps with `SIGFPE` on x86-64 at
  `-O0`, and optimized builds may assume it never happens.
- `%` takes the sign of the dividend (C semantics).
- Mixed integer types (`i32 + i64`) are compile errors; cast explicitly.
- `str + str` concatenates (allocates); `str == str` and `!=` compare bytes.
- Pointer `==`/`!=` requires identical pointer types.

## Control flow

```zag
if x > 10 {
    print("big");
} else if x > 5 {
    print("medium");
} else {
    print("small");
}

while countdown > 0 {
    countdown -= 1;
}

for i in 0..10 {        // half-open range, i is immutable, scoped to the loop
    print(i);
}

break;
continue;
return;                 // void functions
return value;
```

Conditions must be `bool`; integers are not accepted. An empty range runs
zero iterations.

Struct literals are not accepted directly in `if`/`while` conditions or in
`for` bounds, because the `{` starts the body. Parentheses do not change that;
bind the value first or call a function:

```zag
let p = Point { x: 1.0, y: 2.0 };
if p.x > 0.0 { print("positive"); }
```

## Functions

```zag
fn add(a: i32, b: i32) -> i32 {
    return a + b;
}

fn log_line(text: str) -> void {   // `-> void` may be omitted
    print(text);
}

fn bump(mut n: i32) -> i32 {       // `mut` parameter: mutable local copy
    n += 1;
    return n;
}
```

- Parameters are immutable unless declared `mut`.
- Calling: `add(1, 2)` or `module.function(args)`.
- Argument count and types are checked; integer literals adapt to the
  annotated parameter type.
- Recursion and mutual recursion (including across modules) work.
- A non-void function must return on every path.

## Statements

Statement forms: variable declarations, expression statements, assignments,
compound assignments, `if`, `while`, `for`, `break`, `continue`, `return`,
`defer`, and `unsafe` blocks. A block `{ ... }` is a statement and a scope.

```zag
fn process(flag: bool) -> i32 {
    let buf = alloc(u8, 64);
    defer free(buf);          // runs on every exit from this scope
    if flag {
        return 1;
    }
    return 0;
}
```

## defer

`defer <statement>` schedules a statement to run when its scope exits: normal
fallthrough, `return`, `break` or `continue`. Multiple defers run in reverse
declaration order, innermost scope first. Allowed deferred actions are
expression statements, assignments, compound assignments and blocks; a
`return` inside a deferred block is rejected.

## unsafe

Dereferencing a raw pointer (`*p`) and indexing a raw pointer (`p[i]`)
require an `unsafe` block. Everything else — allocating, freeing, taking an
address with `&` or `&mut` — is allowed outside `unsafe`. Inside `unsafe`,
type checking is unchanged; the ownership rules are suppressed.

```zag
mut value: i32 = 100;
let p: *mut i32 = &mut value;
unsafe {
    *p = 200;
    print(*p);
}
```

## Casting

`expr as T` works between numeric types and `bool`:

```zag
let a: i32 = 42;
let b: f64 = a as f64;   // widening
let c: i8 = a as i8;     // truncating
let d: bool = a as bool; // a != 0
let e: i32 = 3.9 as i32; // truncates toward zero
```

`str`, structs, arrays, pointers and `void` cannot be cast.

## Formatting

`zag fmt <file.zag>` rewrites the file from the parsed AST: four-space
indent, one statement per line, `{` on the same line, and parentheses only
where precedence requires them. `zag fmt --check <file.zag>` reports whether
the file is already formatted without changing it.
