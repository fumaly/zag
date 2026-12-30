# Cross-compilation

## Targets

| Short name | LLVM triple | Arch | OS |
| --- | --- | --- | --- |
| `x86_64-linux` | `x86_64-unknown-linux-gnu` | x86-64 | Linux |
| `aarch64-linux` | `aarch64-unknown-linux-gnu` | ARM64 | Linux |
| `x86_64-windows` | `x86_64-pc-windows-msvc` | x86-64 | Windows |
| `aarch64-windows` | `aarch64-pc-windows-msvc` | ARM64 | Windows |
| `x86_64-macos` | `x86_64-apple-macosx` | x86-64 | macOS |
| `aarch64-macos` | `aarch64-apple-macosx` | ARM64 | macOS |

A full LLVM triple is accepted as well (`--target x86_64-unknown-linux-gnu`).

## What works from any host

`zag build --target <t> file.zag --emit-obj` emits a real object file for the
target: the module gets the target triple and data layout, and
`LLVMTargetMachineEmitToFile` runs the target's backend. The X86 and AArch64
backends are initialized in every build of the compiler.

`platform.os()` and `platform.arch()` are compile-time constants taken from
the target triple, and `memory.size_of` uses the target's ABI.

## Producing a runnable executable

Linking additionally needs a linker and sysroot for the target:

- **Linux to Linux**: `clang -target <triple>` plus the target sysroot, or a
  GCC cross-toolchain, then `ZAG_CC=<cross-gcc>`.
- **To Windows**: `lld-link` or MSVC `link.exe` with the Windows SDK; set
  `ZAG_CC` to a driver such as `clang`.
- **To macOS**: Apple's `ld64` through `clang -target ...-apple-macosx` with
  the macOS SDK (only available on macOS).

Without a target-capable driver the build stops with:

```
zag: error: cross-linking target '<triple>' requires a toolchain that can target it.
  Install clang and set ZAG_CC=clang, or install the target's
  sysroot and linker, then set ZAG_CC accordingly.
```

Zag does not silently produce a broken binary.

## Verified status

- **Native x86-64 Linux**: the full pipeline is verified here — compile, link,
  run, unit and integration tests, benchmarks.
- **aarch64-linux cross-object emission**: verified (objects are produced;
  linking needs an ARM64 sysroot that is not present in the reference
  environment).
- **Windows and macOS**: the same LLVM target machinery is used, but the
  reference environment has neither toolchain. CI (`.github/workflows`)
  builds and tests natively on Ubuntu, Windows and macOS runners.

Runtime object caching (see [architecture](architecture.md)) is only used for
native links; cross links compile the runtime C sources with the driver you
provide.

## Native versus cross

A build is native when the triple equals the host: it links with the host C
driver and uses cached runtime objects. Any other triple is cross: object
emission works, and linking requires the matching toolchain.
