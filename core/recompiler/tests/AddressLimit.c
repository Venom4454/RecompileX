#define FUNCTION(name, body) \
    ".p2align 4\n" \
    ".globl " name "\n" \
    ".type " name ", @function\n" \
    name ":\n" \
    body \
    "ret\n" \
    ".size " name ", . - " name "\n"

__asm__(
    ".text\n"
    FUNCTION("rx_limit_pool",
        "movabsq $0xfc00000000, %rax\n"
        "subq %rdi, %rax\n")
    FUNCTION("rx_limit_high_register",
        "movabsq $0xfc00000000, %r12\n"
        "movq %r12, %rax\n")
    FUNCTION("rx_limit_neighbours",
        "movabsq $0xfbffffffff, %rax\n"
        "movabsq $0xfc00004000, %rcx\n"
        "movabsq $0xff00000000, %rdx\n"
        "movabsq $0x8000000000, %rsi\n"
        "movl $0xfc000000, %edi\n")
    ".section .note.GNU-stack,\"\",@progbits\n"
    ".text\n"
);
