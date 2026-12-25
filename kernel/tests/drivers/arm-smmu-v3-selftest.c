// SPDX-License-Identifier: GPL-2.0-only
#include"../../drivers/soc/iommu/arm-smmu-v3/arm-smmu-v3.h"
#include<kernel/core/of.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>

extern const unsigned char _binary_glymur_mainline_dtb_start[];
extern const unsigned char _binary_glymur_mainline_dtb_end[];
extern const unsigned char _binary_sc8280xp_mainline_dtb_start[];
extern const unsigned char _binary_sc8280xp_mainline_dtb_end[];

typedef struct smmuv3_test_fixture{
	uint32_t regs[SMMUV3_REG_SIZE/sizeof(uint32_t)];
	uint32_t page1[0x1000U/sizeof(uint32_t)];
	smmuv3_hw*hw;
	void*allocations[16];
	dma_addr_t next_dma;
	dma_addr_t tracked_ste_dma;
	char events[32];
	unsigned active_allocations;
	unsigned frees;
	unsigned event_count;
	bool inject_illegal;
	bool advance_error;
	bool stall_sync_once;
}smmuv3_test_fixture;

static smmuv3_test_fixture smmuv3_test;
_Alignas(8) static uint8_t smmuv3_test_fdt[16384];

static uint32_t smmuv3_test_read32(void*context,uint32_t reg){
	smmuv3_test_fixture*test=context;
	uint32_t*registers;
	if(reg>=0x10000U&&reg<0x11000U)
		registers=test->page1+(reg-0x10000U)/sizeof(uint32_t);
	else if(reg<SMMUV3_REG_SIZE)
		registers=test->regs+reg/sizeof(uint32_t);
	else return 0;
	if(reg==SMMUV3_CMDQ_CONS&&test->inject_illegal){
		test->inject_illegal=false;
		return *registers|(SMMUV3_CMDQ_ERR_ILLEGAL<<24);
	}
	return *registers;
}

static void smmuv3_test_trace(smmuv3_test_fixture*test,char event){
	if(test->event_count<ARRAY_SIZE(test->events))
		test->events[test->event_count++]=event;
}

static void smmuv3_test_write32(void*context,uint32_t reg,uint32_t value){
	smmuv3_test_fixture*test=context;
	uint32_t*registers;
	if(reg>=0x10000U&&reg<0x11000U)
		registers=test->page1+(reg-0x10000U)/sizeof(uint32_t);
	else if(reg<SMMUV3_REG_SIZE)
		registers=test->regs+reg/sizeof(uint32_t);
	else return;
	if(reg==SMMUV3_CMDQ_PROD&&test->hw&&test->hw->cmdq.base){
		smmuv3_queue*queue=&test->hw->cmdq;
		uint32_t entries=smmuv3_queue_entries(queue);
		uint32_t producer=test->regs[SMMUV3_CMDQ_PROD/sizeof(uint32_t)];
		uint64_t*entry=queue->base+(producer&(entries-1U))*queue->entry_dwords;
		uint32_t opcode=(uint32_t)(entry[0]&0xffU);
		if(opcode==SMMUV3_CMDQ_OP_CFGI_STE)smmuv3_test_trace(test,'C');
		if(opcode==SMMUV3_CMDQ_OP_SYNC){
			if(test->stall_sync_once){
				test->stall_sync_once=false;
				*registers=value;
				return;
			}
		}
		*registers=value;
		test->regs[SMMUV3_CMDQ_CONS/sizeof(uint32_t)]=value;
		return;
	}
	*registers=value;
	if(reg==SMMUV3_GERRORN&&test->advance_error&&test->hw){
		smmuv3_queue*queue=&test->hw->cmdq;
		uint32_t*consumer=test->regs+SMMUV3_CMDQ_CONS/sizeof(uint32_t);
		*consumer=smmuv3_queue_advance(queue,*consumer&smmuv3_queue_mask(queue));
		test->advance_error=false;
	}
}

static void smmuv3_test_write64(void*context,uint32_t reg,uint64_t value){
	(void)context;
	(void)reg;
	(void)value;
}

