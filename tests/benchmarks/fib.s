	.file	"fib.c"
	.text
	.p2align 4
	.globl	fib
	.type	fib, @function
fib:
.LFB11:
	.cfi_startproc
	pushq	%r15
	.cfi_def_cfa_offset 16
	.cfi_offset 15, -16
	pushq	%r14
	.cfi_def_cfa_offset 24
	.cfi_offset 14, -24
	pushq	%r13
	.cfi_def_cfa_offset 32
	.cfi_offset 13, -32
	pushq	%r12
	.cfi_def_cfa_offset 40
	.cfi_offset 12, -40
	pushq	%rbp
	.cfi_def_cfa_offset 48
	.cfi_offset 6, -48
	pushq	%rbx
	.cfi_def_cfa_offset 56
	.cfi_offset 3, -56
	movl	%edi, %ebx
	subq	$104, %rsp
	.cfi_def_cfa_offset 160
	cmpl	$1, %edi
	jle	.L37
	leal	-1(%rdi), %ecx
	movl	%edi, %r14d
	xorl	%ebp, %ebp
	movl	%ecx, %edx
	movl	%ecx, %r13d
	andl	$-2, %edx
	subl	%edx, %r14d
	movl	%r14d, %ebx
	movl	%ebp, %r14d
	movl	%edi, %ebp
	cmpl	%ebp, %ebx
	je	.L47
.L3:
	subl	$2, %ebp
	movl	%ebx, 44(%rsp)
	xorl	%r12d, %r12d
	movl	%ebp, %eax
	andl	$-2, %eax
	subl	%eax, %ecx
	movl	%ebp, %eax
	movl	%r13d, %ebp
	movl	%ecx, 56(%rsp)
	movl	%eax, %r13d
.L9:
	leal	-1(%rbp), %edx
	movl	%edx, %eax
	cmpl	%ebp, 56(%rsp)
	je	.L48
	subl	$2, %ebp
	movl	%eax, %ecx
	xorl	%ebx, %ebx
	movl	%r12d, 48(%rsp)
	movl	%ebp, %edx
	movl	%r13d, %r12d
	movl	%ebx, %r15d
	movl	%r14d, %r13d
	andl	$-2, %edx
	movl	%ebp, %r14d
	subl	%edx, %ecx
	movl	%ecx, 60(%rsp)
.L13:
	leal	-1(%rax), %edx
	movl	%edx, %r8d
	cmpl	%eax, 60(%rsp)
	je	.L49
	subl	$2, %eax
	movl	%r8d, %ecx
	movl	%r15d, 52(%rsp)
	movl	%r14d, %ebp
	movl	%eax, %edx
	movl	%r12d, %r14d
	xorl	%ebx, %ebx
	movl	%eax, %esi
	andl	$-2, %edx
	movl	%r13d, %r12d
	subl	%edx, %ecx
	movl	%ecx, 64(%rsp)
.L17:
	leal	-1(%r8), %edi
	movl	%edi, %r10d
	cmpl	%r8d, 64(%rsp)
	je	.L50
	leal	-2(%r8), %edi
	movl	%r10d, %r15d
	xorl	%r13d, %r13d
	movl	%ebp, %edx
	movl	%edi, %ecx
	movl	%esi, %r11d
	movl	%r12d, %r9d
	movl	%ebx, %esi
	andl	$-2, %ecx
	movl	%r14d, %ebx
	movl	%r10d, %ebp
	movl	%r13d, %r14d
	subl	%ecx, %r15d
	movl	%edi, %ecx
.L21:
	leal	-1(%rbp), %r8d
	movl	%r8d, %eax
	cmpl	%r15d, %ebp
	je	.L51
	subl	$2, %ebp
	xorl	%r12d, %r12d
	movl	%r9d, %r10d
	movl	%esi, %r13d
	movl	%ebp, %edi
	andl	$-2, %edi
	subl	%edi, %r8d
	movl	%r8d, 24(%rsp)
