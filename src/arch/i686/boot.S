# i686 Boot Entry Point
# Multiboot 1 compliant bootloader entry

.section .multiboot, "a"
.align 4
.long 0x1BADB002
#ifdef TACH_REQUEST_FRAMEBUFFER
.long 0x00000004
.long -(0x1BADB002 + 0x00000004)
.long 0          # mode type: linear graphics
.long 1024       # preferred width
.long 768        # preferred height
.long 32         # preferred depth
#else
.long 0x00000000
.long -(0x1BADB002 + 0x00000000)
#endif

.section .bss
.align 16
stack_bottom:
.skip 16384
stack_top:

.section .text
.global _start
.type _start, @function
_start:
    mov $stack_top, %esp
    # Multiboot 1 enters with EAX=magic and EBX=information pointer.
    # Pass both through the C ABI instead of discarding the memory map.
    pushl %ebx
    pushl %eax
    call kernel_main
    cli
1:  hlt
    jmp 1b

.size _start, . - _start
.section .note.GNU-stack,"",@progbits
