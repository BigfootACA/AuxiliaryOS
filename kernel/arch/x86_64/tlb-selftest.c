/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "tlb-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include<platform.h>
#include<irqflags.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/tlb.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>

#define ROUNDS 2048
extern void x86_tlb_test_drop(unsigned id);
extern void x86_tlb_test_drop_once(unsigned id);
extern void x86_tlb_test_pause_sender(void);
extern void x86_tlb_test_delay(unsigned id,unsigned us);
extern uintn_t x86_tlb_test_count(void);
extern uint64_t x86_tlb_probe(uintn_t address);
extern char x86_tlb_probe_load[],x86_tlb_probe_return[];

bool x86_tlb_test_fault(cpu_context*ctx){
	if(ctx->x86_64.rip!=(uintn_t)x86_tlb_probe_load||ctx->x86_64.cs!=8)return false;
	ctx->x86_64.rax=UINT64_MAX;
	ctx->x86_64.rip=(uintn_t)x86_tlb_probe_return;
	return true;
}

static struct{
	mmu_table*root;
	unsigned ready[64],done[64],phase,stop,errors;
}subtree;

static void map_scope_test(void){
	mmu_table*root=mmu_alloc_tbl();
	page*backing=alloc_pages(1);
	PANIC_IF(!root||!backing,"map scope allocation failed");
	uintn_t address=SIZE_1GB,physical=page_to_phys(backing);
	uint64_t*data=page_to_virt(backing);
	data[0]=0x12345678,data[PAGE_SIZE/sizeof(*data)]=0x87654321;
	memory_map_flags rw={.num=MEM_FLAG_RW},ro={.num=MEM_FLAG_RO},none={.num=0};
	uintn_t flags=arch_local_irq_save();
	arch_mmu_activate(root);
	PANIC_IF(x86_tlb_probe(address)!=UINT64_MAX,"fresh address already mapped");
	uintn_t count=x86_tlb_test_count();
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical,PAGE_SIZE,MEM_USER,rw),"fresh map failed");
	arch_flush_tlb_after_map(address);
	PANIC_IF(x86_tlb_test_count()!=count,"fresh map issued a shootdown");
	PANIC_IF(x86_tlb_probe(address)!=data[0],"fresh map did not resolve a prior fault");
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical+PAGE_SIZE,PAGE_SIZE,MEM_USER,rw),"replacement map failed");
	arch_flush_tlb_after_map(address);
	PANIC_IF(x86_tlb_test_count()!=++count||x86_tlb_probe(address)!=data[PAGE_SIZE/sizeof(*data)],
		"replacement did not flush exactly once");
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical+PAGE_SIZE,PAGE_SIZE,MEM_USER,ro),"permission downgrade failed");
	PANIC_IF(x86_tlb_test_count()!=++count,"permission downgrade did not flush");
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical,PAGE_SIZE,MEM_USER,none),"non-present map failed");
	PANIC_IF(x86_tlb_test_count()!=++count||x86_tlb_probe(address)!=UINT64_MAX,
		"present-to-non-present map did not flush");
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical,PAGE_SIZE,MEM_USER,rw),"non-present restore failed");
	arch_flush_tlb_after_map(address);
	PANIC_IF(x86_tlb_test_count()!=count||x86_tlb_probe(address)!=data[0],
		"non-present-to-present map issued a shootdown");
	PANIC_IF(mmu_map_virt_to_phy(root,address,physical,2*PAGE_SIZE,MEM_USER,ro),"mixed range map failed");
	PANIC_IF(x86_tlb_test_count()!=++count,"mixed range did not flush exactly once");
	PANIC_IF(mmu_unmap_virt(root,address,2*PAGE_SIZE),"map scope unmap failed");
	PANIC_IF(x86_tlb_test_count()!=++count||x86_tlb_probe(address)!=UINT64_MAX,"unmap did not flush");
	mmu_free_item_rec(&root->entry[0],0);
	PANIC_IF(x86_tlb_test_count()!=++count,"subtree detach did not flush");
	arch_mmu_deactivate();
	arch_local_irq_restore(flags);
	mmu_free_tbl(root);
	free_pages(backing,1);
	log_debug("x86 map scope test: fresh/non-present maps 0 shootdowns; replace/protect/unmap/detach passed");
}

static int subtree_reader(void*arg){
	unsigned index=(uintn_t)arg,last=0;
	uintn_t flags=arch_local_irq_save();
	arch_mmu_activate(subtree.root);
	__atomic_store_n(&subtree.ready[index],1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&subtree.stop,__ATOMIC_ACQUIRE)){
		unsigned phase=__atomic_load_n(&subtree.phase,__ATOMIC_ACQUIRE);
		uint64_t value=x86_tlb_probe(SIZE_1GB);
		if(phase&&phase!=last){
			if(value!=UINT64_MAX)__atomic_add_fetch(&subtree.errors,1,__ATOMIC_RELAXED);
			last=phase;
			__atomic_store_n(&subtree.done[index],phase,__ATOMIC_RELEASE);
		}
	}
	arch_mmu_deactivate();
	arch_local_irq_restore(flags);
	return 0;
}

