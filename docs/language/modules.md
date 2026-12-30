# Modules and imports

```zag
import math;
import util;

fn main() -> i32 {
    print(math.sqrt(2.0));
    print(util.double(21));
    return 0;
}
```

## Resolution order

`import name;` loads the first file that exists, in this order:

1. a module already loaded in this compilation (no-op);
2. the standard library: `<std>/name/name.zag`, where `<std>` is `../std`
   relative to the compiler executable, or `ZAG_STD_DIR` when set;
3. a sibling source file: `<directory of the importing file>/name.zag`.

File names map directly to module names: `import util;` loads `util.zag`.

## Using a module

- Functions are called as `module.function(...)`.
- Structs are constructed as `module.Struct { field: value }` and named in
  types as `module.Struct`.
- Declarations inside a module are also registered under qualified names
  (`util.double`), so two modules may define the same function name.
- Duplicate imports are no-ops.
- A module file may be imported by many files; it is parsed once.

## Circular imports

A cycle is tolerated and reported as a warning, not an error: every module
registers its declarations before any function body is analyzed, so mutual
recursion across a cycle resolves correctly.

## Builtins

Available without an import: `print`, `len`, `alloc`, `free`.

## Extern declarations

`extern fn name(params) -> T;` declares a function implemented by the C
runtime. It is only allowed in standard-library modules; a user file that
declares one gets an error.

## Example: a small two-file project

`main.zag`:

```zag
import util;

fn main() -> i32 {
    let total = util.sum_to(10);
    print(total);
    print(util.twice("ab"));
    return 0;
}
```

`util.zag`:

```zag
fn sum_to(n: i32) -> i32 {
    mut total: i32 = 0;
    for i in 1..n + 1 {
        total += i;
    }
    return total;
}

fn twice(s: str) -> str {
    return s + s;
}
```

Both files stay in the same directory. `zag run main.zag` prints `55` and
`abab`. The `str` returned by `twice` is allocated; the caller owns it and may
`free` it.
