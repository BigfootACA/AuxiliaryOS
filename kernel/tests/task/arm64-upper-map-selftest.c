/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-upper-test"
#include<arch/arm64/mmu-upper.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<reference/current_el.h>
#include<platform.h>
#include<reference/ttbr.h>
#include<reference/tcr.h>
#include<reference/sctlr.h>
#include<errno.h>

#define UPPER_TEST_ADDRESS UINT64_C(0xfffff00000000000)
#define KERNEL_TEST_ADDRESS UINT64_C(0xffff010000000000)
#define UPPER_TEST_SECOND_SLOT (UPPER_TEST_ADDRESS+(UINT64_C(1)<<39))

static unsigned passed,failed;
static spinlock probe_lock=spinlock_initiator;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t translate(uint64_t address,bool write){
	uint64_t result;
	if(write)__asm__ volatile("at s1e0w, %0; isb"::"r"(address):"memory");
	else __asm__ volatile("at s1e0r, %0; isb"::"r"(address):"memory");
	__asm__ volatile("mrs %0, par_el1":"=r"(result));
	return result;
}

static bool hardware_address(uint64_t address,uintn_t physical,bool write){
	uint64_t result=translate(address,write);
	return !(result&1)&&(result&UINT64_C(0x0000fffffffff000))==physical;
}

static void publication_tests(mm_struct*mm,arm64_mmu_upper_space*space,mm_pinned_region*backing){
	const uint64_t addresses[]={UPPER_TEST_ADDRESS+2*PAGE_SIZE,UPPER_TEST_ADDRESS+(UINT64_C(1)<<21),UPPER_TEST_SECOND_SLOT};
	bool results[ARRAY_SIZE(addresses)][3]={0};
	uint64_t*data=mm_pinned_data(backing);
	uint64_t original=data[0],neighbor=data[PAGE_SIZE/sizeof(*data)];
	data[0]=37,data[PAGE_SIZE/sizeof(*data)]=83;
	uintn_t physical=mm_pinned_phys(backing);
	memory_map_flags rw={.num=MEM_FLAG_READABLE|MEM_FLAG_WRITABLE};
	uintn_t flags=spinlock_lock_irqsave(&probe_lock);
	ttbr_data lower=arm_read_ttbr0_el1(),upper=arm_read_ttbr1_el1();
	tcr_data control=arm_read_tcr_el1();
	arch_mmu_activate(mm->root);
	for(unsigned i=0;i<ARRAY_SIZE(addresses);i++){
		uint64_t address=addresses[i];
		bool missing=translate(address,false)&1;
		bool installed=!arm64_mmu_upper_map_page(space,address,physical,MEM_USER,rw);
		results[i][0]=missing&&installed&&hardware_address(address,physical,true);
		volatile uint64_t*alias=(void*)(uintn_t)address;
		if(results[i][0]){
			results[i][0]=*alias==data[0];
			*alias=41;
			results[i][0]&=data[0]==41;
		}
		if(!installed)continue;
		results[i][1]=!arm64_mmu_upper_unmap_page(space,address)&&(translate(address,false)&1);
		installed=!arm64_mmu_upper_map_page(space,address,physical+PAGE_SIZE,MEM_USER,rw);
		results[i][2]=installed&&hardware_address(address,physical+PAGE_SIZE,true);
		if(results[i][2])results[i][2]=*alias==83;
		if(installed)(void)arm64_mmu_upper_unmap_page(space,address);
	}
	arm_write_ttbr0_el1(lower);
	arm_write_ttbr1_el1(upper);
	arm_write_tcr_el1(control);
	arm_inv_tlb_el1();
	spinlock_unlock_irqrestore(&probe_lock,flags);
	data[0]=original,data[PAGE_SIZE/sizeof(*data)]=neighbor;
	for(unsigned i=0;i<ARRAY_SIZE(addresses);i++){
		check(results[i][0],"publish new leaf/table/root after a hardware fault and immediately load/store through the active root");
		check(results[i][1],"retirement still removes the cached valid translation before releasing its tables");
		check(results[i][2],"republishing the retired address reaches different backing without stale translations");
	}
}

