    .section .text.nroCallEntry, "ax", %progbits
    .global nroCallEntry
    .type nroCallEntry, %function
/* int nroCallEntry(const ConfigEntry* entries, u64 handle, u64 entry,
 *                  u64 stack_top)
 * Switches to the NRO's stack and enters its homebrew ABI entry point with
 * x0=entries and x1=handle (UINT64_MAX for NRO entry). If the NRO returns,
 * restores this stub's stack and returns its result. */
nroCallEntry:
    stp x19, x20, [sp, #-16]!
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x19, sp
    mov sp, x3
    blr x2
    mov sp, x19
    ldp x29, x30, [sp], #16
    ldp x19, x20, [sp], #16
    ret
    .size nroCallEntry, .-nroCallEntry