.L25:
	movl	24(%rsp), %esi
	cmpl	%esi, %eax
	je	.L52
	leal	-2(%rax), %edi
	leal	-3(%rax), %esi
	subl	$5, %eax
	movl	%edx, 12(%rsp)
	movl	%edi, %r8d
	movl	%esi, %r9d
	movl	%ecx, 16(%rsp)
	andl	$-2, %r8d
	subl	%r8d, %r9d
	movl	%esi, %r8d
	andl	$-2, %r8d
	movl	%r9d, 28(%rsp)
	movl	%ebp, %r9d
	movl	%ebx, %ebp
	subl	%r8d, %eax
	leal	1(%rsi), %r8d
	movl	%eax, 20(%rsp)
	xorl	%eax, %eax
	movl	%eax, %ebx
	cmpl	%esi, 28(%rsp)
	je	.L53
.L34:
	movl	%esi, 36(%rsp)
	movl	%esi, %edx
	xorl	%ecx, %ecx
	movl	%r10d, 32(%rsp)
	movl	%edi, %r10d
	movl	%ebp, 40(%rsp)
	movl	%ebx, %ebp
.L26:
	movl	%edx, %esi
	cmpl	$1, %edx
	je	.L44
	xorl	%ebx, %ebx
.L30:
	leal	-1(%rsi), %edi
	movl	%r10d, 92(%rsp)
	movl	%r9d, 88(%rsp)
	movl	%r11d, 84(%rsp)
	movl	%edx, 80(%rsp)
	movl	%ecx, 76(%rsp)
	movl	%r8d, 72(%rsp)
	movl	%esi, 68(%rsp)
	call	fib
	movl	68(%rsp), %esi
	movl	72(%rsp), %r8d
	addl	%eax, %ebx
	movl	76(%rsp), %ecx
	movl	80(%rsp), %edx
	subl	$2, %esi
	movl	84(%rsp), %r11d
	movl	88(%rsp), %r9d
	cmpl	$1, %esi
	movl	92(%rsp), %r10d
	jg	.L30
	leal	-3(%r8), %edi
	subl	$2, %edx
	subl	$2, %r8d
	andl	$-2, %edi
	movl	%edx, %eax
	subl	%edi, %eax
	addl	%ebx, %eax
	addl	%eax, %ecx
	cmpl	$1, %r8d
	jne	.L26
	.p2align 4
	.p2align 3
.L44:
	movl	36(%rsp), %esi
	movl	%ebp, %ebx
	leal	1(%rcx), %edx
	movl	%r10d, %edi
	addl	%edx, %ebx
	movl	40(%rsp), %ebp
	movl	32(%rsp), %r10d
	leal	-2(%rsi), %edx
	cmpl	%edx, 20(%rsp)
	je	.L28
	movl	%edx, %esi
	leal	1(%rsi), %r8d
	cmpl	%esi, 28(%rsp)
	jne	.L34
.L53:
	movl	%ebx, %eax
	movl	12(%rsp), %edx
	movl	16(%rsp), %ecx
	movl	%ebp, %ebx
	leal	(%r8,%rax), %esi
	movl	%r9d, %ebp
.L27:
	movl	%edi, %eax
	addl	%esi, %r12d
	cmpl	$1, %edi
	jne	.L25
	movl	%r10d, %r9d
	movl	%r13d, %esi
	addl	$1, %r12d
	jmp	.L23
	.p2align 4,,10
	.p2align 3
.L52:
	movl	%r10d, %r9d
	movl	%r13d, %esi
	leal	-1(%rax,%r12), %r12d
.L23:
	addl	%r12d, %r14d
	cmpl	$1, %ebp
	jne	.L21
	movl	%r14d, %r13d
	movl	%ecx, %edi
	movl	%ebx, %r14d
	movl	%r9d, %r12d
	movl	%esi, %ebx
	movl	%edx, %ebp
	leal	1(%r13), %ecx
	movl	%r11d, %esi
