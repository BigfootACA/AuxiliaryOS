#include<asm.h>
#include<kernel/core/asm.h>

.section .setup.data,"aw",@progbits
DECL_ASM_VAR64(fdt_phy_address,0)
DECL_ASM_VAR64(fdt_virt_address,0)
DECL_ASM_VAR64(image_phy_start,0)
DECL_ASM_VAR64(image_virt_start,0)
DECL_ASM_VAR64(boot_status,0)
DECL_ASM_VAR64(riscv_boot_hart,0)

.section .setup.code,"ax",@progbits
DECL_ASM_FUNC(kernel_entry)
	mv tp,zero
	la sp,setupstack_end
	la t0,riscv_boot_hart
	RISCV_STORE a0,0(t0)
	csrw sscratch,zero
	li t0,(3<<13)
	csrs sstatus,t0
	la t0,fdt_phy_address
	RISCV_STORE a1,0(t0)
	la t1,_kernel_start
	la t0,image_phy_start
	RISCV_STORE t1,0(t0)
	la t0,image_virt_start
	RISCV_STORE t1,0(t0)
	la t0,boot_status
	li t1,0x7000
	RISCV_STORE t1,0(t0)
	la t0,bss_start
	la t1,bss_end
1:
	bgeu t0,t1,2f
	RISCV_STORE zero,0(t0)
	addi t0,t0,__SIZEOF_POINTER__
	j 1b
2:
	call arch_early_setup
	call arch_cpu_setup
	call primary_setup_mmu
	call install_vectors
	la t0,boot_status
	li t1,0x7fff
	RISCV_STORE t1,0(t0)
	call kernel_main
3:
	wfi
	j 3b
END_ASM_FUNC(kernel_entry)
