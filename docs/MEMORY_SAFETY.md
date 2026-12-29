# Memory Safety Checking — v0.0.2

Zag v0.0.2 adds a compile-time ownership and borrow analysis. It is a
foundation, not a complete Rust-style borrow checker. It is enabled for
`zag check`, `zag build`, and `zag run`. `zag check --no-ownership` disables it
for a check run; build and run always enable it.

There is still no mandatory garbage collector. Heap values are created with
`alloc` and released with `free` or `defer free`.

## What is tracked

Each local variable carries ownership state:

- `owns` — the variable holds a heap value it must release;
- `freed` — the value has been released;
- `moved` — ownership was transferred to another binding;
- `deferred_free` — a `defer free` is scheduled;
- `mut_borrowed` / `imm_borrowed` — a borrow was taken in the current
  statement.

An expression is considered owning when it is:

- `alloc(T, n)`;
- an identifier whose variable `owns`;
- a cast of an owning expression;
- a `str + str` concatenation.

Assignments transfer ownership from an owning identifier to the target and
clear the target's freed/moved/deferred state. A string append of the form
`s = s + x` is marked as an in-place append, which lets code generation reuse
the existing buffer (see [Runtime](#runtime)).

## Diagnostics

| Rule | Example | Severity |
| --- | --- | --- |
| Use after free | `free(p); let x = *p;` | error |
| Double free | `free(p); free(p);` | error |
| Free of moved value | `let q = p; free(p);` | error |
| Use after move | `let q = p; print(p);` | error |
| Return reference to local | `return &x;` where `x` is local | error |
| Conflicting mutable borrows | `take(&mut x, &mut x)` | error |
| Use while mutably borrowed | `take(&mut x, x)` | error |
| Leaked owned value | `let p = alloc(...);` with no free | warning |

Messages include a hint where a fix is obvious, for example "remove the earlier
free(), or use a new allocation".

## `unsafe`

`unsafe` is the explicit escape hatch, preserved from v0.0.1. Inside an
`unsafe` block the ownership checks are suppressed. This allows:

- raw pointer dereference after manual lifetime reasoning;
- freeing through aliases;
- interacting with external memory that the checker cannot model.

The escape hatch is local: leaving the block restores checking. It is not a
global switch, and it does not disable type checking.

## Scope of the analysis

The v0.0.2 analysis is intraprocedural and module-local:

- ownership does not flow through function parameters or return values;
- struct fields and array elements are not tracked individually;
- globals are not tracked;
- borrows live for the current statement, not a lexical region;
- reborrows and lifetime parameters are not modeled;
- conditional paths are not path-sensitive: a free in one branch is treated as
  a free on all paths after the branch for that variable.

These limits mean the checker can miss bugs. It does not silently accept a
program it can prove unsafe: when a rule matches, it reports an error. The
unsupported cases are documented here rather than presented as complete.

## Runtime

The ownership information also improves generated code. For `s = s + x` where
`s` is the same local string, the compiler emits `ownset` in ZIR and the LLVM
backend calls `zag_str_concat_owned`. That runtime function grows the existing
buffer with `realloc` instead of allocating and copying a new buffer each time,
making repeated appends amortized O(n).

Measured effect on `tests/benchmarks/strings.zag` (100,000 appends):

| Version | Time | Peak RSS |
| --- | --- | --- |
| v0.0.1 | 2,916.9 ms | 4,773 MB |
| v0.0.2 | 2.9 ms | 10 MB |
| C with `realloc` | 1.11 ms | 14 MB |

The C comparison now uses the same `realloc` growth strategy, so the numbers
describe equivalent work. The remaining ~2.6x gap is runtime-call and bounds
overhead, not asymptotic behavior.

## Migration from v0.0.1

Valid v0.0.1 programs that free a value once and do not use it afterward remain
valid. Programs that intentionally use memory after `free`, double free, or
alias a mutable borrow must either:

1. fix the ownership bug, or
2. wrap the operation in `unsafe { ... }` with a comment explaining why it is
   sound.

The compiler emits a targeted diagnostic in each case. `--no-ownership`
provides a temporary project-wide escape while migrating, but it also disables
the leak warning and the append optimization's ownership marking.

## Tests

`tests/incremental/incremental_test.py` covers:

- use after free, double free, use after move;
- return of a local reference;
- conflicting `&mut` borrows;
- leak warning;
- `unsafe` suppression;
- native string growth and output correctness.

The unit tests under `tests/unit/` cover the lexer, parser, semantic analyzer,
and code generator, including the new ownership fields.
