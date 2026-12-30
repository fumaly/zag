# Zag types

## Primitive types

| Type | Size | Notes |
| ---- | ---- | ----- |
| `bool` | 1 byte | `true` / `false` |
| `i8 i16 i32 i64` | 1/2/4/8 | signed, two's complement |
| `u8 u16 u32 u64` | 1/2/4/8 | unsigned |
| `isize` / `usize` | pointer width | 64-bit on supported targets |
| `f32` / `f64` | 4/8 | IEEE-754 |
| `str` | 16 bytes | `{ ptr, len }`, UTF-8 bytes, length in bytes |
| `void` | — | only as a function return type |
| `[T; N]` | N × sizeof(T) | fixed-size array, N ≥ 1 |
| `*T`, `*mut T` | pointer width | read-only / mutable raw pointer |

## Literals and inference

- An integer literal adapts to the annotated type when it fits:
  `let x: u8 = 200;` compiles, `let x: u8 = 256;` is an error.
- Without context an integer literal is `i32` if it fits, otherwise `i64`.
- A float literal is `f64` unless the context requires `f32`.

```zag
let a = 42;            // i32
let b: i64 = 42;       // i64
let c = 3.5;           // f64
let d: f32 = 3.5;      // f32
let ok: u8 = 200;      // fits
```

## No implicit conversions

There are no implicit conversions between distinct types. Two integer types,
an integer and a float, and `bool` and an integer are all distinct:

```zag
let a: i32 = 1;
let b: i64 = a as i64;      // required
let c: f64 = b as f64;
let d: bool = a != 0;
```

## Structs

```zag
struct Player {
    name: str,
    health: i32,
    speed: f32
}

fn main() -> i32 {
    let p = Player { name: "Zag", health: 100, speed: 5.5 };
    print(p.health);

    mut q = p;        // full value copy
    q.health = 50;    // p.health is unchanged
    print(p.health);

    let ptr = &p;
    unsafe {
        print((*ptr).health);   // field access through a pointer needs (*p)
    }
    return 0;
}
```

- Struct literals must initialize every field exactly once, in any order.
- Field types must match exactly.
- Structs have value semantics: assignment and argument passing copy.
- A struct cannot contain itself by value; use a pointer.
- Nested structs and array fields are supported.

## Arrays

```zag
let numbers: [i32; 5] = [10, 20, 30, 40, 50];
let zeros: [i32; 5] = [0; 5];          // repeat literal
mut grid: [[i32; 2]; 2] = [[1, 2], [3, 4]];

print(numbers[0]);
grid[1][0] = 9;                        // mutation requires `mut`

let heap = alloc(i32, 16);             // *mut i32, 16 elements
unsafe {
    heap[0] = 7;                       // pointer indexing: no bounds check
}
free(heap);
```

- The index may be any integer type.
- Fixed-size array indexing is bounds-checked at runtime in safe *and*
  unsafe code. A violation prints
  `zag: array index out of bounds: index 7, length 3 (at file.zag:12)` and
  exits with status 1.
- Pointer indexing has no bounds check and requires `unsafe`.
- Arrays are values; a literal must match the declared length exactly.

## Strings

```zag
let s: str = "héllo";           // 6 bytes in UTF-8
let t: str = s + " world";      // allocates a new buffer
print(len(t));                  // 12
let part: str = t[0..6];        // slice, bounds-checked, no copy
print(part == "héllo");         // byte comparison
free(t);                        // release the concatenation
```

- `len(s)` is the byte length, not the character count. `len` on a fixed
  array `[T; N]` yields `N` as a compile-time constant.
- Slices `s[a..b]` require `a <= b <= len` (and `a >= 0` when signed);
  a violation traps with a clear message and exit status 1.
- A slice borrows the original buffer; it must not outlive it (not enforced).
- Concatenation allocates. The result is owned by the caller and must be
  freed with `free`, unless it is a literal or a slice.
- `s = s + x` is recognized as an owned append and grows the buffer in place.

## Type checking rules worth knowing

- Function argument and return types must match exactly after literal
  adaptation.
- `if`/`while` conditions must be `bool`.
- A `void` function cannot be used as an expression.
- Struct field access is checked; unknown fields are compile errors.

## Sizes

`memory.size_of(T)` is a compile-time constant:

```zag
import memory;

fn main() -> i32 {
    print(memory.size_of(i32));   // 4
    print(memory.size_of(u8));    // 1
    print(memory.size_of(str));   // 16
    return 0;
}
```
