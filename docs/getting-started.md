# Getting started

## Requirements

- A C11 compiler (`cc`, `gcc` or `clang`) and CMake 3.20+.
- LLVM 19 development files: `libLLVM.so.19.1` and the C API headers
  (`llvm-c/*.h`). On Debian/Ubuntu `apt install llvm-19-dev`; on Fedora
  `dnf install llvm19-devel`.
- `cc` on `PATH` for linking Zag programs (the driver links native code).

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

This produces `build/zag`. If CMake cannot find LLVM, pass
`-DLLVM_DIR=/path/to/llvm/lib/cmake/llvm` or `-DZAG_LLVM_ROOT=/usr/lib/llvm-19`.

Optional: install it, and put the standard library next to the binary.

```sh
cmake --install build --prefix ~/.local    # installs bin/zag and std/
```

`zag` finds the standard library at `../std` relative to the executable, or at
`$ZAG_STD_DIR`. A build-tree binary therefore uses the repository's `std/`
directory.

## First program

```sh
mkdir hello && cd hello
cat > hello.zag <<'ZAG'
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
ZAG
zag run hello.zag
```

```
Hello, World!
```

`zag run` compiles to a temporary directory, links the runtime and executes
the program.

## A project with modules

```sh
zag init myapp      # creates myapp/ with main.zag
cd myapp
```

`main.zag`:

```zag
import util;

fn main() -> i32 {
    let n = util.sum_to(10);
    print(n);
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
```

```sh
zag build main.zag -O2        # writes ./main
./main                        # 55
zag check main.zag            # type-check only, uses the incremental cache
```

## Learn the language

- [syntax](language/syntax.md) — statements, operators, control flow, defer
- [types](language/types.md) — primitives, structs, arrays, strings, casts
- [memory](language/memory.md) — allocation, defer, ownership checks, unsafe
- [modules](language/modules.md) — imports and project layout
- [standard library](standard-library.md) — `math`, `strings`, `io`, …

## Next steps

- [CLI reference](cli.md) for every command and flag.
- [Benchmarks](benchmarks.md) if you want to measure the compiler.
- [Contributing](https://github.com/compact-disk/zag/blob/main/CONTRIBUTING.md)
  for the code layout and test commands.
