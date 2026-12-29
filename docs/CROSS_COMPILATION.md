# Cross Compilation — v0.0.2

## Supported targets

| Short target      | LLVM triple                  | Arch    | OS      |
| ----------------- | ---------------------------- | ------- | ------- |
| `x86_64-linux`    | `x86_64-unknown-linux-gnu`   | x86-64 | Linux   |
| `aarch64-linux`   | `aarch64-unknown-linux-gnu`  | ARM64   | Linux   |
| `x86_64-windows`  | `x86_64-pc-windows-msvc`      | x86-64 | Windows |
| `aarch64-windows` | `aarch64-pc-windows-msvc`     | ARM64   | Windows |
| `x86_64-macos`    | `x86_64-apple-macosx`         | x86-64 | macOS   |
| `aarch64-macos`   | `aarch64-apple-macosx`        | ARM64   | macOS   |

A full LLVM triple is also accepted directly (`--target
x86_64-unknown-linux-gnu`).

## What works from any host

`zag build --target <t> file.zag` performs genuine cross-compilation through
LLVM: the module is created with the target triple, the target machine's
data layout is applied, and `LLVMTargetMachineEmitToFile` emits a real
object for that target (use `--emit-obj`). X86 and AArch64 backends are both
initialized in the compiler, and the linked LLVM carries all targets.

`platform.os()` / `platform.arch()` reflect the cross target.

## What needs a toolchain

Producing a runnable executable additionally requires a linker and sysroot
for the target:

- **Linux→Linux cross**: `clang -target <triple>` plus the target glibc
  sysroot, or a GCC cross-toolchain; then `ZAG_CC=<cross-gcc> zag build
  --target aarch64-linux ...`
- **→Windows**: `lld-link` or MSVC `link.exe` with the Windows SDK (Zag's
  driver invokes `cc`; set `ZAG_CC` to a Windows-capable driver such as
  `clang`).
- **→macOS**: Apple's `ld64`/`clang -target ...-apple-macosx` with the macOS
  SDK (only available under macOS).

Without a target-capable driver the build stops with:

```
zag: error: cross-linking target '<triple>' requires a toolchain that can target it.
  Install clang and set ZAG_CC=clang, or install the target's
  sysroot and linker, then set ZAG_CC accordingly.
```

`zag` refuses to guess or silently produce broken binaries.

## Verified status on the reference machine

- **Native x86-64 Linux**: full pipeline verified — compile, link, run,
  tests, benchmarks (this is where the numbers in `docs/BENCHMARKS.md` come
  from).
- **aarch64-linux cross-object emission**: verified — objects with an
  aarch64 triple are emitted successfully; linking requires an ARM64
  sysroot not present in this environment.
- **Windows/macOS**: object emission uses the same LLVM target machinery,
  but this environment has neither toolchain; treated as *not tested*, not
  "known broken". CI (`.github/workflows/ci.yml`) builds and tests on
  Ubuntu, Windows, and macOS runners to cover these natively.

## Native vs cross: the distinction this compiler makes

Native build = triple equals the host: `zag build file.zag` (no `--target`),
links with the host C driver. Cross build = any other triple: object
emission works, linking requires the target toolchain, and the runtime C
sources are compiled by the same target-capable driver at link time.

This distinction is deliberate and stated plainly: v0.0.2 does **not**
claim all six targets build runnable binaries on every host without the
corresponding toolchains.
