# Getting Started with Zag

## 1. Install prerequisites

You need an LLVM with C API headers (14–19 work; 19 is what the reference
build used), CMake ≥ 3.16, and a C compiler toolchain.

Debian/Ubuntu:

```sh
sudo apt install llvm-19-dev cmake build-essential
```

Fedora:

```sh
sudo dnf install llvm-devel cmake gcc-c++
```

macOS:

```sh
brew install llvm cmake
export PATH=$(brew --prefix llvm)/bin:$PATH
```

Windows: install LLVM (releases.llvm.org or `choco install llvm`), CMake, and
MSYS2/MSVC build tools.

> If your system has the LLVM shared library but not the development headers,
> Zag's build falls back to the vendored 19.1 headers in
> `third_party/llvm-c-19/include` automatically (used for the reference
> build; see README for details).

## 2. Build Zag

```sh
git clone <repository-url>
cd zag
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

You now have `build/zag`. It locates its runtime (`runtime/`) and standard
library (`std/`) relative to itself, so it works straight from the build tree.

Check it:

```sh
./build/zag version
# Zag v0.0.2 (LLVM 19.1.1)
```

## 3. First program

Create `hello.zag`:

```zag
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
```

Compile and run:

```sh
./build/zag run hello.zag
# Hello, World!

./build/zag build hello.zag        # produces ./hello
./hello
```

## 4. A slightly bigger program

```zag
struct Counter {
    name: str,
    hits: i32
}

fn bump(c: *mut Counter) -> void {
    unsafe {
        (*c).hits = (*c).hits + 1;
    }
}

fn main() -> i32 {
    let c = Counter { name: "visits", hits: 0 };
    print(c.hits);
    let p = &mut c;
    bump(p);
    print(c.hits);

    mut total: i32 = 0;
    for i in 1..11 {
        total += i;
    }
    print(total);          // 55

    let buf = alloc(u8, 512);
    defer free(buf);
    print(len("heap works"));
    return 0;
}
```

Try the developer commands on it:

```sh
./build/zag check first.zag      # incremental type-check
./build/zag check --stats first.zag   # show cache statistics
./build/zag check --clear-cache first.zag
./build/zag emit-ir first.zag    # see the LLVM IR
./build/zag emit-zir first.zag   # see Zag's own IR
./build/zag fmt first.zag         # canonical formatting
./build/zag build --release first.zag
```

## 5. Start a project

```sh
./build/zag init my_app
cd my_app
../build/zag run main.zag
```

## 6. Where to go next

- `docs/LANGUAGE_SPEC.md` — everything the language does, precisely
- `examples/` — 8 programs covering every feature area
- `docs/MEMORY_MODEL.md` — stack/heap/defer/unsafe rules
- `docs/MEMORY_SAFETY.md` — v0.0.2 ownership and borrow diagnostics
- `docs/INCREMENTAL.md` — how `zag check` reuses cached work
- `docs/BENCHMARKS.md` — measured performance
