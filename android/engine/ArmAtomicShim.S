    @ ArmAtomicShim.S -- __sync_val_compare_and_swap_1 for armeabi-v7a.
    @
    @ Why this exists (2026-12): the xollvm clang-cl compile of
    @ License.cpp targets arm-linux-androideabi26 but cannot emit thumb
    @ code (-mthumb is rejected by cc1, +thumb2 target-feature does not
    @ switch codegen mode), so it lowers 1-byte CAS from libc++ headers
    @ (std::__1::__atomic_compare_exchange / cxx_atomic_impl.h) to a call
    @ to __sync_val_compare_and_swap_1. No arm library in NDK 27 defines
    @ it: there is no libatomic.a in the sysroot, clang's libatomic.a is
    @ a comment dummy, and libclang_rt.builtins-arm-android.a defines
    @ __atomic_* (all sizes) and __sync_fetch_and_*_{4,8} but no
    @ __sync_val_compare_and_swap_N of any size. Verified by llvm-nm on
    @ both hand-compiled objects and the builtins archive index: the
    @ only symbol our objects need and builtins lack is the _1 variant
    @ (License.cpp only; SecurityIntegrity.cpp references none), so only
    @ _1 is provided here -- providing the others would risk duplicate
    @ symbols if a future NDK adds them to builtins.
    @
    @ Semantics of __sync_val_compare_and_swap_1(ptr, expected, desired):
    @ atomically, if *ptr == expected, store desired; return previous
    @ value. Args: r0=ptr, r1=expected, r2=desired; return previous in r0.
    @ __sync_* are sequentially consistent, hence a full `dmb` fence on
    @ entry and before return (the retry path re-enters through the
    @ entry fence). r3 holds the loaded/previous byte, r12 (ip) is the
    @ strexb status scratch. The loaded value is zero-extended by ldrexb,
    @ so callers comparing against an 8-bit expected in r1 see the stored
    @ byte exactly; on success the previous value equals expected.

    .syntax unified
    .thumb
    .text
    .align 2
    .global __sync_val_compare_and_swap_1
    .type __sync_val_compare_and_swap_1, %function
    .thumb_func
__sync_val_compare_and_swap_1:
0:  @ numeric local label for the retry target: branching to the
    @ .thumb_func symbol by name mis-encodes (assembler folds the thumb
    @ bit into the offset and the bne becomes a self-loop -- verified
    @ in disassembly); 0b is unambiguous.
    dmb
    ldrexb  r3, [r0]
    cmp     r3, r1
    bne     1f
    strexb  r12, r2, [r0]
    cmp     r12, #0
    bne     0b
    mov     r3, r1
1:
    dmb
    mov     r0, r3
    bx      lr
    .size __sync_val_compare_and_swap_1, .-__sync_val_compare_and_swap_1
    .section .note.GNU-stack,"",%progbits
