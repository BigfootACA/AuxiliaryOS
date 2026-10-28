#include<asm.h>
.section .setup.head,"a",@progbits
.globl linux_head
linux_head:
	j kernel_entry
