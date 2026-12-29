# Zag Memory Model — v0.0.2

Zag's memory management is **hybrid and explicit**: stack by default, heap
by request, cleanup by `defer`. There is **no garbage collector** and no
borrow checker. This document states exactly what is and is not guaranteed.

## Stack

Local variables, fixed-size arrays, structs, and temporaries live in stack
slots (LLVM allocas promoted to registers where optimization allows). They
die when their scope exits. Copies of aggregate values are by value.

```zag
fn f() -> i32 {
    let a: [i32; 4] = [1, 2, 3, 4];   // 16 bytes on the stack
    let p = Point { x: 1.0, y: 2.0 }; // value on the stack
    return a[3];
}   // a and p are gone
```

## Heap

```zag
let buffer = alloc(u8, 1024);   // *mut u8, 1 KiB, zero obligation to init
let boxed = alloc(i32, 4);      // *mut i32, 16 bytes (4 * sizeof(i32))
free(buffer);                   // explicit release
```

- `alloc(T, n)` allocates `n × sizeof(T)` bytes aligned to `alignof(T)` and
  returns `*mut T` — via the runtime's allocator (system `malloc`).
- `free(p)` releases a pointer or an owned `str` produced by concatenation.
- `memory.realloc(p, n)` grows/reuses a `*mut u8` allocation.
- **Allocation failure is fail-fast**: the runtime prints
  `zag: out of memory: allocation of N bytes failed` to stderr and exits with
  code 70. It does not return NULL to the program.

### Ownership rules (partially enforced in v0.0.2)

- The caller of `alloc` owns the allocation and is responsible for `free`.
- `defer free(x)` at the point of allocation is the recommended pattern and
  covers every exit path from the scope.
- `a + b` on strings allocates a fresh buffer owned by the caller; free it
  when done. **String literals and slices must not be freed** — they are
  static or borrowed.
- Copies of structs/arrays duplicate the *value*; only the bytes you
  explicitly allocated need freeing.

### Aliasing and lifetimes (documented, not enforced)

- Raw pointers can alias anything; the compiler performs no alias analysis.
- `str` slices (`s[a..b]`) borrow the parent buffer; they must not be used
  after the parent is freed, and must not be freed themselves.
- A pointer to a local (`&x`) must not escape the local's scope.
- v0.0.2 enforces a subset at compile time: use after free, double free, use
  after move, returned references to locals, and conflicting `&mut` borrows.
  Slice lifetimes, struct-field ownership, parameter ownership, and global
  state are still documented rules, not checked. `unsafe` is the explicit
  escape hatch. Zag does not claim Rust-equivalent memory safety.
  See [Memory safety checking](MEMORY_SAFETY.md).

## defer

`defer` schedules a statement to run at scope exit — normal fallthrough,
`return`, `break`, `continue` — with multiple defers running in reverse
declaration order (innermost scope first):

```zag
fn work() -> i32 {
    let b = alloc(u8, 64);
    defer free(b);
    if problem { return 1; }   // free(b) still runs
    return 0;
}
```

Deferred actions are compiled onto every exit path (there is no unwinding
mechanism, so an early `panic`/runtime trap bypasses them — a documented
caveat: traps abort the process; defers do not run on process exit via
trap).

## unsafe

```zag
unsafe {
    *ptr = 5;
    print(*ptr);
    p[3] = 1;
}
```

These operations are confined to `unsafe` blocks because they are the ones
the compiler cannot check: pointer dereferences and pointer indexing (no
bounds checks). Inside `unsafe`, the same type rules apply — unsafe does not
turn off checking, it only unlocks pointer operations. Allocating, freeing,
and taking addresses (`&`, `&mut`) are allowed outside `unsafe`.
`&mut` additionally requires a mutable lvalue at the source level.

## Array bounds

Fixed-size array indexing (`a[i]`) is bounds-checked at runtime in all code
(safe and unsafe): a violation prints

```
zag: array index out of bounds: index 7, length 3 (at file.zag:12)
```

and exits with code 1. It cannot silently corrupt memory. String slices
carry the same guarantee.

## What Zag does NOT provide (honest list)

- No garbage collection, no refcounting, no borrow checker, no lifetime
  parameters, no aliasing checks, no null-pointer analysis.
- Use-after-free and dangling pointers are possible and not detected.
- Freeing an immutable/borrowed string is possible and not detected.
- Defer does not run when a runtime trap kills the process.
- No `-- sanitizers` integration for Zag-generated code yet (the compiler
  itself is regularly run under ASan during development).

## Allocator interface

The runtime exposes the modular allocator boundary (`runtime/memory`):

```
zag_alloc(size, align)      -> *mut u8     system malloc (fail-fast)
zag_realloc(p, size)        -> *mut u8     system realloc
zag_free(p)                                system free
```

v0.0.2 ships one implementation (the system allocator). The interface is
deliberately small so a future release can add arena/pool allocators without
changing language semantics.
