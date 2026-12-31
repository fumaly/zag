/* llvm_syms.h - the LLVM C API functions the Zag backend calls.
 *
 * One X-macro list, used twice: llvm_dyn.c resolves each name with dlsym,
 * and llvm_dyn.h declares a function pointer with the same signature (via
 * __typeof__ on the real prototype) plus a macro that redirects the call.
 * Regenerate from the compiler objects when a new API is used:
 *   nm -u build/CMakeFiles/zagcore.dir/compiler/llvm/backend.c.o \
 *     | awk '$2 ~ /^LLVM/ {print $2}' | sort -u
 */
#ifndef ZAG_LLVM_SYMS_H
#define ZAG_LLVM_SYMS_H

#define ZAG_LLVM_FUNCS(X) \
    X(LLVMABIAlignmentOfType) \
    X(LLVMABISizeOfType) \
    X(LLVMAddAttributeAtIndex) \
    X(LLVMAddFunction) \
    X(LLVMAddGlobal) \
    X(LLVMAppendBasicBlockInContext) \
    X(LLVMArrayType2) \
    X(LLVMBuildAShr) \
    X(LLVMBuildAdd) \
    X(LLVMBuildAlloca) \
    X(LLVMBuildAnd) \
    X(LLVMBuildBr) \
    X(LLVMBuildCall2) \
    X(LLVMBuildCondBr) \
    X(LLVMBuildExtractValue) \
    X(LLVMBuildFAdd) \
    X(LLVMBuildFCmp) \
    X(LLVMBuildFDiv) \
    X(LLVMBuildFMul) \
    X(LLVMBuildFNeg) \
    X(LLVMBuildFPExt) \
    X(LLVMBuildFPToSI) \
    X(LLVMBuildFPToUI) \
    X(LLVMBuildFPTrunc) \
    X(LLVMBuildFSub) \
    X(LLVMBuildGEP2) \
    X(LLVMBuildICmp) \
    X(LLVMBuildInsertValue) \
    X(LLVMBuildLShr) \
    X(LLVMBuildLoad2) \
    X(LLVMBuildMul) \
    X(LLVMBuildNeg) \
    X(LLVMBuildNot) \
    X(LLVMBuildOr) \
    X(LLVMBuildRet) \
    X(LLVMBuildRetVoid) \
    X(LLVMBuildSDiv) \
    X(LLVMBuildSExt) \
    X(LLVMBuildSIToFP) \
    X(LLVMBuildSRem) \
    X(LLVMBuildShl) \
    X(LLVMBuildStore) \
    X(LLVMBuildStructGEP2) \
    X(LLVMBuildSub) \
    X(LLVMBuildTrunc) \
    X(LLVMBuildUDiv) \
    X(LLVMBuildUIToFP) \
    X(LLVMBuildURem) \
    X(LLVMBuildUnreachable) \
    X(LLVMBuildXor) \
    X(LLVMBuildZExt) \
    X(LLVMConstGEP2) \
    X(LLVMConstInt) \
    X(LLVMConstReal) \
    X(LLVMConstStringInContext2) \
    X(LLVMConstStructInContext) \
    X(LLVMContextCreate) \
    X(LLVMContextDispose) \
    X(LLVMCreateBuilderInContext) \
    X(LLVMCreateEnumAttribute) \
    X(LLVMCreatePassBuilderOptions) \
    X(LLVMCreateTargetDataLayout) \
    X(LLVMCreateTargetMachine) \
    X(LLVMDisposeBuilder) \
    X(LLVMDisposeMessage) \
    X(LLVMDisposeModule) \
    X(LLVMDisposePassBuilderOptions) \
    X(LLVMDisposeTargetData) \
    X(LLVMDisposeTargetMachine) \
    X(LLVMDoubleTypeInContext) \
    X(LLVMFloatTypeInContext) \
    X(LLVMFunctionType) \
    X(LLVMGetDefaultTargetTriple) \
    X(LLVMGetEnumAttributeKindForName) \
    X(LLVMGetErrorMessage) \
    X(LLVMGetInsertBlock) \
    X(LLVMGetIntTypeWidth) \
    X(LLVMGetNamedFunction) \
    X(LLVMGetParam) \
    X(LLVMGetTargetFromTriple) \
    X(LLVMGetTypeKind) \
    X(LLVMGetUndef) \
    X(LLVMInitializeAArch64AsmPrinter) \
    X(LLVMInitializeAArch64Target) \
    X(LLVMInitializeAArch64TargetInfo) \
    X(LLVMInitializeAArch64TargetMC) \
    X(LLVMInitializeX86AsmPrinter) \
    X(LLVMInitializeX86Target) \
    X(LLVMInitializeX86TargetInfo) \
    X(LLVMInitializeX86TargetMC) \
    X(LLVMInt1TypeInContext) \
    X(LLVMInt64TypeInContext) \
    X(LLVMInt8TypeInContext) \
    X(LLVMIntTypeInContext) \
    X(LLVMModuleCreateWithNameInContext) \
    X(LLVMNormalizeTargetTriple) \
    X(LLVMPassBuilderOptionsSetVerifyEach) \
    X(LLVMPointerTypeInContext) \
    X(LLVMPositionBuilderAtEnd) \
    X(LLVMPrintModuleToString) \
    X(LLVMRunPasses) \
    X(LLVMSetGlobalConstant) \
    X(LLVMSetInitializer) \
    X(LLVMSetLinkage) \
    X(LLVMSetModuleDataLayout) \
    X(LLVMSetTarget) \
    X(LLVMSetUnnamedAddress) \
    X(LLVMStructCreateNamed) \
    X(LLVMStructSetBody) \
    X(LLVMStructTypeInContext) \
    X(LLVMTargetMachineEmitToFile) \
    X(LLVMTypeOf) \
    X(LLVMVerifyFunction) \
    X(LLVMVerifyModule) \
    X(LLVMVoidTypeInContext)

#endif /* ZAG_LLVM_SYMS_H */
