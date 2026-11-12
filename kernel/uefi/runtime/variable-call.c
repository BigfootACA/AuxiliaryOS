/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/firmware/efi-call.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/mm/memory.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#ifdef __aarch64__
#include<arch/arm64/mmu.h>
#include<platform.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>
#include<reference/sctlr.h>

static mmu_table*firmware_root;
static mutex firmware_lock=mutex_initiator("firmware-runtime");

static bool prepare(void){
	if(firmware_root)return true;
	mmu_table*root=mmu_alloc_tbl();
	if(!root)return false;
	efi_memory_descriptor*d;
	FOREACH_MAP(d,&efi_rt.map){
		if(!(d->attribute&EFI_MEMORY_RUNTIME)||!d->pages)continue;
		if(d->pages>SIZE_MAX/PAGE_SIZE||d->physical_start.uintn>UINTPTR_MAX-d->pages*PAGE_SIZE)goto fail;
		memory_map_flags flags={.num=MEM_FLAG_RWX};
		flags.bits.writable=!(d->attribute&EFI_MEMORY_RO);
		flags.bits.executable=d->type==efi_rs_code&&!(d->attribute&EFI_MEMORY_XP);
		if(mmu_map_virt_to_phy(root,d->physical_start.uintn,d->physical_start.uintn,
			d->pages*PAGE_SIZE,d->type==efi_mmio?MEM_MMIO:MEM_KERNEL,flags))goto fail;
	}
	firmware_root=root;
	return true;
fail:
	mmu_free_tbl_rec(root,0);
	return false;
}

static efi_status invoke(unsigned operation,const char16*name,const efi_guid*guid,uint32_t*attrs,uintn_t*size,void*data){
	if(!efi_rt.rt||(operation==0&&!efi_rt.rt->get_var)||(operation==1&&!efi_rt.rt->set_var)||
		(operation==2&&!efi_rt.rt->get_next_var_name))return EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&firmware_lock);
	if(!prepare()){mutex_unlock(&firmware_lock);return EFI_UNSUPPORTED;}
	uintn_t flags=irq_save();
	ttbr_data old=arm_read_ttbr0_el1(),temporary={.value=0};
	tcr_data tcr=arm_read_tcr_el1(),active=tcr;
	temporary.BADDR=mm_virt_to_phys((uintn_t)firmware_root)>>1;
	active.r.l.EPD0=false;
	arm_write_ttbr0_el1(temporary);
	arm_write_tcr_el1(active);
	arm_inv_tlb_el1();
	efi_status status;
	if(operation==0)status=efi_rt.rt->get_var(name,guid,attrs,size,data);
	else if(operation==1)status=efi_rt.rt->set_var(name,guid,*attrs,*size,data);
	else status=efi_rt.rt->get_next_var_name(size,(char16*)name,(efi_guid*)guid);
	arm_write_ttbr0_el1(old);
	arm_write_tcr_el1(tcr);
	arm_inv_tlb_el1();
	irq_restore(flags);
	mutex_unlock(&firmware_lock);
	return status;
}
#else
static efi_status invoke(unsigned operation,const char16*name,const efi_guid*guid,uint32_t*attrs,uintn_t*size,void*data){
	(void)operation;(void)name;(void)guid;(void)attrs;(void)size;(void)data;
	return EFI_UNSUPPORTED;
}
#endif

efi_status efi_firmware_variable_get(const char16*name,const efi_guid*guid,uint32_t*attrs,uintn_t*size,void*data){
	return invoke(0,name,guid,attrs,size,data);
}

efi_status efi_firmware_variable_set(const char16*name,const efi_guid*guid,uint32_t attrs,uintn_t size,const void*data){
	return invoke(1,name,guid,&attrs,&size,(void*)data);
}

efi_status efi_firmware_variable_next(uintn_t*size,char16*name,efi_guid*guid){
	return invoke(2,name,guid,NULL,size,NULL);
}