static int smmuv3_test_dma_alloc(
	void*context,size_t size,void**cpu,dma_addr_t*dma
){
	smmuv3_test_fixture*test=context;
	size_t rounded;
	if(test->active_allocations>=ARRAY_SIZE(test->allocations))return ENOMEM;
	if(size>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	rounded=(size+PAGE_SIZE-1U)&~(PAGE_SIZE-1U);
	if(!(*cpu=mm_mem_alloc_align(PAGE_SIZE,rounded)))return errno?:ENOMEM;
	*dma=test->next_dma;
	test->next_dma+=rounded;
	for(unsigned index=0;index<ARRAY_SIZE(test->allocations);index++)
		if(!test->allocations[index]){
			test->allocations[index]=*cpu;
			test->active_allocations++;
			return 0;
		}
	mm_mem_free(*cpu);
	*cpu=NULL;
	return ENOMEM;
}

static void smmuv3_test_dma_free(
	void*context,size_t size,void*cpu,dma_addr_t dma
){
	smmuv3_test_fixture*test=context;
	(void)size;
	(void)dma;
	for(unsigned index=0;index<ARRAY_SIZE(test->allocations);index++)
		if(test->allocations[index]==cpu){
			test->allocations[index]=NULL;
			test->active_allocations--;
			test->frees++;
			mm_mem_free(cpu);
			return;
		}
}

static void smmuv3_test_dma_sync(
	void*context,dma_addr_t dma,size_t size,dma_direction direction,
	bool for_cpu
){
	smmuv3_test_fixture*test=context;
	(void)direction;
	if(!for_cpu&&dma==test->tracked_ste_dma){
		if(size==sizeof(uint64_t))smmuv3_test_trace(test,'I');
		else if(size==SMMUV3_STE_SIZE)smmuv3_test_trace(test,'F');
	}
}

static const smmuv3_test_ops smmuv3_test_backend={
	.read32=smmuv3_test_read32,
	.write32=smmuv3_test_write32,
	.write64=smmuv3_test_write64,
	.dma_alloc=smmuv3_test_dma_alloc,
	.dma_free=smmuv3_test_dma_free,
	.dma_sync=smmuv3_test_dma_sync,
};

static void smmuv3_test_init(
	smmuv3_test_fixture*test,smmuv3_hw*hw,device*dev
){
	memzero(test,sizeof(*test));
	memzero(hw,sizeof(*hw));
	memzero(dev,sizeof(*dev));
	test->hw=hw;
	test->next_dma=0x10000000U;
	hw->dev=dev;
	hw->base=(uint8_t*)test->regs;
	hw->page1=(uint8_t*)test->page1;
	hw->size=0x20000U;
	hw->page1_offset=0x10000U;
	hw->test_ops=&smmuv3_test_backend;
	hw->test_context=test;
	spinlock_init(&hw->cmd_lock);
	spinlock_init(&hw->evt_lock);
	mutex_init(&hw->lock,"smmuv3-test");
}

static int smmuv3_test_fixture_tree(fdt*tree,const unsigned char*start,const unsigned char*end){
	if(!tree||!start||!end||(uintptr_t)end<=(uintptr_t)start)return EINVAL;
	*tree=(fdt)start;
	return fdt_check_header(*tree)?EINVAL:0;
}

static int smmuv3_test_reg_size(fdt tree,int node,uint64_t*size){
	const fdt32_t*reg;
	int length;
	if(!size||!(reg=fdt_getprop(tree,node,"reg",&length))||
		length!=4*(int)sizeof(*reg))return EINVAL;
	*size=fdt32_to_cpu(reg[3]);
	return 0;
}

static int smmuv3_test_dt(void){
	fdt glymur,sc8280xp;
	unsigned indices[2],count;
	uint64_t size;
	size_t page1;
	bool combined,coherent;
	int node,r;
	if(smmuv3_test_fixture_tree(
		&glymur,_binary_glymur_mainline_dtb_start,
		_binary_glymur_mainline_dtb_end
	))return EINVAL;
	if(smmuv3_test_fixture_tree(
		&sc8280xp,_binary_sc8280xp_mainline_dtb_start,
		_binary_sc8280xp_mainline_dtb_end
	))return EINVAL;
	node=of_path_offset(glymur,"/pcie-smmu@15480000");
	if(node<0||smmuv3_test_reg_size(glymur,node,&size)||size!=0x20000U)return EINVAL;
	if(smmuv3_page1_layout(size,false,&page1)||page1!=0x10000U)return EINVAL;
	if(smmuv3_irq_layout(glymur,node,indices,&count,&combined)||
		count!=2U||combined||indices[0]!=0U||indices[1]!=2U)return EINVAL;
	coherent=fdt_getprop(glymur,node,"dma-coherent",NULL)!=NULL;
	if(!coherent||smmuv3_cr1_config()!=
		(SMMUV3_CR1_TABLE_SH_ISH|SMMUV3_CR1_TABLE_OC_WB|
		SMMUV3_CR1_TABLE_IC_WB|SMMUV3_CR1_QUEUE_SH_ISH|
		SMMUV3_CR1_QUEUE_OC_WB|SMMUV3_CR1_QUEUE_IC_WB))return EINVAL;
	node=of_path_offset(sc8280xp,"/pcie-smmu@14f80000");
	if(node<0||smmuv3_test_reg_size(sc8280xp,node,&size)||size!=0x80000U)return EINVAL;
	if(smmuv3_page1_layout(size,false,&page1)||page1!=0x10000U)return EINVAL;
	if(fdt_stringlist_search(sc8280xp,node,"status","reserved")<0)return EINVAL;
	if(!smmuv3_sid_bits_valid(1U)||!smmuv3_sid_bits_valid(25U)||
		smmuv3_sid_bits_valid(0U)||
		smmuv3_sid_bits_valid(26U))return EINVAL;
	if(smmuv3_page1_layout(0x10000U+SMMUV3_REG_SIZE-1U,false,&page1)!=ERANGE||
		smmuv3_page1_layout(SMMUV3_REG_SIZE,true,&page1)||page1)return EINVAL;
	if(fdt_open_into(glymur,smmuv3_test_fdt,sizeof(smmuv3_test_fdt)))return EIO;
	node=of_path_offset(smmuv3_test_fdt,"/pcie-smmu@15480000");
	if(node<0)return EIO;
	{
		static const char invalid_names[]="eventq\0eventq\0";
		if(fdt_setprop(
			smmuv3_test_fdt,node,"interrupt-names",invalid_names,
			sizeof(invalid_names)
		))return EIO;
	}
	r=smmuv3_irq_layout(smmuv3_test_fdt,node,indices,&count,&combined);
	return r==EINVAL?0:EINVAL;
}

static int smmuv3_test_queue_math(void){
	smmuv3_queue queue={.log2_entries=2U};
	if(smmuv3_queue_entries(&queue)!=4U||smmuv3_queue_mask(&queue)!=7U)return EINVAL;
	if(smmuv3_queue_advance(&queue,7U)!=0U)return EINVAL;
	if(!smmuv3_queue_full(&queue,4U,0U)||smmuv3_queue_empty(3U,2U))return EINVAL;
	if(!smmuv3_queue_empty(5U,5U)||smmuv3_queue_full(&queue,5U,5U))return EINVAL;
	if(!smmuv3_queue_overflowed(0U, SMMUV3_Q_OVERFLOW)||
		smmuv3_queue_overflowed(0U,1U))return EINVAL;
	return 0;
}

static int smmuv3_test_stream_table(void){
	device dev={0};
	smmuv3_hw hw;
	smmuv3_domain domain={0};
	uint64_t*ste;
	uint32_t sid=0x101U;
	int r=EIO;
	smmuv3_test_init(&smmuv3_test,&hw,&dev);
	hw.sid_bits=9U;
	hw.two_level_supported=true;
	if(smmuv3_alloc_stream_table(&hw)||
		smmuv3_queue_alloc(&hw,&hw.cmdq,2U,SMMUV3_CMDQ_ENT_DWORDS))goto out;
	if(!hw.two_level||hw.l1_count!=2U||hw.stream_table[0]||hw.stream_table[1])goto out;
	if(!(ste=smmuv3_test_get_ste(&hw,sid))||!hw.l2_tables[1]||hw.stream_table[0])goto out;
	if(!(ste[0]&SMMUV3_STE_VALID)||
		(ste[0]&SMMUV3_STE_CFG_MASK)!=SMMUV3_STE_CFG_ABORT)goto out;
	if(!hw.stream_table[1]||hw.stream_table[1]!=
		((hw.l2_tables[1]->dma&SMMUV3_L1_ADDR_MASK)|SMMUV3_L1_SPAN))goto out;
	domain.hw=&hw;
	domain.context_dma=0x76543000U;
	smmuv3_test.tracked_ste_dma=hw.l2_tables[1]->dma+SMMUV3_STE_SIZE;
	smmuv3_test.event_count=0;
	if(smmuv3_test_set_stream(&domain,sid))goto out;
	if(smmuv3_test.event_count<4U||smmuv3_test.events[0]!='I'||
		smmuv3_test.events[1]!='C'||smmuv3_test.events[2]!='F'||
		smmuv3_test.events[3]!='C')goto out;
	if(!(ste[0]&SMMUV3_STE_VALID)||
		(ste[0]&SMMUV3_STE_CFG_MASK)!=SMMUV3_STE_CFG_S1||
		ste[1]!=(SMMUV3_STE_S1DSS_SSID0|SMMUV3_STE_S1CIR_WBRA|
		SMMUV3_STE_S1COR_WBRA|SMMUV3_STE_S1CSH_ISH))goto out;
	if(smmuv3_test_put_stream(&hw,sid)||
		(ste[0]&SMMUV3_STE_CFG_MASK)!=SMMUV3_STE_CFG_ABORT)goto out;
	r=0;
out:
	(void)smmuv3_test_put_stream(&hw,sid);
	smmuv3_queue_free(&hw,&hw.cmdq);
	smmuv3_free_stream_table(&hw);
	if(smmuv3_test.active_allocations)r=EIO;
	return r;
}

static int smmuv3_test_cmdq_recovery(void){
	device dev={0};
	smmuv3_hw hw;
	uint64_t*entry;
	int r=EIO;
	smmuv3_test_init(&smmuv3_test,&hw,&dev);
	if(smmuv3_queue_alloc(&hw,&hw.cmdq,2U,SMMUV3_CMDQ_ENT_DWORDS))goto out;
	hw.cmdq.producer=1U;
	smmuv3_test.regs[SMMUV3_CMDQ_PROD/sizeof(uint32_t)]=1U;
	smmuv3_test.regs[SMMUV3_GERROR/sizeof(uint32_t)]=SMMUV3_GERROR_CMDQ_ERR;
	smmuv3_test.inject_illegal=true;
	smmuv3_test.advance_error=true;
	if(smmuv3_command(&hw,0xabcU,0,false))goto out;
	entry=hw.cmdq.base;
	if((entry[0]&0xffU)!=SMMUV3_CMDQ_OP_SYNC||entry[2]!=0xabcU||
		smmuv3_test.regs[SMMUV3_CMDQ_CONS/sizeof(uint32_t)]!=2U||
		hw.cmdq.producer!=2U)goto out;
	r=0;
out:
	smmuv3_queue_free(&hw,&hw.cmdq);
	if(smmuv3_test.active_allocations)r=EIO;
	return r;
}

/* A command error's interrupt: with the queue free it recovers it, else it leaves that to who has it. */
static int smmuv3_test_error_interrupt(void){
	device dev={0};
	smmuv3_hw hw;
	uint32_t*consumer=smmuv3_test.regs+SMMUV3_CMDQ_CONS/sizeof(uint32_t);
	uint32_t*error=smmuv3_test.regs+SMMUV3_GERROR/sizeof(uint32_t);
	int r=EIO;
	smmuv3_test_init(&smmuv3_test,&hw,&dev);
	if(smmuv3_queue_alloc(&hw,&hw.cmdq,2U,SMMUV3_CMDQ_ENT_DWORDS))goto out;
	hw.cmdq.producer=1U;
	smmuv3_test.regs[SMMUV3_CMDQ_PROD/sizeof(uint32_t)]=1U;
	*error=SMMUV3_GERROR_CMDQ_ERR;
	smmuv3_test.inject_illegal=true;
	smmuv3_test.advance_error=true;
	if(!smmuv3_irq(0,&hw)||*consumer!=1U)goto out;
	/* Taken here as someone else would: it has to have been given back. */
	if(spinlock_trylock(&hw.cmd_lock))goto out;
	*error=0;
	if(!smmuv3_irq(0,&hw)||*consumer!=1U||!spinlock_trylock(&hw.cmd_lock))goto out;
	spinlock_unlock(&hw.cmd_lock);
	r=0;
out:
	smmuv3_queue_free(&hw,&hw.cmdq);
	if(smmuv3_test.active_allocations)r=EIO;
	return r;
}

static int smmuv3_test_pending_unmap(void){
	device dev={0};
	smmuv3_hw hw;
	smmuv3_domain domain={0};
	smmuv3_domain partial={0};
	uint64_t iova=0x4000U;
	size_t done;
	unsigned stage=0;
	int r=EIO;
	smmuv3_test_init(&smmuv3_test,&hw,&dev);
	if(smmuv3_queue_alloc(&hw,&hw.cmdq,3U,SMMUV3_CMDQ_ENT_DWORDS))goto out;
	stage=1;
	if(arm_lpae_pgtable_init(
		&domain.table,&dev,48U,UINT64_C(0x0000ffffffffffff)
	))goto out;
	stage=2;
	domain.hw=&hw;
	domain.asid=1U;
	domain.attach_refs=1U;
	domain.core.private=&domain;
	if(arm_lpae_map(
		&domain.table,iova,0x8000U,2U*PAGE_SIZE,IOMMU_READ|IOMMU_WRITE
	))goto destroy_table;
	stage=3;
	if(arm_lpae_unmap(&domain.table,iova,PAGE_SIZE)!=PAGE_SIZE||
		smmuv3_unmap_pending_begin(
			&domain,iova,2U*PAGE_SIZE,PAGE_SIZE
		))goto destroy_table;
	stage=4;
	if(smmuv3_ops.map(&domain.core,iova,0x9000U,PAGE_SIZE,IOMMU_READ)!=EBUSY)goto destroy_table;
	stage=5;
	if(smmuv3_ops.detach_dev(&domain.core,&dev)!=EBUSY)goto destroy_table;
	stage=6;
	hw.shared_domain=&domain;
	domain.attach_refs=0;
	smmuv3_ops.domain_free(&domain.core);
	if(hw.shared_domain!=&domain)goto destroy_table;
	stage=7;
	domain.attach_refs=1U;
	done=smmuv3_ops.unmap(&domain.core,iova+PAGE_SIZE,PAGE_SIZE);
	if(done!=PAGE_SIZE||domain.unmap_done){
		log_error("partial retry returned %#zx, retained %#zx",done,
			domain.unmap_done);
		goto destroy_table;
	}
	stage=8;
	done=smmuv3_ops.unmap(&domain.core,iova,PAGE_SIZE);
	if(done||domain.unmap_done||
		arm_lpae_iova_to_phys(&domain.table,iova)!=UINT64_MAX)goto destroy_table;
	stage=9;
	if(smmuv3_ops.unmap(&domain.core,iova,PAGE_SIZE))goto destroy_table;
	stage=10;
	if(smmuv3_unmap_pending_begin(
		&partial,iova,2U*PAGE_SIZE,PAGE_SIZE
	)||smmuv3_unmap_pending_begin(
		&partial,iova+PAGE_SIZE,PAGE_SIZE,PAGE_SIZE
	)!=EBUSY||smmuv3_unmap_pending_finish(&partial,ETIMEDOUT)||
		smmuv3_unmap_pending_finish(&partial,0)!=PAGE_SIZE||
		smmuv3_unmap_pending_finish(&partial,0))goto destroy_table;
	r=0;
destroy_table:
	arm_lpae_pgtable_destroy(&domain.table);
out:
	if(r)log_error("pending unmap test failed at stage %u",stage);
	smmuv3_queue_free(&hw,&hw.cmdq);
	if(smmuv3_test.active_allocations)r=EIO;
	return r;
}

static int smmuv3_test_stop_retains_queues(void){
	device dev={0};
	smmuv3_hw hw;
	uint64_t queue_memory[8],table_memory[8];
	smmuv3_test_init(&smmuv3_test,&hw,&dev);
	hw.cmdq.base=queue_memory;
	hw.stream_table=table_memory;
	smmuv3_test.regs[SMMUV3_IRQ_CTRLACK/sizeof(uint32_t)]=1U;
	smmuv3_test.regs[SMMUV3_CR0ACK/sizeof(uint32_t)]=1U;
	if(smmuv3_hw_disable(&hw)!=ETIMEDOUT)return EINVAL;
	if(hw.cmdq.base!=queue_memory||hw.stream_table!=table_memory)return EINVAL;
	return 0;
}

static int smmuv3_test_virtio_dma(void){
	device*smmu_dev=device_find_by_driver_id("arm-smmu-v3");
	smmuv3_hw*hw=smmu_dev?smmu_dev->data:NULL;
	hwrng_device*rng=hwrng_get("virtio-rng");
	uint8_t bytes[32];
	bool attached=false;
	bool nonzero=false;
	int r;
	if(!hw||!rng||!rng->dev)return ENODEV;
	if((r=smmuv3_lock(hw))!=0)return r;
	for(smmuv3_attachment*at=hw->attachments;at;at=at->next)
		if(at->consumer==rng->dev){
			attached=true;
			break;
		}
	mutex_unlock(&hw->lock);
	if(!attached)return ENODEV;
	if((r=hwrng_read(rng,bytes,sizeof(bytes)))!=0)return r;
	for(size_t index=0;index<sizeof(bytes);index++)
		nonzero|=bytes[index]!=0;
	if(!nonzero)return EIO;
	log_debug("ARM SMMUv3 virtio-rng attached and transferred %zu bytes",sizeof(bytes));
	return 0;
}

static int arm_smmu_v3_selftest(void){
	unsigned passed=0,failed=0;
#define CHECK(expression,message) do{ \
	if((expression)==0){log_debug("PASS: %s",message);passed++;} \
	else{log_error("FAIL: %s",message);failed++;} \
}while(0)
	CHECK(smmuv3_test_dt(),"resource windows, named IRQs, coherency and SID widths");
	CHECK(smmuv3_test_queue_math(),"queue wrap, full/empty state and overflow phase");
	CHECK(smmuv3_test_cmdq_recovery(),"illegal command replacement advances the queue");
	CHECK(smmuv3_test_error_interrupt(),"a command error's interrupt takes and returns the queue");
	CHECK(smmuv3_test_stream_table(),"sparse two-level tables and STE replacement ordering");
	CHECK(smmuv3_test_pending_unmap(),"failed TLB sync retries from partial unmap progress");
	CHECK(smmuv3_test_stop_retains_queues(),"stop failure retains queue and table memory");
	if(device_find_by_driver_id("arm-smmu-v3"))
		CHECK(smmuv3_test_virtio_dma(),"SMMUv3 virtio RNG DMA succeeds");
	else
		log_info("SKIP: SMMUv3 virtio RNG check has no device");
	log_info("=== ARM SMMUv3 self test: %u passed, %u failed ===",passed,failed);
#undef CHECK
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu_v3,"arm-smmu-v3",
	"ARM SMMUv3 resource, queue and invalidation self test",
	arm_smmu_v3_selftest,SELFTEST_DEFAULT);