.L19:
	movl	%edi, %r8d
	addl	%ecx, %ebx
	cmpl	$1, %edi
	jne	.L17
	movl	%r12d, %r13d
	movl	52(%rsp), %r15d
	movl	%r14d, %r12d
	movl	%esi, %eax
	movl	%ebp, %r14d
	leal	1(%rbx), %edx
	jmp	.L15
	.p2align 4,,10
	.p2align 3
.L51:
	movl	%r14d, %r13d
	movl	%ecx, %edi
	movl	%ebx, %r14d
	movl	%r9d, %r12d
	movl	%esi, %ebx
	movl	%edx, %ebp
	leal	(%r8,%r13), %ecx
	movl	%r11d, %esi
	jmp	.L19
.L50:
	movl	52(%rsp), %r15d
	movl	%r12d, %r13d
	movl	%esi, %eax
	movl	%r14d, %r12d
	leal	(%rdi,%rbx), %edx
	movl	%ebp, %r14d
.L15:
	addl	%edx, %r15d
	cmpl	$1, %eax
	jne	.L13
	movl	%r14d, %ebp
	leal	1(%r15), %eax
	movl	%r13d, %r14d
	movl	%r12d, %r13d
	movl	48(%rsp), %r12d
	jmp	.L11
	.p2align 4,,10
	.p2align 3
.L49:
	movl	%r14d, %ebp
	movl	%r13d, %r14d
	leal	(%rdx,%r15), %eax
	movl	%r12d, %r13d
	movl	48(%rsp), %r12d
.L11:
	addl	%eax, %r12d
	cmpl	$1, %ebp
	jne	.L9
	leal	1(%r12), %eax
	movl	%r13d, %ebp
	movl	44(%rsp), %ebx
	addl	%eax, %r14d
	cmpl	$1, %ebp
	jne	.L54
.L38:
	leal	1(%r14), %ebx
	jmp	.L37
	.p2align 4,,10
	.p2align 3
.L48:
	leal	(%rdx,%r12), %eax
	movl	%r13d, %ebp
	movl	44(%rsp), %ebx
	addl	%eax, %r14d
	cmpl	$1, %ebp
	je	.L38
.L54:
	leal	-1(%rbp), %ecx
	movl	%ecx, %r13d
	cmpl	%ebp, %ebx
	jne	.L3
.L47:
	leal	(%rcx,%r14), %ebx
.L37:
	addq	$104, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 56
	movl	%ebx, %eax
	popq	%rbx
	.cfi_def_cfa_offset 48
	popq	%rbp
	.cfi_def_cfa_offset 40
	popq	%r12
	.cfi_def_cfa_offset 32
	popq	%r13
	.cfi_def_cfa_offset 24
	popq	%r14
	.cfi_def_cfa_offset 16
	popq	%r15
	.cfi_def_cfa_offset 8
	ret
.L28:
	.cfi_restore_state
	movl	%ebx, %eax
	movl	12(%rsp), %edx
	movl	%ebp, %ebx
	movl	16(%rsp), %ecx
	movl	%r9d, %ebp
	addl	%eax, %esi
	jmp	.L27
	.cfi_endproc
.LFE11:
	.size	fib, .-fib
	.section	.rodata.str1.1,"aMS",@progbits,1
.LC0:
	.string	"%d\n"
	.section	.text.startup,"ax",@progbits
	.p2align 4
	.globl	main
	.type	main, @function
main:
.LFB12:
	.cfi_startproc
	subq	$8, %rsp
	.cfi_def_cfa_offset 16
	movl	$32, %edi
	call	fib
	leaq	.LC0(%rip), %rdi
	movl	%eax, %esi
	xorl	%eax, %eax
	call	printf@PLT
	xorl	%eax, %eax
	addq	$8, %rsp
	.cfi_def_cfa_offset 8
	ret
	.cfi_endproc
.LFE12:
	.size	main, .-main
	.ident	"GCC: (Debian 14.2.0-19) 14.2.0"
	.section	.note.GNU-stack,"",@progbits
