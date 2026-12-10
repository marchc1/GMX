#pragma once

// GCC (-fipa-ra) lets a caller keep values in caller-saved registers across a call to a function in the same binary
// when it knows that function leaves them alone. A hook in its place has to leave them alone too.
//
// GMX_VPHYSICS_PRESERVING_FLOAT_THUNK(thunk, hook) defines `thunk`, an x86-64 SysV function that calls `hook` with
// its own arguments and gives back every register but the xmm0 result as it found it. Declare both extern "C";
// `hook` should be [[gnu::used]] and hidden. Linux only

#if !defined(_WIN32)
#define GMX_VPHYSICS_PRESERVING_FLOAT_THUNK(thunk, hook) \
	asm(".text\n" \
		".p2align 4\n" \
		".type " #thunk ", @function\n" \
		#thunk ":\n" \
		"\tpush %rax\n\tpush %rcx\n\tpush %rdx\n\tpush %rsi\n\tpush %rdi\n" \
		"\tpush %r8\n\tpush %r9\n\tpush %r10\n\tpush %r11\n" \
		"\tsub $240, %rsp\n" \
		"\tmovdqu %xmm1, 0(%rsp)\n\tmovdqu %xmm2, 16(%rsp)\n\tmovdqu %xmm3, 32(%rsp)\n\tmovdqu %xmm4, 48(%rsp)\n" \
		"\tmovdqu %xmm5, 64(%rsp)\n\tmovdqu %xmm6, 80(%rsp)\n\tmovdqu %xmm7, 96(%rsp)\n\tmovdqu %xmm8, 112(%rsp)\n" \
		"\tmovdqu %xmm9, 128(%rsp)\n\tmovdqu %xmm10, 144(%rsp)\n\tmovdqu %xmm11, 160(%rsp)\n\tmovdqu %xmm12, 176(%rsp)\n" \
		"\tmovdqu %xmm13, 192(%rsp)\n\tmovdqu %xmm14, 208(%rsp)\n\tmovdqu %xmm15, 224(%rsp)\n" \
		"\tcall " #hook "@PLT\n" \
		"\tmovdqu 0(%rsp), %xmm1\n\tmovdqu 16(%rsp), %xmm2\n\tmovdqu 32(%rsp), %xmm3\n\tmovdqu 48(%rsp), %xmm4\n" \
		"\tmovdqu 64(%rsp), %xmm5\n\tmovdqu 80(%rsp), %xmm6\n\tmovdqu 96(%rsp), %xmm7\n\tmovdqu 112(%rsp), %xmm8\n" \
		"\tmovdqu 128(%rsp), %xmm9\n\tmovdqu 144(%rsp), %xmm10\n\tmovdqu 160(%rsp), %xmm11\n\tmovdqu 176(%rsp), %xmm12\n" \
		"\tmovdqu 192(%rsp), %xmm13\n\tmovdqu 208(%rsp), %xmm14\n\tmovdqu 224(%rsp), %xmm15\n" \
		"\tadd $240, %rsp\n" \
		"\tpop %r11\n\tpop %r10\n\tpop %r9\n\tpop %r8\n" \
		"\tpop %rdi\n\tpop %rsi\n\tpop %rdx\n\tpop %rcx\n\tpop %rax\n" \
		"\tret\n" \
		".size " #thunk ", .-" #thunk "\n")
#endif
