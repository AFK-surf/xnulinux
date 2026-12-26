/* SPDX-License-Identifier: GPL-2.0-only */
/* On a PAC-less arm64 Linux host: cc -O2 -I fki-ko fki-ko/test/pac_step.c -o pac_step && ./pac_step */
#include <asm/ptrace.h>
#include <assert.h>
#include <elf.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "pac_execute.h"

extern char entry[], end[];
asm(".pushsection .text\n.balign 8\n.global entry,end\n"
    "entry: nop\nb 1f\nbrk #0\n1: pacibsp\nnop\n.inst 0xd65f0fff\n"
    "end: mov x0,#42\nmov x8,#93\nsvc #0\n.popsection");

int main(void)
{
    int status;
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        assert(ptrace(PTRACE_TRACEME, 0, 0, 0) == 0);
        raise(SIGSTOP);
        _exit(1);
    }
    assert(waitpid(child, &status, 0) == child && WIFSTOPPED(status));
    struct user_pt_regs regs;
    struct iovec io = { &regs, sizeof regs };
    assert(ptrace(PTRACE_GETREGSET, child, NT_PRSTATUS, &io) == 0);
    regs.pc = (unsigned long)entry;
    regs.regs[30] = (unsigned long)end;
    assert(ptrace(PTRACE_SETREGSET, child, NT_PRSTATUS, &io) == 0);
    unsigned emulated = 0;
    for (unsigned steps = 0; regs.pc != (unsigned long)end; ++steps) {
        assert(steps < 10);
        assert(regs.pc >= (unsigned long)entry && regs.pc < (unsigned long)end);
        errno = 0;
        unsigned long word = ptrace(PTRACE_PEEKTEXT, child, (void *)(regs.pc & ~7UL), 0);
        assert(errno == 0);
        uint32_t instruction = word >> ((regs.pc & 4) * 8);
        if (pac_decode(instruction) != PAC_NONE) {
            struct pac_execution state = {
                .pc = regs.pc, .sp = regs.sp, .va_bits = 48,
                .x = { [30] = regs.regs[30] }, .keys = { [PAC_IB] = { 1, 2 } },
            };
            assert(pac_execute(&state, instruction) == PAC_EXECUTED);
            regs.pc = state.pc;
            regs.regs[30] = state.x[30];
            assert(ptrace(PTRACE_SETREGSET, child, NT_PRSTATUS, &io) == 0);
            ++emulated;
        } else {
            assert(ptrace(PTRACE_SINGLESTEP, child, 0, 0) == 0);
            assert(waitpid(child, &status, 0) == child && WIFSTOPPED(status));
            assert(WSTOPSIG(status) == SIGTRAP);
            assert(ptrace(PTRACE_GETREGSET, child, NT_PRSTATUS, &io) == 0);
        }
    }
    assert(emulated == 2);
    assert(ptrace(PTRACE_CONT, child, 0, 0) == 0);
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    assert(WEXITSTATUS(status) == 42);
    puts("Stepping followed the branch and emulated both original PAC instructions");
}
