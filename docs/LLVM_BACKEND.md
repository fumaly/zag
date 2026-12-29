# The LLVM Backend — v0.0.2

## Scope

The backend lowers ZIR to LLVM IR through the **LLVM C API** (headers from
`llvm-c/`), runs LLVM's verifier and optimization pipelines, and emits real
object files via the target machine. Nothing is faked: object files are
produced by `LLVMTargetMachineEmitToFile` and linked by the system C driver.

## LLVM integration specifics

| Concern | API used |
| ------- | -------- |
| Context/module | `LLVMContextCreate`, `LLVMModuleCreateWithNameInContext` |
| Types | `LLVMIntTypeInContext`, `LLVMFloat/DoubleTypeInContext`, `LLVMStructTypeInContext`, `LLVMStructCreateNamed` + `LLVMStructSetBody`, `LLVMArrayType2`, `LLVMPointerTypeInContext` (opaque pointers) |
| IR building | `LLVMCreateBuilderInContext`, `LLVMBuildAdd/Sub/Mul/SDiv/...`, `LLVMBuildICmp/FCmp`, `LLVMBuildCall2`, `LLVMBuildLoad2/Store/GEP2/StructGEP2`, `LLVMBuildExtractValue/InsertValue`, `LLVMBuildCondBr/Br/Ret/Unreachable` |
| Constants | `LLVMConstInt/ConstReal/ConstStringInContext2/ConstStructInContext/ConstGEP2` |
| Target | `LLVMInitializeX86*`, `LLVMInitializeAArch64*`, `LLVMGetTargetFromTriple`, `LLVMCreateTargetMachine`, `LLVMCreateTargetDataLayout`, `LLVMSetModuleDataLayout` |
| Verification | `LLVMVerifyFunction`, `LLVMVerifyModule` (return-status action, surfaced as Zag diagnostics) |
| Optimization | `LLVMRunPasses` (new pass manager, `default<O1/O2/O3>`), `LLVMPassBuilderOptions*` with verify-each |
| Emission | `LLVMTargetMachineEmitToFile` (LLVMObjectFile) |
| Layout queries | `LLVMABISizeOfType`, `LLVMABIAlignmentOfType` (for `alloc`/`size_of`) |

Two API facts that matter with LLVM 19 opaque pointers:

1. **`LLVMTypeOf(function)` returns a pointer type**, not a function type.
   Every call site therefore carries the function type explicitly; since
   function types are context-uniqued, re-deriving the type is free and exact.
2. Void calls must not be given an instruction name (`%x = call void ...` is
   invalid IR), so result-less calls are emitted unnamed.

## Lowering decisions

- `bool` is i8 in registers and memory; comparisons produce i1 and are
  zero-extended immediately; branches compare against zero.
- `str` is the struct `{ ptr, i64 }` (pointer + byte length). Literals are
  private unnamed-address globals, NUL-terminated in storage so the C runtime
  can print the bytes directly (the NUL is invisible to Zag — `len` is exact).
- Arithmetic emits no `nsw/nuw` flags: **integer overflow wraps** and is
  defined in Zag. Shifts mask the count to the bit width. Division by zero is
  a runtime trap (SIGFPE), rejected at compile time for literal divisors.
- Bounds checks: index zero/sign-extended to i64, compared unsigned against
  the static length (plus a signed check when the index type is signed);
  failure branches to a block calling `zag_bounds_fail(file, line, len, idx)`
  followed by `unreachable`.
- String slicing lowers to extract-GEP-extract plus equivalent checks calling
  `zag_slice_fail`.
- String concatenation calls `zag_str_concat`. When ZIR marks a local as the
  owner of the left operand (`ownset @s = 1`, emitted for `s = s + x`), the
  backend calls `zag_str_concat_owned` instead, which reuses and grows the
  existing buffer with `realloc`. The old storage is not freed twice; the
  result replaces the local and ownership stays with it.
- Two-phase functions: every function is declared before any body is lowered,
  so forward and mutually recursive calls resolve to real values.
- `alloc(T, n)` computes `n × ABISize(T)` with `ABIAlign(T)` at runtime from
  the target data layout; the runtime handles alignment > 16 via the size
  argument.
- `platform.os()/arch()` are compile-time constants derived from the target
  triple, so cross-compiled programs report the target, not the host.
- Struct literals become chains of `insertvalue` from `undef`; rvalue
  aggregates that need an address are spilled to hidden locals first.
- `defer` copies the deferred statements onto every exit path during ZIR
  lowering, so no unwinder exists.

## Verification and optimization

- Each function is verified after lowering; the module is verified again
  before emission; failures are Zag diagnostics (with an env-gated IR dump,
  `ZAG_DEBUG_DUMP_IR=1`, used for development).
- `-O0` runs no passes; `-O1/-O2/-O3` run `default<O1..O3>` with
  verify-each. The unit test `tests/unit/test_codegen.c` proves the pipeline
  changes the IR (allocas promoted and constants folded at -O2).

## Object emission and linking

- Objects are emitted for the triple in use (`--target` or the host default),
  with the target machine's data layout applied to the module.
- Linking uses the system C driver with the runtime C sources; the exact
  command is printed in the diagnostic if the link fails. Cross builds need
  a target-capable driver and fail with an actionable error otherwise.
- The compiler binary itself links against the system `libLLVM` (here
  `libLLVM.so.19.1`, i.e. LLVM 19.1.1).
