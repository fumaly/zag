# Memory model and memory checking

Zag uses explicit memory management: stack by default, heap on request, and
`defer` for cleanup. There is no garbage collector and no reference counting.
This page states exactly what the compiler checks and what it does not.

## Stack

Locals, fixed-size arrays, structs and temporaries live in stack slots and
die when their scope exits. Aggregate assignment copies the value.

```zag
fn f() -> i32 {
    let a: [i32; 4] = [1, 2, 3, 4];    // 16 bytes on the stack
    let p = Point { x: 1.0, y: 2.0 };
    return a[3];
}   // a and p are gone
```

## Heap

```zag
let buffer = alloc(u8, 1024);   // *mut u8, 1024 bytes
let boxed = alloc(i32, 4);      // *mut i32, 16 bytes
free(buffer);
free(boxed);
```

- `alloc(T, n)` allocates `n * sizeof(T)` bytes aligned to `alignof(T)` and
  returns `*mut T`.
- `free(p)` releases a pointer obtained from `alloc`, `memory.alloc_bytes`,
  `memory.realloc`, or a `str` produced by concatenation.
- `memory.realloc(p, n)` resizes an allocation and returns the new pointer.
- Allocation failure is fail-fast: the runtime prints
  `zag: out of memory: allocation of N bytes failed` to stderr and exits with
  status 70. Allocation never returns a null pointer to the program.

The allocator boundary is deliberately small (`runtime/memory`):

```
zag_alloc(size, align) -> *mut u8     system malloc
zag_realloc(p, size)   -> *mut u8     system realloc
zag_free(p)                           system free
```

## Ownership rules

What the programmer is responsible for:

- The caller of `alloc` owns the allocation and frees it.
- `defer free(p)` next to the allocation covers every exit path from the
  scope.
- `str + str` allocates a fresh buffer owned by the caller.
- String literals and slices must not be freed.
- Copies of structs and arrays duplicate the value; only memory obtained
  from `alloc`/`realloc` needs to be freed.

## What the compiler checks

An intraprocedural analysis runs on every check, build and run. It tracks a
state per local: owns, freed, moved, deferred-free, borrowed.

| Rule | Example | Severity |
| --- | --- | --- |
| Use after free | `free(p); let x = *p;` | error |
| Double free | `free(p); free(p);` | error |
| Free of a moved value | `let q = p; free(p);` | error |
| Use after move | `let q = p; print(p);` | error |
| Return a reference to a local | `return &x;` | error |
| Conflicting mutable borrows | `take(&mut x, &mut x)` | error |
| Use while mutably borrowed | `take(&mut x, x)` | error |
| Leaked owned value | `let p = alloc(u8, 8);` never freed | warning |

An expression counts as owning when it is `alloc(T, n)`, an identifier bound
to an owned value, a cast of an owning expression, or a string concatenation.
Assignments move ownership and clear the target's freed/moved state.

`zag check --no-ownership` disables the analysis for a check run; `zag build`
and `zag run` always enable it.

## Limits of the analysis

The analysis is intraprocedural and module-local:

- ownership does not flow through parameters or return values;
- struct fields and array elements are not tracked individually;
- globals are not tracked;
- a borrow lasts for one statement, not a lexical region;
- reborrows and lifetime parameters are not modeled;
- branches are not path-sensitive: a free in one branch is treated as a free
  on all following paths.

These gaps mean the checker can miss bugs. It does not claim Rust-equivalent
memory safety. It never silently accepts a program that matches one of the
rules above: those are reported as errors.

## `unsafe`

`unsafe { ... }` suppresses the ownership rules and unlocks pointer
dereference and pointer indexing. It does not disable type checking, and it
is scoped: checking resumes after the block.

```zag
unsafe {
    *ptr = 5;
    print(*ptr);
    p[3] = 1;
}
```

## defer and traps

Deferred statements are compiled onto every exit path (fallthrough, `return`,
`break`, `continue`). There is no unwinding: when the process dies (an
out-of-bounds access or a failed allocation calls `exit`, a division by zero
raises `SIGFPE`), defers do not run.

## Runtime behaviour behind the generated code

- `s = s + x` where `s` is the same local string emits `ownset` in ZIR, and
  the LLVM backend calls `zag_str_concat_owned`, which grows the buffer with
  `realloc`. Repeated appends are amortized O(n).
- An ordinary `str + str` calls `zag_str_concat`, which allocates and copies.
- Bounds checks compare a zero-extended index against the static length and
  branch to `zag_bounds_fail` (which prints and exits) on failure. The
  optimizer removes checks only when it can prove the index in range.

## Not provided

- No garbage collection, refcounting, borrow checker, lifetime parameters,
  aliasing analysis or null analysis.
- Use-after-free and dangling pointers remain possible and are not detected in
  every case.
- Freeing a borrowed string is possible and not detected.
- No sanitizer integration for generated Zag code (the compiler itself is
  built and tested under ASan/UBSan in CI).