static void hardware_tests(mm_struct*first,mm_struct*second,mm_pinned_region*backing,bool shared){
	bool results[8]={0};
	uintn_t physical=mm_pinned_phys(backing);
	uint64_t*data=mm_pinned_data(backing);
	data[0]=37,data[PAGE_SIZE/sizeof(*data)]=83;
	uintn_t flags=spinlock_lock_irqsave(&probe_lock);
	ttbr_data lower=arm_read_ttbr0_el1(),upper=arm_read_ttbr1_el1();
	tcr_data control=arm_read_tcr_el1();
	arch_mmu_activate(first->root);
	results[0]=arm_get_mmu_table_el1(1)==arm64_mmu_upper_root_for(first->root);
	results[1]=hardware_address(UPPER_TEST_ADDRESS,physical,false)&&hardware_address(UPPER_TEST_ADDRESS,physical,true);
	if(results[1]){
		volatile uint64_t*alias=(void*)(uintn_t)UPPER_TEST_ADDRESS;
		results[2]=*alias==37;
		*alias=41;
		results[2]&=data[0]==41;
	}
	results[3]=hardware_address(UPPER_TEST_ADDRESS+PAGE_SIZE,physical+PAGE_SIZE,false)&&
		(translate(UPPER_TEST_ADDRESS+PAGE_SIZE,true)&1);
	results[4]=(translate(VIRT_KERNEL_START,false)&1)&&(translate((uintn_t)data,false)&1);
	results[5]=!shared||(translate(KERNEL_TEST_ADDRESS,false)&1);
	arch_mmu_activate(second->root);
	results[6]=hardware_address(UPPER_TEST_ADDRESS,physical+PAGE_SIZE,false);
	if(results[6])results[6]=*(volatile uint64_t*)(uintn_t)UPPER_TEST_ADDRESS==83;
	arch_mmu_deactivate();
	results[7]=arm_get_mmu_table_el1(1)==arm64_mmu_kernel_root()&&(translate(UPPER_TEST_ADDRESS,false)&1);
	arm_write_ttbr0_el1(lower);
	arm_write_ttbr1_el1(upper);
	arm_write_tcr_el1(control);
	arm_inv_tlb_el1();
	spinlock_unlock_irqrestore(&probe_lock,flags);
	const char*descriptions[]={
		"activation selects the actual private hardware TTBR1",
		"AT S1E0R/W resolves upper RW memory to the owned physical page",
		"ordinary hardware loads and stores directly alias upper backing",
		"the hardware walker enforces readonly upper leaves",
		"inherited kernel image and direct map reject EL0 access",
		"new shared kernel slots remain inaccessible to EL0",
		"switching private roots selects different backing at the same upper address",
		"deactivation restores the kernel root and removes guest upper access",
	};
	for(unsigned i=0;i<ARRAY_SIZE(results);i++)check(results[i],descriptions[i]);
}

