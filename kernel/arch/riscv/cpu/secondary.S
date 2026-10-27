#include<asm.h>
.globl arch_secondary_cpu_start
arch_secondary_cpu_start:
1:	wfi
	j 1b
