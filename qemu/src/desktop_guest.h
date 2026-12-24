/*
 * What QEMU uses of DesktopOS: memory that a guest can map, and the kernel's virtual machines, which
 * <base/system/guest.h> describes. The structures are the kernel's, by the same names in C's form,
 * and guest.cpp checks that they match.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Memory for a guest, zeroed, aligned to 2 MB and mapped here to read and write. NULL if there is
 * none. The pages exist once they are touched.
 */
void *desktop_memory_allocate(size_t size);
void desktop_memory_free(void *memory, size_t size);

/* Frees the pages of a range, which then reads as zeroes. */
bool desktop_memory_discard(void *memory, size_t size);

#if defined(__x86_64__)
/* The program's guest, of which there is one. False with why not in `message`. */
bool desktop_guest_create(char *message, size_t size);

/*
 * Shows desktop_memory_allocate's memory in the guest at the physical address `address`, replacing
 * nothing: the range must be free. Changing whether the guest may write it keeps the mapping. Each
 * returns zero or the kernel's error.
 */
int desktop_guest_map(uint64_t address, const void *memory, uint64_t size, bool writable);
int desktop_guest_unmap(uint64_t address, uint64_t size);
int desktop_guest_protect(uint64_t address, uint64_t size, bool writable);

/* The kernel's errors that say something of the guest, from the calls below and desktop_exit.error. */
enum {
    DESKTOP_ERROR_ACCESS_DENIED = 13,
    DESKTOP_ERROR_FAULT = 14,
    DESKTOP_ERROR_INVALID = 22,
};

/* desktop_exit.reason */
enum {
    DESKTOP_EXIT_KICKED = 0,
    DESKTOP_EXIT_MEMORY = 1,
    DESKTOP_EXIT_PORT = 2,
    DESKTOP_EXIT_CPUID = 3,
    DESKTOP_EXIT_RDMSR = 4,
    DESKTOP_EXIT_WRMSR = 5,
    DESKTOP_EXIT_HALTED = 6,
    DESKTOP_EXIT_SHUTDOWN = 7,
    DESKTOP_EXIT_INVALID_STATE = 9,
    DESKTOP_EXIT_WINDOW = 11,
};

/* desktop_exit.access */
enum {
    DESKTOP_ACCESS_WRITE = 1 << 0,
    DESKTOP_ACCESS_FETCH = 1 << 1,
    DESKTOP_ACCESS_PAGE_TABLE = 1 << 2,
    DESKTOP_ACCESS_STRING = 1 << 3,
};

/* desktop_exit.changes */
enum {
    DESKTOP_SET_REGISTERS = 1 << 0,
    DESKTOP_RAISE_EXCEPTION = 1 << 1,
    DESKTOP_EXCEPTION_CODE = 1 << 2,
    DESKTOP_INTERRUPT = 1 << 3,
    DESKTOP_NMI = 1 << 4,
    DESKTOP_INTERRUPT_WINDOW = 1 << 5,
    DESKTOP_NMI_WINDOW = 1 << 6,
    DESKTOP_SET_TASK_PRIORITY = 1 << 7,
};

/* desktop_exit.accepts */
enum {
    DESKTOP_ACCEPTS_INTERRUPT = 1 << 0,
    DESKTOP_ACCEPTS_NMI = 1 << 1,
};

struct desktop_registers {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags;
};

struct desktop_segment {
    uint16_t selector;
    uint16_t attributes;
    uint32_t limit;
    uint64_t base;
};

struct desktop_system {
    struct desktop_segment cs, ds, es, fs, gs, ss, tr, ldtr, gdtr, idtr;
    uint64_t cr0, cr2, cr3, cr4;
    uint64_t efer, xcr0, pat;
    uint64_t dr[4], dr6, dr7;
    uint64_t star, lstar, cstar, sfmask, kernel_gs_base;
    uint64_t sysenter_cs, sysenter_esp, sysenter_eip;
    /* A write takes the offset, by which the counter is ahead of the host's, and not the counter. */
    uint64_t tsc, tsc_offset, tsc_aux;
    uint64_t pdptrs[4];
};

struct desktop_vectors {
    uint16_t fcw, fsw;
    uint8_t ftw, reserved;
    uint16_t fop;
    uint64_t fip, fdp;
    uint32_t mxcsr, mxcsr_mask;
    uint64_t st[8][2];
    uint64_t xmm[16][2];
    uint64_t ymm_high[16][2];
};

struct desktop_exit {
    uint32_t reason;
    uint32_t changes;
    uint64_t address;
    uint32_t access;
    int64_t error;
    uint16_t port;
    uint8_t size;
    uint8_t instruction_length;
    uint8_t instruction[15];
    uint8_t exception;
    uint8_t interrupt;
    uint8_t window_priority;
    uint8_t task_priority;
    uint32_t accepts;
    uint32_t exception_code;
    uint64_t interrupt_command;
    uint64_t next_instruction;
    uint8_t target;
    struct desktop_registers registers;
};

/*
 * A processor of the guest, which the thread that creates it runs and no other. Each returns zero
 * or the kernel's error.
 */
typedef uint64_t desktop_vcpu;
/* The rate of the time stamp counter in kHz, or 0 if it could not be read. */
uint32_t desktop_tsc_rate(void);

int desktop_vcpu_create(uint32_t number, desktop_vcpu *vcpu);
void desktop_vcpu_destroy(desktop_vcpu vcpu);
int desktop_vcpu_run(desktop_vcpu vcpu, struct desktop_exit *exit);

/* From any thread: the processor's desktop_vcpu_run returns, or its next one. */
void desktop_vcpu_kick(desktop_vcpu vcpu);

/* Its state, while it is not running. */
int desktop_vcpu_read_registers(desktop_vcpu vcpu, struct desktop_registers *registers);
int desktop_vcpu_read_system(desktop_vcpu vcpu, struct desktop_system *system);
int desktop_vcpu_write_system(desktop_vcpu vcpu, const struct desktop_system *system);
int desktop_vcpu_read_vectors(desktop_vcpu vcpu, struct desktop_vectors *vectors);
int desktop_vcpu_write_vectors(desktop_vcpu vcpu, const struct desktop_vectors *vectors);

/* Forgets an interrupt or exception it was in the middle of taking, and what holds others back. */
int desktop_vcpu_clear_events(desktop_vcpu vcpu);
#endif

#ifdef __cplusplus
}
#endif
