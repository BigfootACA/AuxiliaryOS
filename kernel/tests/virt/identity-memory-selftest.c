/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-identity-test"
#include<kernel/virt/identity-memory.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool find_slot(virt_memory_view*view,uint64_t address,unsigned*id,virt_memory_slot*slot){
	for(unsigned index=0;index<virt_memory_view_slot_count(view);index++){
		if(!virt_memory_view_slot(view,index,slot)&&slot->address==address){
			if(id)*id=index;
			return true;
		}
	}
	return false;
}

static int identity_memory_selftest(void){
	virt_engine_info info;
	if(virt_engine_query(VIRT_ENGINE_AUTO,&info)||!(info.features&VIRT_ENGINE_INVALIDATE_MEMORY))return ENODEV;
	passed=failed=0;
	mm_struct*mm=mm_new(),*foreign=mm_new();
	mm_pinned_region*first=mm_pinned_alloc(0),*second=mm_pinned_alloc(0),*other=mm_pinned_alloc(0);
	virt_vm*vm=virt_vm_create(info.kind,MIN(info.max_ipa_bits,48));
	virt_identity_memory*source=NULL;
	virt_memory_view*a=NULL,*b=NULL,*c=NULL,*d=NULL,*external=NULL,*restored=NULL;
	mm_user_pages*foreign_pages=NULL;
	uint64_t start=first?mm_pinned_phys(first):0,peer=second?mm_pinned_phys(second):0;
	virt_memory_slot initial={0},unchanged={0},protected={0},current={0};
	if(!check(mm&&foreign&&first&&second&&other&&vm,"prepare independent MM, RAM and native VM ownership"))goto done;
	if(!check(!mm_map_pinned(mm,start,first,0,PAGE_SIZE,VM_READ|VM_WRITE),"publish owned identity RAM"))goto done;
	source=virt_identity_memory_create(mm,vm);
	if(!check(source&&!virt_identity_memory_refresh(source),"install the first complete identity snapshot"))goto done;
	a=virt_vm_memory(vm);
	if(!check(find_slot(a,start,NULL,&initial),"capture the real initial pin"))goto done;
	bool reused=true;
	for(unsigned iteration=0;iteration<32;iteration++){
		if(virt_vm_invalidate_start(vm))reused=false;
		virt_vm_invalidate_end(vm);
		if(virt_identity_memory_refresh(source))reused=false;
		virt_memory_view*current_view=virt_vm_memory(vm);
		if(current_view!=a||virt_vm_memory_revoked(vm))reused=false;
		virt_memory_view_unref(current_view);
	}
	check(reused,"firmware-only retirement reuses the exact immutable view without generation or pin churn");
	if(!check(
		!mm_map_pinned(mm,peer,second,0,PAGE_SIZE,VM_READ|VM_WRITE)&&!virt_identity_memory_refresh(source),
		"add another mapping through the normal invalidation transaction"
	))goto done;
	b=virt_vm_memory(vm);
	check(find_slot(b,start,NULL,&unchanged)&&unchanged.user_pages==initial.user_pages,"an unchanged valid range reuses its original pin");
	if(!check(
		!mm_protect_pinned(mm,start,PAGE_SIZE,VM_READ)&&!virt_identity_memory_refresh(source),
		"rebuild after an actual source permission change"
	))goto done;
	c=virt_vm_memory(vm);
	check(virt_vm_rearm_memory(vm,b)==EAGAIN,"a retired source view cannot replace the current permission snapshot");
	check(
		!mm_user_pages_valid(initial.user_pages)&&find_slot(c,start,NULL,&protected)&&protected.user_pages!=initial.user_pages,
		"invalidated pins are replaced while retained old readers keep ownership"
	);
	uintn_t physical=0;
	check(virt_memory_translate(c,start,1,VIRT_MEMORY_WRITE,&physical)==EACCES,"replacement enforces the new read-only permission");
	if(!check(!mm_protect_pinned(mm,start,PAGE_SIZE,VM_READ|VM_WRITE),"invalidate the current source pin before an explicit rearm"))goto done;
	check(virt_vm_rearm_memory(vm,c)==EAGAIN&&virt_vm_memory_revoked(vm),"invalidated current pins remain closed instead of restoring stale rights");
	if(!check(
		!mm_protect_pinned(mm,start,PAGE_SIZE,VM_READ)&&!virt_identity_memory_refresh(source),
		"fresh source pins restore only the requested read rights"
	))goto done;
	virt_memory_slot stable={0};
	if(!check(find_slot(c,peer,NULL,&stable),"capture the unaffected peer pin"))goto done;
	if(!check(!mm_unmap_pinned(mm,start,PAGE_SIZE)&&!virt_identity_memory_refresh(source),"remove a source mapping and rebuild"))goto done;
	d=virt_vm_memory(vm);
	check(virt_memory_translate(d,start,1,VIRT_MEMORY_READ,&physical)==EFAULT,"removed identity RAM is absent from the new view");
	check(find_slot(d,peer,NULL,&current)&&current.user_pages==stable.user_pages,"removal preserves an unaffected peer pin");
	if(!check(
		!mm_map_pinned(mm,start,first,0,PAGE_SIZE,VM_READ|VM_WRITE)&&!virt_identity_memory_refresh(source)&&
		!mm_map_pinned(foreign,start,other,0,PAGE_SIZE,VM_READ|VM_WRITE),
		"prepare the same virtual address in different source MMs"
	))goto done;
	foreign_pages=mm_user_pages_pin(foreign,start,PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	virt_memory_view*before=virt_vm_memory(vm);
	unsigned id=0;
	if(!check(foreign_pages&&find_slot(before,start,&id,&current),"pin foreign MM backing for an external publisher")){
		virt_memory_view_unref(before);
		goto done;
	}
	virt_memory_slot replacement={.address=start,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,.user_pages=foreign_pages};
	external=virt_memory_view_replace(before,id,&replacement);
	int changed=ENOMEM;
	if(external)changed=virt_vm_replace_memory(vm,before,external);
	virt_memory_view_unref(before);
	if(!check(!changed,"publish an explicit external view with matching address and different MM origin"))goto done;
	if(!check(!virt_identity_memory_refresh(source),"refresh after an external publisher changed the VM"))goto done;
	restored=virt_vm_memory(vm);
	check(
		find_slot(restored,start,NULL,&current)&&current.user_pages!=foreign_pages&&
		!virt_memory_translate(restored,start,1,VIRT_MEMORY_WRITE,&physical)&&physical==start,
		"foreign pins cannot be reused merely because addresses and access bits match"
	);
done:
	virt_identity_memory_destroy(source);
	virt_memory_view_unref(restored);
	virt_memory_view_unref(external);
	virt_memory_view_unref(d);
	virt_memory_view_unref(c);
	virt_memory_view_unref(b);
	virt_memory_view_unref(a);
	mm_user_pages_unref(foreign_pages);
	virt_vm_unref(vm);
	mm_unref(foreign);
	mm_unref(mm);
	mm_pinned_unref(other);
	mm_pinned_unref(second);
	mm_pinned_unref(first);
	log_info("virt identity memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_identity,"virt-identity","identity pin reuse and source ownership",identity_memory_selftest,SELFTEST_ALLOW_ENODEV);
