    .section .bss.nro_entry, "aw", %nobits
    .align 3
/* Loader stack pointer saved across the NRO call. The NRO's exit path
 * restores its own entry SP and branches to the function in x30, so the
 * trampoline below cannot rely on a return address or on a callee-saved
 * register keeping the loader's stack. */
nroLoaderSp:
    .space 8

    .section .text.nroCallEntry, "ax", %progbits
    .global nroCallEntry
    .type nroCallEntry, %function
/* int nroCallEntry(const ConfigEntry* entries, u64 handle, u64 entry,
 *                  u64 stack_top)
 * Switches to the NRO's stack and enters its homebrew ABI entry point with
 * x0=entries, x1=handle (UINT64_MAX for NRO entry), and x30 set to a
 * trampoline that switches back to this stub's stack when the NRO exits.
 * libnx's exit path jumps to x30 after restoring the NRO's entry SP and
 * leaves the result code in w0; other registers are not preserved. */
nroCallEntry:
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    stp x29, x30, [sp, #-16]!
    adrp x9, nroLoaderSp
    add x9, x9, :lo12:nroLoaderSp
    mov x10, sp
    str x10, [x9]
    mov sp, x3
    adr x30, nroLoaderReturn
    br x2

nroLoaderReturn:
    mov w9, w0
    adrp x10, nroLoaderSp
    add x10, x10, :lo12:nroLoaderSp
    ldr x10, [x10]
    mov sp, x10
    ldp x29, x30, [sp], #16
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    mov w0, w9
    ret
    .size nroCallEntry, .-nroCallEntry
