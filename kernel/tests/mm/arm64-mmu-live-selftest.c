/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "arm64-mmu-live"
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu.h>
#include<kernel/mm/fault.h>
#include<arch/arm64/mmu-upper.h>
#include<kernel/core/irq.h>
#include"../../arch/arm64/cpu/mmu/mmu-private.h"
#include"../../arch/arm64/cpu/mmu/bbm-events.h"

typedef struct live_reader{
	uintn_t address;
	bool ready,stop,masked;
	unsigned samples,errors;
}live_reader;

static unsigned passed,failed,invalid,updates;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void record(unsigned event,uint64_t value){
	(void)value;
	if(event==BBM_WRITE_INVALID)invalid++;
	if(event==BBM_WRITE_VALID)updates++;
}

static int reader(void*context){
	live_reader*r=context;
	unsigned(*execute)(void)=(void*)(r->address+PAGE_SIZE);
	uintn_t flags=irq_save();
	do{
		if(*(volatile uint64_t*)r->address!=UINT64_C(0x1122334455667788)||execute()!=42)r->errors++;
		(void)__atomic_fetch_add((uint64_t*)(r->address+2*PAGE_SIZE),1,__ATOMIC_SEQ_CST);
		r->samples++;
		/* The handshake follows actual access with IRQs masked. There is
		 * no lock, polling helper or interrupt in this entire reader loop. */
		__atomic_store_n(&r->ready,true,__ATOMIC_RELEASE);
	}while(!__atomic_load_n(&r->stop,__ATOMIC_ACQUIRE));
	r->masked=!irq_enabled();
	irq_restore(flags);
	return 0;
}

static void granularity(void){
	mmu_table*root=mmu_alloc_tbl();
	if(!check(root!=NULL,"allocate an isolated root for simulated BBML2 capabilities"))return;
	table_desc rw={0},rx={0};
	arm64_mmu_fill_block_flags(&rw,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
	arm64_mmu_fill_block_flags(&rx,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_ROX});
	uint64_t address=SIZE_1GB,physical=SIZE_4GB;
	arm64_mmu_test_bbml2(root,0);
	int created=arm64_mmu_map_atomic(root,VIRT_VMALLOC_START,physical,SIZE_2MB,&rw,false);
	uint8_t created_level=0;
	check(!created&&mmu_lookup_map_in(root,VIRT_VMALLOC_START,&created_level)&&created_level==3,
		"an unpublished mutable TTBR1 range already uses pages without the no-abort guarantee");
	int error=arm64_mmu_map_atomic(root,address,physical,SIZE_2MB,&rw,false);
	uint8_t level=0;
	table_desc*parent=mmu_lookup_map_in(root,address,&level);
	if(!check(!error&&parent&&level==2,"establish an unpublished block before testing live rules"))goto done;
	table_desc old=*parent;
	arm64_mmu_bbm_test_install(parent,record);
	invalid=updates=0;
	arm64_mmu_test_bbml2(root,0);
	error=arm64_mmu_map_atomic(root,address+PAGE_SIZE,physical+PAGE_SIZE,PAGE_SIZE,&rx,true);
	check(error==EBUSY&&parent->value==old.value&&!invalid&&!updates,
		"a live split without the no-abort guarantee returns EBUSY before publication");
	error=arm64_mmu_map_atomic(root,address,physical,SIZE_2MB,&rx,true);
	check(!error&&parent->type==TABLE_DESC_BLOCK&&!invalid&&updates==1,
		"permissions on an existing whole block need no split or no-abort feature");
	updates=0;
	arm64_mmu_test_bbml2(root,1);
	error=arm64_mmu_map_atomic(root,address+PAGE_SIZE,physical+PAGE_SIZE,PAGE_SIZE,&rx,true);
	check(!error&&parent->type==TABLE_DESC_TABLE&&!invalid&&updates==1,
		"simulated BBML2_NOABORT splits a live block without an invalid window");
	check(mmu_lookup_map_in(root,address+PAGE_SIZE,&level)&&level==3,
		"the successful split publishes page granularity");
	updates=0;
	error=arm64_mmu_map_atomic(root,address,physical,SIZE_2MB,&rw,true);
	check(!error&&parent->type==TABLE_DESC_BLOCK&&!invalid&&updates==1,
		"simulated BBML2_NOABORT collapses identical output pages without a break");
	old=*parent;
	updates=0;
	error=arm64_mmu_map_atomic(root,address,physical+SIZE_2MB,SIZE_2MB,&rw,true);
	check(error==EBUSY&&parent->value==old.value&&!invalid&&!updates,
		"BBML2_NOABORT never permits replacing live output addresses");
done:
	arm64_mmu_test_bbml2(NULL,0);
	arm64_mmu_bbm_test_install(NULL,NULL);
	mmu_free_tbl_rec(root,0);
}

