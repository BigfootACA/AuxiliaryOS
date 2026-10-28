#define TAG "riscv-tlb-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<mmu.h>
#include<platform.h>
#include<irqflags.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/page.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/context.h>
#include<kernel/tests/selftest.h>

#define TEST_VA (16ULL*SIZE_1GB)
#define TEST_ORDER 9
#define TEST_WORD (SIZE_2MB/2/sizeof(uint64_t))

extern uint64_t riscv_tlb_probe(uintn_t address);
extern char riscv_tlb_probe_load[],riscv_tlb_probe_return[];

static struct{
	mmu_table*root;
	unsigned phase,stop,errors;
	unsigned ready[ARRAYLEN(cpus_virt_map)],done[ARRAYLEN(cpus_virt_map)];
	uint64_t expected[3];
}test;

bool riscv_tlb_test_fault(cpu_context*context){
	if(context->riscv.scause!=13||
		context->riscv.pc!=(uintn_t)riscv_tlb_probe_load)return false;
	context->riscv.gregs[10]=UINT64_MAX;
	context->riscv.pc=(uintn_t)riscv_tlb_probe_return;
	return true;
}

static int reader(void*argument){
	cpu*processor=argument;
	unsigned last=0;
	uintn_t flags=arch_local_irq_save();
	arch_mmu_activate(test.root);
	__atomic_store_n(&test.ready[processor->index],1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&test.stop,__ATOMIC_ACQUIRE)){
		unsigned phase=__atomic_load_n(&test.phase,__ATOMIC_ACQUIRE);
		if(!phase||phase==last){cpu_relax();continue;}
		uint64_t values[]={
			riscv_tlb_probe(TEST_VA),
			riscv_tlb_probe(TEST_VA+SIZE_2MB/2),
			riscv_tlb_probe(TEST_VA+SIZE_2MB-PAGE_SIZE),
		};
		for(size_t index=0;index<ARRAYLEN(values);index++)
			if(values[index]!=test.expected[index])
				__atomic_add_fetch(&test.errors,1,__ATOMIC_RELAXED);
		last=phase;
		__atomic_store_n(&test.done[processor->index],phase,__ATOMIC_RELEASE);
	}
	arch_mmu_deactivate();
	__atomic_store_n(&test.ready[processor->index],2,__ATOMIC_RELEASE);
	arch_local_irq_restore(flags);
	return 0;
}

static void wait_for(unsigned*value,unsigned wanted){
	uint64_t deadline=arm_read_cntpct()+arm_read_cntfrq()*10;
	while(__atomic_load_n(value,__ATOMIC_ACQUIRE)!=wanted){
		PANIC_IF(arm_read_cntpct()>deadline,"RISC-V TLB reader timed out");
		cpu_relax();
	}
}

static void verify(unsigned phase,uint64_t first,uint64_t middle,uint64_t last){
	test.expected[0]=first,test.expected[1]=middle,test.expected[2]=last;
	__atomic_store_n(&test.phase,phase,__ATOMIC_RELEASE);
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++)
		if(test.ready[index])wait_for(&test.done[index],phase);
}

static int run(void){
	cpu*current=cpu_get_current();
	unsigned readers=0;
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(processor&&processor!=current&&processor->status==CPU_RUNNING)readers++;
	}
	if(!readers)return ENODEV;
	page*block=alloc_pages(TEST_ORDER);
	page*replacement=alloc_pages(0);
	test.root=mmu_alloc_tbl();
	PANIC_IF(!block||!replacement||!test.root,"RISC-V TLB test allocation failed");
	uint64_t*data=page_to_virt(block);
	data[0]=0x12345678;
	data[TEST_WORD]=0x23456789;
	data[(SIZE_2MB-PAGE_SIZE)/sizeof(*data)]=0x3456789a;
	*(uint64_t*)page_to_virt(replacement)=0x456789ab;
	memory_map_flags rw={.num=MEM_FLAG_RW};
	PANIC_IF(mmu_map_virt_to_phy(test.root,TEST_VA,page_to_phys(block),
		SIZE_2MB,MEM_KERNEL,rw),"RISC-V TLB block map failed");
	int binding=-1;
	PANIC_IF(task_get_cpu_binding(task_current(),&binding)||
		task_bind_cpu(task_current(),current->index),"RISC-V TLB writer binding failed");
	uintn_t flags=arch_local_irq_save();
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(!processor||processor==current||processor->status!=CPU_RUNNING)continue;
		runnable_t*empty=NULL;
		PANIC_IF(!__atomic_compare_exchange_n(&processor->todo,&empty,reader,false,
			__ATOMIC_RELEASE,__ATOMIC_RELAXED),"RISC-V TLB reader CPU busy");
	}
	cpu_send();
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(processor&&processor!=current&&processor->status==CPU_RUNNING)
			wait_for(&test.ready[index],1);
	}
	verify(1,0x12345678,0x23456789,0x3456789a);
	PANIC_IF(mmu_unmap_virt(test.root,TEST_VA+SIZE_2MB/2,PAGE_SIZE),
		"RISC-V TLB split unmap failed");
	verify(2,0x12345678,UINT64_MAX,0x3456789a);
	PANIC_IF(mmu_map_virt_to_phy(test.root,TEST_VA+SIZE_2MB/2,
		page_to_phys(replacement),PAGE_SIZE,MEM_KERNEL,rw),"RISC-V TLB remap failed");
	verify(3,0x12345678,0x456789ab,0x3456789a);
	PANIC_IF(mmu_unmap_virt(test.root,TEST_VA,SIZE_2MB),"RISC-V TLB full unmap failed");
	verify(4,UINT64_MAX,UINT64_MAX,UINT64_MAX);
	__atomic_store_n(&test.stop,1,__ATOMIC_RELEASE);
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++)
		if(test.ready[index])wait_for(&test.ready[index],2);
	arch_local_irq_restore(flags);
	PANIC_IF(task_bind_cpu(task_current(),binding),"RISC-V TLB writer restore failed");
	mmu_free_tbl_rec(test.root,MMU_ROOT_LEVEL);
	free_pages(block,TEST_ORDER);
	free_page(replacement);
	log_info("RISC-V TLB shootdown self test: %u remote harts, 4 phases, %u stale translations",
		readers,test.errors);
	return test.errors?EIO:0;
}

REGISTER_SELFTEST(riscv_tlb,"riscv-tlb","mm_selftest",
	"RISC-V remote TLB shootdown self test",run,SELFTEST_ALLOW_ENODEV);
