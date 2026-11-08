/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AARCH64_UACCESS_H
#define _AARCH64_UACCESS_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<asm.h>
#include<arch/arm64/irqflags.h>

/*
 * Privileged access to a user-accessible mapping is only valid inside a
 * scope. IRQs stay masked there so the cleared PAN state cannot migrate to
 * another task. A scope must not block or yield.
 */
typedef struct uaccess_scope{
	uint64_t pan;
	uintn_t flags;
}uaccess_scope;

header_func bool uaccess_pan_supported(void){
	uint64_t features;
	__asm__ volatile("mrs %0,id_aa64mmfr1_el1":"=r"(features));
	return ((features>>20)&15)!=0;
}

header_func uint64_t uaccess_pan_read(void){
	uint64_t value;
	if(!uaccess_pan_supported())return 0;
	__asm__ volatile("mrs %0,S3_0_C4_C2_3":"=r"(value));
	return value;
}

header_func void uaccess_disable(void){
	if(uaccess_pan_supported())__asm__ volatile(".arch_extension pan\n\tmsr pan, #0":::"memory");
}

header_func void uaccess_enable(void){
	if(uaccess_pan_supported())__asm__ volatile(".arch_extension pan\n\tmsr pan, #1":::"memory");
}

header_func uaccess_scope uaccess_enter(void){
	static_assert(sizeof(uaccess_scope)==16,"uaccess guard ABI");
	uaccess_scope scope={.flags=arch_local_irq_save()};
	if(uaccess_pan_supported()){
		scope.pan=uaccess_pan_read();
		if(scope.pan)uaccess_disable();
	}
	return scope;
}

header_func void uaccess_exit(uaccess_scope scope){
	if(scope.pan)uaccess_enable();
	arch_local_irq_restore(scope.flags);
}

#endif