static void clear_tests(
	mm_struct*first,mm_struct*second,arm64_mmu_upper_space*space,mm_pinned_region*backing,bool shared
){
	uintn_t physical=mm_pinned_phys(backing);
	memory_map_flags rw={.num=MEM_FLAG_READABLE|MEM_FLAG_WRITABLE};
	bool installed=!arm64_mmu_upper_map_page(space,UPPER_TEST_SECOND_SLOT,physical,MEM_USER,rw);
	check(installed,"map a second private root slot for complete subtree retirement");
	if(!installed)return;
	bool results[5]={0};
	uintn_t flags=spinlock_lock_irqsave(&probe_lock);
	ttbr_data lower=arm_read_ttbr0_el1(),upper=arm_read_ttbr1_el1();
	tcr_data control=arm_read_tcr_el1();
	arch_mmu_activate(first->root);
	results[0]=hardware_address(UPPER_TEST_SECOND_SLOT,physical,true)&&
		hardware_address(UPPER_TEST_ADDRESS+PAGE_SIZE,physical+PAGE_SIZE,false);
	results[1]=!arm64_mmu_upper_clear(space)&&(translate(UPPER_TEST_SECOND_SLOT,false)&1)&&
		(translate(UPPER_TEST_ADDRESS,false)&1)&&(translate(UPPER_TEST_ADDRESS+PAGE_SIZE,false)&1);
	results[2]=!shared||(translate(KERNEL_TEST_ADDRESS,false)&1);
	arch_mmu_activate(second->root);
	results[3]=hardware_address(UPPER_TEST_ADDRESS,physical+PAGE_SIZE,true);
	results[4]=!arm64_mmu_upper_clear(space);
	arm_write_ttbr0_el1(lower);
	arm_write_ttbr1_el1(upper);
	arm_write_tcr_el1(control);
	arm_inv_tlb_el1();
	spinlock_unlock_irqrestore(&probe_lock,flags);
	check(results[0],"both private root slots are visible through real hardware translations before clear");
	check(results[1],"bulk clear retires every active upper hardware translation across distinct root slots");
	check(results[2],"shared kernel mappings retain hierarchical EL0 denial through a bulk clear");
	check(results[3],"clearing one private space preserves another Runtime's hardware translations");
	check(results[4],"clearing an already empty private space succeeds");
	uint8_t level=0;
	check(
		!mmu_lookup_map_in(arm64_mmu_upper_root_for(first->root),UPPER_TEST_SECOND_SLOT,&level)&&
		(!shared||mmu_lookup_map_in(arm64_mmu_upper_root_for(first->root),KERNEL_TEST_ADDRESS,&level)),
		"owned descriptors are removed while inherited kernel subtrees remain present"
	);
	bool remapped=true;
	for(unsigned cycle=0;cycle<32;cycle++)remapped&=
		!arm64_mmu_upper_map_page(space,UPPER_TEST_ADDRESS,physical,MEM_USER,rw)&&!arm64_mmu_upper_clear(space);
	check(remapped,"repeated clear and remap reuse private slots without stale descriptors or references");
	check(
		!arm64_mmu_upper_map_page(space,UPPER_TEST_ADDRESS,physical,MEM_USER,rw)&&
		!arm64_mmu_upper_map_page(space,UPPER_TEST_ADDRESS+PAGE_SIZE,physical+PAGE_SIZE,MEM_USER,rw),
		"restore private leaves for subsequent targeted-unmap checks"
	);
}

