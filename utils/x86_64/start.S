/* SPDX-License-Identifier: LGPL-3.0-or-later */
.section .text,"ax",@progbits
.globl _start
.type _start,@function
_start:
	xor %ebp,%ebp
	and $-16,%rsp
	call abi_main
	mov %eax,%edi
	mov $60,%eax
	syscall
	ud2
.size _start,.-_start
.globl abi_child_start
.type abi_child_start,@function
abi_child_start:
	mov %rsp,%rdi
	jmp abi_child_entry
.size abi_child_start,.-abi_child_start
.section .note.GNU-stack,"",@progbits
