---
name: zag
description: Write, understand, debug, compile and maintain programs in Zag, a statically typed, compiled systems language with C-like syntax, value types, explicit memory management via alloc/free/defer, raw pointers inside unsafe blocks, an intraprocedural ownership checker, and an incremental checker. Use when the task mentions Zag, .zag files, the zag compiler or CLI, or when translating C/Rust/Zig code into Zag.
license: MIT. See LICENSE at the repository root.
compatibility: Requires the zag compiler (built from source with CMake, LLVM 19, and a C11 compiler) and a POSIX shell. Generated programs need a C driver for linking.
metadata:
  language: zag
  compiler-version: "0.0.3"
  repository: https://github.com/compact-disk/zag
allowed-tools: Bash Read Write Edit Glob Grep
---

# Zag

Zag is a small, statically typed, ahead-of-time compiled systems language. The
compiler is C11 + LLVM 19, links a C runtime, and emits native executables. It
has no garbage collector, no generics, no closures and no traits. Ignore any
knowledge you have of other languages named similarly; the syntax below is the
whole language.

Treat this file as the entry point. Load references only when the task needs
them:

| File | Load it when |
| --- | --- |
| [references/language-reference.md](references/language-reference.md) | you need exact syntax, types, operator rules, semantics, or the list of things Zag does not have |
| [references/standard-library.md](references/standard-library.md) | you call `print`, `len`, `alloc`, `free`, or import `math`, `strings`, `io`, `memory`, `platform`, `core` |
| [references/compiler-usage.md](references/compiler-usage.md) | you run the compiler, read a diagnostic, use the incremental cache, or target another platform |
| [references/examples.md](references/examples.md) | you want a complete working program to adapt (verified against the compiler) |

## Ground rules

1. Never invent syntax, builtins, modules or keywords. If it is not in this
   skill, it is not in Zag. When a feature is missing, say so and use the
   documented alternative.
2. `print` writes a newline for numbers and `bool`, and no newline for `str`.
   Add `"\n"` yourself when printing strings in a loop or before other output.
3. Every program needs `fn main() -> i32` (or `-> void`), and it takes no
   parameters.
4. There are no implicit numeric conversions. Cast with `expr as T`.
5. Conditionals and loops take `bool` only.
6. Pointer dereference and pointer indexing require `unsafe`.
7. Free what you allocate; put `defer free(p)` next to the `alloc`.

## Workflow

### 1. Check the toolchain

```sh
command -v zag && zag version
```

`zag version` prints something like `Zag v0.0.3 (LLVM 19.1.1)`. If the binary
is missing, build it (see [references/compiler-usage.md](references/compiler-usage.md))
or stop and report that Zag is not installed. Do not guess the language from
the version number.

### 2. Inspect the project

```sh
ls -a
cat *.zag          # existing sources decide the style you should follow
ls .zag-cache 2>/dev/null   # present if this project has been checked before
```

A Zag project is a directory of `.zag` files. There is no manifest file, no
package manager and no build file: the root file named on the command line
pulls in modules with `import name;`, which resolves to `name.zag` next to the
importer (standard-library modules resolve first).

### 3. Write the source

Put `fn main()` in `main.zag`. Keep helper modules next to it, one file per
module, each file containing only `fn`, `struct` and `import` declarations.
Start from the template:

```zag
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
```

### 4. Compile and run

```sh
zag check main.zag      # type-check only; fast; uses the incremental cache
zag run main.zag        # compile, link, execute
zag build -O2 main.zag  # produce ./main
```

Use `zag check` while iterating: it reports the same diagnostics without code
generation and without linking. Use `zag build` or `zag run` before claiming
the program works.

### 5. Read diagnostics, fix, recompile

Diagnostics look like this:

```
main.zag:4:18: error: variable 'b' declared as i64, initializer has type i32
  hint: use an explicit cast if the conversion is intended
```

Format: `file:line:column: severity: message`, optionally followed by a
`  hint:` line. Fix the reported line, then rerun the same command. Warnings
(`warning:` severity) do not fail the build but should be fixed, especially
`owned value 'p' is never freed`.

If a diagnostic surprises you, check whether you used a feature Zag does not
have (generics, closures, `match`, string methods, `main(argc, argv)`), then
consult [references/language-reference.md](references/language-reference.md)
instead of guessing.

### 6. Test the result

- Run the program and compare stdout with what the task requires.
- Check the exit status: `zag run` forwards the program's exit code.
- Exercise edge cases explicitly: empty loops, index bounds, empty strings,
  and the failure paths your code is supposed to report.

## Common mistakes

| Symptom | Cause | Fix |
| --- | --- | --- |
| `unknown identifier 'x'` | use before declaration, or a typo | declare it first; names are case-sensitive |
| `declared as i64, initializer has type i32` | no implicit conversion | `as i64` |
| `operator '+' is not defined for str` | `"a" + 1` or mixed operands | only `str + str`; convert with `strings.concat` or print separately |
| `expected ';' after ...` | missing semicolon | statements end with `;`, blocks do not |
| `if` body never runs | `if` needs a `bool`; `if 1 { }` is a type error | compare: `if x != 0 { }` |
| `cannot index ...` / wrong element type | array literal length must match `[T; N]` | fix the length or the annotation |
| runtime `array index out of bounds` | index ≥ length (checked at runtime, not compile time) | bound the loop by `len`/`N` |
| `owned value 'p' is never freed` | allocation without `free` | `defer free(p)` |
| struct literal parse error in `if`/`while`/`for` | struct literals are disabled there (parentheses do not help) | bind it first: `let p = P { x: 1 }; if p.x > 0 { }` |
| link error mentioning a missing driver | `cc` not on `PATH` | install a C toolchain or set `ZAG_CC` |

## Task recipes

**Create a program**: `mkdir app && cd app`, write `main.zag`, `zag run
main.zag`, iterate until the output is correct.

**Add a module**: create `util.zag` with only `fn`/`struct` declarations, add
`import util;` to `main.zag`, call `util.function(...)` or build
`util.Struct { ... }`. Module and file names must match.

**Debug a wrong result**: add `print` calls (they take any primitive or `str`),
check integer types with explicit `as` casts, and remember that `/` on integers
truncates. `zag emit-ir file.zag` shows LLVM IR if you need to see the lowering.

**Optimize**: measure first (`/usr/bin/time`, or loop the workload N times),
then reduce allocations (reuse buffers, prefer fixed arrays and structs over
`alloc`), replace `s = s + x` inside a loop with the same form (it is
recognized as an in-place append), and build with `-O2`.

**Port code from C**: keep structs and fixed arrays; replace `malloc(n)` with
`alloc(u8, n)`; replace `printf` with `print`; add explicit casts for every
narrowing conversion; wrap pointer work in `unsafe`; drop `#include` and add
`import math;`/`import strings;` as needed.

## Honesty requirements

- If a program fails to compile, say so and show the diagnostic; never claim
  success you have not observed.
- If the task needs a feature Zag lacks, state the limitation and propose the
  closest working alternative.
- Do not present generated examples in this skill as tested unless you ran
  them in this session.