static int selftest(void){
	passed=failed=0;
	mm_struct*first=mm_new(),*second=mm_new();
	mm_pinned_region*backing=mm_pinned_alloc(1);
	arm64_mmu_upper_space*a=NULL,*b=NULL;
	bool shared=false;
	if(!check(first&&second&&backing,"allocate separate lower roots and retained physical backing"))goto done;
	a=arm64_mmu_upper_create(first->root),b=arm64_mmu_upper_create(second->root);
	if(!check(a&&b,"create independent composite upper roots"))goto done;
	check(!arm64_mmu_upper_create(first->root)&&errno==EEXIST,"reject a second upper space for the same lower root");
	check(
		!arm64_mmu_upper_address(VIRT_KERNEL_START,PAGE_SIZE)&&!arm64_mmu_upper_address(VIRT_MEMORY_START,PAGE_SIZE)&&
		!arm64_mmu_upper_address(VIRT_VMALLOC_START,PAGE_SIZE)&&!arm64_mmu_upper_address(UINT64_MAX,2),
		"reserved kernel ranges and overflowing intervals never become guest mappings"
	);
	uintn_t physical=mm_pinned_phys(backing);
	memory_map_flags rw={.num=MEM_FLAG_READABLE|MEM_FLAG_WRITABLE},ro={.num=MEM_FLAG_READABLE};
	if(!check(
		!arm64_mmu_upper_map_page(a,UPPER_TEST_ADDRESS,physical,MEM_USER,rw)&&
		!arm64_mmu_upper_map_page(a,UPPER_TEST_ADDRESS+PAGE_SIZE,physical+PAGE_SIZE,MEM_USER,ro)&&
		!arm64_mmu_upper_map_page(b,UPPER_TEST_ADDRESS,physical+PAGE_SIZE,MEM_USER,rw),
		"install independently owned RW and RO upper leaves"
	))goto done;
	check(
		arm64_mmu_upper_map_page(a,UPPER_TEST_ADDRESS,physical+PAGE_SIZE,MEM_USER,rw)==EEXIST,
		"overlapping guest maps preserve existing physical backing"
	);
	check(
		mmu_map_virt_to_phy(arm64_mmu_kernel_root(),UPPER_TEST_ADDRESS,physical,PAGE_SIZE,MEM_HEAP,rw)==EBUSY,
		"kernel publication cannot overwrite an owned guest subtree"
	);
	mmu_table*kernel=arm64_mmu_kernel_root();
	unsigned index=(unsigned)(KERNEL_TEST_ADDRESS>>39)&511U;
	if(check(!kernel->entry[index].valid,"dynamic kernel test slot starts empty")){
		shared=!mmu_map_virt_to_phy(kernel,KERNEL_TEST_ADDRESS,physical,PAGE_SIZE,MEM_HEAP,rw);
		check(shared,"publish a new kernel root slot after both private roots exist");
		if(shared){
			mmu_table*one=arm64_mmu_upper_root_for(first->root),*two=arm64_mmu_upper_root_for(second->root);
			check(
				one->entry[index].valid&&two->entry[index].valid&&one->entry[index].page==kernel->entry[index].page&&
				one->entry[index].table.unpriv_access&&two->entry[index].table.unpriv_access,
				"kernel slot publication reaches both roots with hierarchical EL0 denial"
			);
			check(arm64_mmu_upper_unmap_page(a,KERNEL_TEST_ADDRESS)==ENOENT,"guest unmap cannot retire a shared kernel subtree");
			check(
				arm64_mmu_upper_map_page(a,KERNEL_TEST_ADDRESS+PAGE_SIZE,physical,MEM_USER,rw)==ENOTSUP,
				"guest map cannot extend a shared kernel subtree"
			);
		}
	}
	publication_tests(first,a,backing);
	hardware_tests(first,second,backing,shared);
	clear_tests(first,second,a,backing,shared);
	check(arm64_mmu_upper_clear(NULL)==EINVAL,"reject clearing a missing private upper space");
	if(shared){
		check(!mmu_unmap_virt(kernel,KERNEL_TEST_ADDRESS,PAGE_SIZE),"remove the dynamically published kernel mapping");
		shared=kernel->entry[index].valid;
		check(
			!arm64_mmu_upper_root_for(first->root)->entry[index].valid&&!arm64_mmu_upper_root_for(second->root)->entry[index].valid,
			"kernel root removal clears private descriptors before reclaiming shared tables"
		);
	}
	check(!arm64_mmu_upper_unmap_page(a,UPPER_TEST_ADDRESS),"retire one upper leaf without removing its neighbour");
	uint8_t level=0;
	check(
		!mmu_lookup_map_in(arm64_mmu_upper_root_for(first->root),UPPER_TEST_ADDRESS,&level)&&
		mmu_lookup_map_in(arm64_mmu_upper_root_for(first->root),UPPER_TEST_ADDRESS+PAGE_SIZE,&level),
		"targeted upper unmap preserves other hardware leaves"
	);
done:
	if(shared)(void)mmu_unmap_virt(arm64_mmu_kernel_root(),KERNEL_TEST_ADDRESS,PAGE_SIZE);
	arm64_mmu_upper_destroy(a);
	arm64_mmu_upper_destroy(b);
	if(first)check(arm64_mmu_upper_root_for(first->root)==arm64_mmu_kernel_root(),"destroyed upper roots leave no selector entry");
	mm_unref(first);
	mm_unref(second);
	mm_pinned_unref(backing);
	log_info("ARM64 upper mapping self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_upper,"arm64-upper","private upper hardware mappings",selftest,SELFTEST_DEFAULT);