static int run(void){
	unsigned cpus=0;
	for(unsigned i=1;i<CPU_MAX_COUNT;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)cpus++;
	if(!cpus)return ENOTSUP;
	passed=failed=invalid=updates=0;
	granularity();
	int binding=-1;
	if(task_get_cpu_binding(task_current(),&binding)||task_bind_cpu(task_current(),0))return EIO;
	selftest_wait_while(cpu_get_current()->index!=0)task_yield();
	page*backing=alloc_pages_flags(9,0);
	void*reservation=vmalloc(2*SIZE_2MB);
	bool mapped=false;
	task*workers[3]={0};
	live_reader readers[3]={0};
	unsigned count=0;
	uintn_t alias=round_up((uintn_t)reservation,SIZE_2MB);
	if(!check(backing&&reservation,"reserve an isolated live kernel alias and aligned backing"))goto done;
	uint8_t*data=page_to_virt(backing);
	memzero(data,SIZE_2MB);
	*(uint64_t*)data=UINT64_C(0x1122334455667788);
	uint32_t*code=(void*)(data+PAGE_SIZE);
	code[0]=UINT32_C(0x52800540); /* mov w0,#42 */
	code[1]=UINT32_C(0xd65f03c0); /* ret */
	cache_inv_ins(data,SIZE_2MB);
	asm volatile("ic ialluis; dsb ish; isb":::"memory");
	mmu_table*root=arm64_mmu_kernel_root();
	memory_map_flags rwx={.num=MEM_FLAG_RWX},rx={.num=MEM_FLAG_ROX};
	if(!check(!mmu_map_virt_to_phy(root,alias,page_to_phys(backing),3*PAGE_SIZE,MEM_KERNEL,rwx),
		"publish a mutable kernel mapping"))goto done;
	mapped=true;
	uint8_t level=0;
	table_desc*leaf=mmu_lookup_map_in(root,alias,&level);
	if(!check(leaf&&level==3,"a kernel mapping starts at page granularity without BBML2_NOABORT"))goto done;
	for(unsigned i=1;i<CPU_MAX_COUNT&&count<ARRAYLEN(workers);i++){
		if(!cpus_virt_map[i]||cpus_virt_map[i]->status!=CPU_RUNNING)continue;
		live_reader*r=&readers[count];
		r->address=alias;
		task*t=task_create_kernel_ex("mmu-live-reader",reader,r,16,false);
		if(!t)break;
		if(task_bind_cpu(t,i)||task_start(t)){task_free(t);break;}
		workers[count++]=t;
	}
	if(!check(count==MIN(cpus,ARRAYLEN(workers)),"start an IRQ-masked accessor on every peer CPU"))goto done;
	for(unsigned i=0;i<count;i++)selftest_wait_while(!__atomic_load_n(&readers[i].ready,__ATOMIC_ACQUIRE))task_yield();
	arm64_mmu_bbm_test_install(leaf,record);
	invalid=updates=0;
	bool changed=true;
	for(unsigned i=0;i<32;i++){
		if(mmu_map_virt_to_phy(root,alias,page_to_phys(backing),2*PAGE_SIZE,MEM_KERNEL,i&1?rwx:rx)){
			changed=false;
			break;
		}
	}
	arm64_mmu_bbm_test_install(NULL,NULL);
	check(changed&&updates==32&&!invalid,"32 live permission updates publish no invalid descriptor while IRQ-masked peers access");
	table_desc old=*leaf;
	check(mmu_map_virt_to_phy(root,alias,page_to_phys(backing)+PAGE_SIZE,PAGE_SIZE,MEM_KERNEL,rwx)==EBUSY&&leaf->value==old.value,
		"live page output replacement returns EBUSY and preserves its descriptor");
	check(mmu_map_virt_to_phy(root,alias,page_to_phys(backing),PAGE_SIZE,MEM_MMIO,rwx)==EBUSY&&leaf->value==old.value,
		"live memory-type replacement returns EBUSY and preserves its descriptor");
done:
	arm64_mmu_bbm_test_install(NULL,NULL);
	for(unsigned i=0;i<count;i++)__atomic_store_n(&readers[i].stop,true,__ATOMIC_RELEASE);
	bool valid=count>0;
	for(unsigned i=0;i<count;i++){
		int code=-1;
		if(selftest_task_join(workers[i],&code)||code||readers[i].errors||!readers[i].samples||!readers[i].masked)valid=false;
		log_info("live reader %u: %u accesses, %u errors, IRQ masked=%u",i,readers[i].samples,readers[i].errors,readers[i].masked);
	}
	check(valid,"all IRQ-masked peers finish data, fetch and atomic loops without faults or bad values");
	if(mapped)check(!mmu_unmap_virt(arm64_mmu_kernel_root(),alias,3*PAGE_SIZE),"unmap the alias after all readers stop");
	if(reservation)vfree(reservation);
	if(backing)free_pages(backing,9);
	(void)task_bind_cpu(task_current(),binding);
	log_info("ARM64 MMU live self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mmu_live,"arm64-mmu-live",
	"Live SMP kernel permission updates without break-before-make",run,SELFTEST_ALLOW_ENOTSUP);
