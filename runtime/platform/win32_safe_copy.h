/* A guest-memory copy that returns 0 instead of faulting, without a kernel call.

   plat_mem_read (platform/win32.c) used ReadProcessMemory, one system call per read. The co-op adapters read guest
   memory in many small pieces (a pointer, a word, a byte) and validate every network carrier that way; with 48 shared
   enemies the host spent most of its frame time in those calls (V181 manual session: 10-15 fps on the host, 30 on the
   guest, and the packet gate measured about 60% of the host's time).

   win32_safe_copy is an ordinary copy loop in assembly that uses only volatile registers and never touches the stack.
   If a load faults (unmapped, decommitted or no-access page), the vectored handler below moves the instruction
   pointer to win32_safe_copy_fault, which returns 0 to the caller with the stack as it was on entry. Any other
   exception, and any fault outside the loop, goes on to the next handler unchanged. Included once by win32.c and by
   tests/plat_safe_copy_check.c. */
#ifndef XCX_WIN32_SAFE_COPY_H
#define XCX_WIN32_SAFE_COPY_H
#include <stddef.h>
#include <stdint.h>
#include <windows.h>

int win32_safe_copy(void *dst, const void *src, size_t n);   /* 1 copied, 0 a load faulted (dst may be partly written) */
extern const char win32_safe_copy_fault[], win32_safe_copy_end[];

/* Win64 arguments: rcx dst, rdx src, r8 n. Eight bytes at a time, then single bytes. */
__asm__(".text\n"
        ".p2align 4\n"
        ".globl win32_safe_copy\n"
        "win32_safe_copy:\n"
        "    cmpq $8, %r8\n"
        "    jb 2f\n"
        "1:  movq (%rdx), %rax\n"
        "    movq %rax, (%rcx)\n"
        "    addq $8, %rdx\n"
        "    addq $8, %rcx\n"
        "    subq $8, %r8\n"
        "    cmpq $8, %r8\n"
        "    jae 1b\n"
        "2:  testq %r8, %r8\n"
        "    jz 4f\n"
        "3:  movzbl (%rdx), %eax\n"
        "    movb %al, (%rcx)\n"
        "    incq %rdx\n"
        "    incq %rcx\n"
        "    decq %r8\n"
        "    jnz 3b\n"
        "4:  movl $1, %eax\n"
        "    ret\n"
        ".globl win32_safe_copy_fault\n"
        "win32_safe_copy_fault:\n"
        "    xorl %eax, %eax\n"
        "    ret\n"
        ".globl win32_safe_copy_end\n"
        "win32_safe_copy_end:\n"
        "    int3\n");

static LONG CALLBACK win32_safe_copy_veh(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    uintptr_t rip = (uintptr_t)ep->ContextRecord->Rip;
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) &&
        rip >= (uintptr_t)win32_safe_copy && rip < (uintptr_t)win32_safe_copy_fault) {
        ep->ContextRecord->Rip = (DWORD64)(uintptr_t)win32_safe_copy_fault;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Registered once, first in the chain, before the first copy. */
static int win32_safe_copy_ready(void) {
    static volatile LONG state;   /* 0 not yet, 1 installing, 2 ready, 3 failed */
    LONG s = state;
    if (s == 2) return 1;
    if (s == 0 && InterlockedCompareExchange(&state, 1, 0) == 0) {
        InterlockedExchange(&state, AddVectoredExceptionHandler(1, win32_safe_copy_veh) ? 2 : 3);
    }
    while ((s = state) == 1) YieldProcessor();
    return s == 2;
}
#endif