static void subtree_test(void){
	task*workers[64]={0};
	page*backing=alloc_pages(0);
	PANIC_IF(!backing||!(subtree.root=mmu_alloc_tbl()),"subtree test allocation failed");
	*(uint64_t*)page_to_virt(backing)=0x12345678;
	for(unsigned i=1;i<64;i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
		workers[i]=task_create_kernel_ex("tlb-walker",subtree_reader,(void*)(uintn_t)i,TASK_PRIORITY_DEFAULT,false);
		PANIC_IF(!workers[i]||task_bind_cpu(workers[i],i)||task_start(workers[i]),"cannot start subtree walker");
	}
	for(unsigned i=1;i<64;i++)if(workers[i])
		while(!__atomic_load_n(&subtree.ready[i],__ATOMIC_ACQUIRE))cpu_relax();
	for(unsigned round=1;round<=64;round++){
		PANIC_IF(mmu_map_virt_to_phy(subtree.root,SIZE_1GB,page_to_phys(backing),PAGE_SIZE,
			MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW}),"subtree map failed");
		mmu_table*leaf=subtree.root;
		for(unsigned level=0;level<3;level++){
			table_desc d=leaf->entry[virt_level_index((virt_addr_desc){.address=SIZE_1GB},level)];
			leaf=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(d.page));
		}
		uintn_t physical=mm_virt_to_phys((uintn_t)leaf);
		mmu_free_item_rec(&subtree.root->entry[0],0);
		PANIC_IF(mmu_lookup_map_in(subtree.root,SIZE_1GB,NULL),"detached page-table subtree remains reachable");
		mm_page_range*reused=mm_page_range_alloc(&(mm_page_range_request){
			.pages=1,.minimum=physical,.maximum=physical+PAGE_SIZE-1,
			.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
		});
		PANIC_IF(!reused,"cannot immediately reuse detached PTE page");
		table_desc poison={.value=BIT(0)|BIT(1)|BIT(9)|BIT(63)};
		poison.page=ADDR_TO_PAGE(page_to_phys(backing));
		for(unsigned i=0;i<512;i++)__atomic_store_n(&leaf->entry[i].value,poison.value,__ATOMIC_RELEASE);
		__atomic_store_n(&subtree.phase,round,__ATOMIC_RELEASE);
		for(unsigned i=1;i<64;i++)if(workers[i])
			while(__atomic_load_n(&subtree.done[i],__ATOMIC_ACQUIRE)<round)cpu_relax();
		mm_page_range_unref(reused);
	}
	__atomic_store_n(&subtree.stop,1,__ATOMIC_RELEASE);
	for(unsigned i=1;i<64;i++)if(workers[i])PANIC_IF(task_join(workers[i],NULL),"cannot join subtree walker");
	mmu_free_tbl(subtree.root);
	free_page(backing);
	PANIC_IF(subtree.errors,"detached page-table subtree retained %u stale translations",subtree.errors);
	log_debug("x86 subtree reuse test: 64 detach/free/reuse rounds with remote walkers passed");
}
static struct{
	volatile uint64_t*alias;
	volatile uint64_t*probe;
	unsigned ready[64],done[64],commit,release,errors;
	uint64_t expected;
	spinlock lock;
}stress;

static int reader(void*arg){
	unsigned index=(uintn_t)arg;
	for(unsigned round=1;round<=ROUNDS;round++){
		uintn_t flags=arch_local_irq_save();
		(void)*stress.alias;
		(void)*stress.probe;
		__atomic_store_n(&stress.ready[index],round,__ATOMIC_RELEASE);
		if(round==1){
			/* The writer issues its shootdown while we spin on this lock. */
			spinlock_lock(&stress.lock);
			spinlock_unlock(&stress.lock);
		}
		while(__atomic_load_n(&stress.commit,__ATOMIC_ACQUIRE)<round){
			(void)*stress.alias;
			cpu_relax();
		}
		volatile uint64_t*check=(round&1)?stress.probe:stress.alias;
		if(*check!=stress.expected)__atomic_add_fetch(&stress.errors,1,__ATOMIC_RELAXED);
		if(!(round%32))arch_flush_tlb_all();
		arch_local_irq_restore(flags);
		__atomic_store_n(&stress.done[index],round,__ATOMIC_RELEASE);
		while(__atomic_load_n(&stress.release,__ATOMIC_ACQUIRE)<round)task_yield();
	}
	return 0;
}

