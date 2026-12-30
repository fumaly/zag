# Zag agent skill

An [Agent Skills](https://agentskills.io/specification) package that teaches
coding agents to write, compile, debug and test Zag programs. Point an agent
at [`SKILL.md`](SKILL.md); it loads the reference files only when a task needs
them, and everything it reads describes the compiler in this repository
(Zag v0.0.3). It is provider-neutral: plain Markdown, relative links, no
vendor-specific frontmatter.

```
skills/zag/
  SKILL.md                     workflow, ground rules, diagnostic table
  references/language-reference.md   complete syntax and semantics
  references/standard-library.md     builtins and std modules
  references/compiler-usage.md       CLI, diagnostics, cache, cross builds
  references/examples.md             twelve verified programs with output
  examples/<name>/                   the programs, plus expected.txt
  validate.py                  checks the skill against a real compiler
```

## Validating

```sh
python3 skills/zag/validate.py --zag build/zag
```

It is also a ctest target (`zag_skill`), so `ctest --test-dir build` covers it.
The checks:

| Group | What is verified |
| --- | --- |
| Frontmatter | `name` is `zag` and matches the directory, `description` ≤ 1024 characters and mentions writing/debugging/compiling Zag, `compatibility` ≤ 500, body under 500 lines |
| References | every link in `SKILL.md` resolves, every file in `references/` is linked, no nesting deeper than one level |
| Examples | each `examples/*/` compiles with `zag build`, runs, and its stdout equals `expected.txt`; `examples/diagnostics` must be *rejected* with the documented message |
| Code blocks | every ```` ```zag ```` block in `SKILL.md` and `references/` either matches an example source verbatim or compiles (declarations at file scope, statements wrapped in a function) |
| Facts | 14 constructs the skill documents as valid compile; 11 constructs it documents as invalid are rejected |

Current result: 117 checks, 0 failures, against
`Zag v0.0.3 (LLVM 19.1.1)`.

## What was tested, and how

The examples and the task runs below were written from `SKILL.md` and the
reference files only, then compiled with the v0.0.3 compiler. No compiler
source was consulted for syntax while writing them, so a failure here is a
documentation failure.

| Task | Source of requirements | Result |
| --- | --- | --- |
| Hello world | `SKILL.md` template | compiled and printed `Hello, World!` first try |
| FizzBuzz 1..15 | workflow steps | first try, output correct |
| Variables, functions, loops, arrays, structs, strings | `references/examples.md` | first try |
| Two-file project with a struct in another module | `references/language-reference.md` modules section + examples | first try |
| Account program: `struct` + `mut` copies + early return, three calls across a module | language reference | first try; output `insufficient funds for` / `ada` / `120` |
| Reverse a string without library support | slicing + concatenation rules | first try; needed the documented `mut i: usize = len(s)` and decrement-before-index pattern |
| Debug a program with three seeded errors (wrong return type, pointer indexing without `unsafe`, use after free) | diagnostic table | all three reported with the documented messages, fixed, then printed `6` and `11` |
| Reject unsupported syntax (generics, `match`, closures, `main(argc, argv)`) | "Not in the language" list | compiler rejected each one, as the skill says |

Two documentation bugs were found and fixed during this work:

- The reference claimed `len` works on fixed arrays. It did not. The compiler
  now supports it (`tests/integration/len_array.zag`).
- The reference claimed parenthesizing a struct literal makes it legal in an
  `if` condition. It does not. The reference now says to bind the value first.

One compiler bug surfaced while writing the examples: a function whose
`if`/`else if`/`else` chain returned on every branch produced invalid LLVM IR
and failed with `the program is malformed`. Fixed in `compiler/llvm/backend.c`,
regression test `tests/integration/else_if_return.zag`.

## What remains unverified

- Only one agent (this repository's) has exercised the skill. Cross-vendor
  compatibility is by construction (plain Markdown, no provider-specific
  fields), not by measurement.
- The fact checks and examples run on x86-64 Linux with LLVM 19.1.1 only.
  `platform.arch()`/`os()` values and `memory.size_of` on other targets are
  documented from the compiler's target table, not tested here.
- The skill cannot validate output formatting of floats in every edge case
  (for example how `print` renders very large exponents); the documented
  examples cover ordinary values only.