static int shootdown_test(void){
	task*workers[64]={0};
	page*pages[2]={alloc_pages(0),alloc_pages(0)};
	unsigned count=0;
	int binding=-1;
	int result=0;
	memzero(&stress,sizeof(stress));
	if(!pages[0]||!pages[1]){result=ENOMEM;goto free;}
	uint64_t*backing[2]={page_to_virt(pages[0]),page_to_virt(pages[1])};
	*backing[0]=0x12345678,*backing[1]=0x87654321;
	stress.alias=vmap_phys(page_to_phys(pages[0]),PAGE_SIZE,MEM_KERNEL,
		(memory_map_flags){.num=MEM_FLAG_RW});
	stress.probe=vmap_phys(page_to_phys(pages[1]),PAGE_SIZE,MEM_KERNEL,
		(memory_map_flags){.num=MEM_FLAG_RW});
	if(!stress.alias||!stress.probe){
		vfree((void*)stress.alias),vfree((void*)stress.probe);
		result=ENOMEM;
		goto free;
	}
	PANIC_IF(task_get_cpu_binding(task_current(),&binding)||task_bind_cpu(task_current(),0),
		"cannot bind shootdown writer");
	while(cpu_get_current()->index)task_yield();
	map_scope_test();
	if(cmdline_lookup("x86_tlb_timeout_test")>=0){
		PANIC_IF(!cpus_virt_map[1],"timeout test requires an AP");
		x86_tlb_test_drop(cpus_virt_map[1]->cpu_id);
		arch_flush_tlb_all();
		panic("TLB timeout incorrectly returned");
	}
	if(cpus_virt_map[1]){
		x86_tlb_test_delay(cpus_virt_map[1]->cpu_id,20000);
		uint64_t start=x86_apic_ticks();
		arch_flush_tlb_all();
		PANIC_IF(!x86_apic_timeout(start,15000),"shootdown returned before delayed NMI completion");
		log_debug("x86 delayed NMI test: waited for completion");
		x86_tlb_test_drop_once(cpus_virt_map[1]->cpu_id);
		arch_flush_tlb_all();
		log_info("x86 missed NMI test: retry completed the invalidation");
		x86_tlb_test_delay(cpus_virt_map[1]->cpu_id,20000);
		x86_tlb_test_pause_sender();
		arch_flush_tlb_all();
		log_info("x86 paused sender test: completed targets survived the deadline");
	}
	spinlock_init(&stress.lock);
	uintn_t flags=spinlock_lock_irqsave(&stress.lock);
	for(unsigned i=1;i<64;i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
		workers[i]=task_create_kernel_ex("tlb-reader",reader,(void*)(uintn_t)i,TASK_PRIORITY_DEFAULT,false);
		PANIC_IF(!workers[i]||task_bind_cpu(workers[i],i)||task_start(workers[i]),"cannot start TLB reader");
		count++;
	}
	if(!count){spinlock_unlock_irqrestore(&stress.lock,flags);result=ENODEV;goto unmap;}
	for(unsigned round=1;round<=ROUNDS;round++){
		for(unsigned i=1;i<64;i++)if(workers[i])
			while(__atomic_load_n(&stress.ready[i],__ATOMIC_ACQUIRE)<round)cpu_relax();
		unsigned next=(round>>1)&1;
		stress.expected=*backing[next];
		if(round&1){
			PANIC_IF(mm_unmap_virt((uintn_t)stress.probe,PAGE_SIZE),"stress unmap failed");
			PANIC_IF(mm_map_virt_to_phy((uintn_t)stress.probe,page_to_phys(pages[next]),
				PAGE_SIZE,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW}),"stress remap failed");
		}else{
			uint8_t level;
			table_desc*d=mmu_lookup_map((uintn_t)stress.alias,&level),replacement=*d;
			PANIC_IF(level!=3,"stress alias is not a leaf");
			replacement.page=ADDR_TO_PAGE(page_to_phys(pages[next]));
			__atomic_store_n(&d->value,replacement.value,__ATOMIC_RELEASE);
			arch_flush_tlb_page((uintn_t)stress.alias);
		}
		__atomic_store_n(&stress.commit,round,__ATOMIC_RELEASE);
		if(round==1)spinlock_unlock_irqrestore(&stress.lock,flags);
		for(unsigned i=1;i<64;i++)if(workers[i])
			while(__atomic_load_n(&stress.done[i],__ATOMIC_ACQUIRE)<round)cpu_relax();
		__atomic_store_n(&stress.release,round,__ATOMIC_RELEASE);
	}
	for(unsigned i=1;i<64;i++)if(workers[i])PANIC_IF(task_join(workers[i],NULL),"TLB reader join failed");
	for(unsigned i=0;i<64;i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
		uint64_t ticks=0;
		PANIC_IF(!sched_cpu_ticks(i,&ticks)||!ticks,"CPU %u LAPIC timer did not tick",i);
	}
	result=stress.errors?EIO:0;
	subtree_test();
	log_debug("x86 TLB shootdown stress: %u readers, %u remaps, %u stale reads; IRQ-off lock wait passed",
		count,ROUNDS,stress.errors);
unmap:
	PANIC_IF(task_bind_cpu(task_current(),binding),"cannot restore shootdown writer binding");
	vfree((void*)stress.alias);
	vfree((void*)stress.probe);
free:
	if(pages[0])free_page(pages[0]);
	if(pages[1])free_page(pages[1]);
	return result;
}

REGISTER_SELFTEST(x86_tlb,"x86-tlb","mm_selftest","x86 TLB shootdown stress",
	shootdown_test,SELFTEST_ALLOW_ENODEV);
