/* SPDX-License-Identifier: GPL-2.0 */
/* Command queue descriptor layout, tag and doorbell state machine. */
#include<defines.h>
#include<string.h>
#include<stdlib.h>
#include"../../drivers/storage/mmc/cqhci/cqhci.h"
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>

#define CQHCI_TEST_REGS 0x1000U
#define CQHCI_TEST_STORAGE 4096U

typedef struct cqhci_test{
	uint8_t registers[CQHCI_TEST_REGS];
	uint8_t desc_storage[CQHCI_TEST_STORAGE];
	uint8_t trans_storage[CQHCI_TEST_STORAGE];
	device device;
	cqhci_host host;
	unsigned alloc_fail;
	unsigned allocs,frees;
	unsigned passed,failed;
}cqhci_test;

static void cqhci_test_free(cqhci_host*h,size_t size,void*ptr,dma_addr_t dma){
	cqhci_test*t=h->dev->data;
	(void)size;(void)ptr;(void)dma;
	t->frees++;
}

static void*cqhci_test_alloc(cqhci_host*h,size_t size,dma_addr_t*dma){
	cqhci_test*t=h->dev->data;
	unsigned index=++t->allocs;
	(void)size;
	if(t->alloc_fail==index)return NULL;
	*dma=index==1U?0x71000000ULL:0x71001000ULL;
	return index==1U?t->desc_storage:t->trans_storage;
}

/* Model the controller clearing CLEAR_ALL_TASKS by itself. */
static void cqhci_test_write(cqhci_host*h,unsigned offset,uint32_t value){
	if(offset==CQHCI_CTL)value&=~CQHCI_CTL_CLEAR_ALL_TASKS;
	mmio_write32(h->base+offset,value);
}

static const cqhci_ops cqhci_test_ops={
	.alloc=cqhci_test_alloc,.free=cqhci_test_free,
	.write=cqhci_test_write,
};

static bool cqhci_check(cqhci_test*t,bool ok,const char*what){
	if(ok)t->passed++;
	else t->failed++,log_error("FAIL: %s",what);
	return ok;
}

static int cqhci_test_start(cqhci_test*t,const cqhci_config*cfg,uint32_t caps){
	memzero(t->registers,sizeof(t->registers));
	memzero(t->desc_storage,sizeof(t->desc_storage));
	memzero(t->trans_storage,sizeof(t->trans_storage));
	t->device=(device){.data=t};
	t->allocs=t->frees=0;
	t->registers[CQHCI_CAP]=caps;
	return cqhci_init(&t->host,&t->device,t->registers,sizeof(t->registers),
			  cfg,&cqhci_test_ops);
}

static uint32_t cqhci_word(const uint8_t*p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t cqhci_wide(const uint8_t*p){uint64_t v;memcpy(&v,p,8);return v;}

static void cqhci_test_layout(cqhci_test*t){
	cqhci_config cfg={.slots=CQHCI_MAX_SLOTS,.depth=8,.max_segs=4,
			  .dma64=true};
	uint8_t*link;
	unsigned tags[CQHCI_MAX_SLOTS];
	unsigned tag,count=0,reused=0xffffffffU;

	cqhci_check(t,!cqhci_test_start(t,&cfg,CQHCI_CAP_TASK_DESC_SZ_128),
		    "allocate a 128-bit task descriptor table");
	cqhci_check(t,t->host.task_desc_len==16U&&t->host.link_desc_len==16U&&
		    t->host.trans_desc_len==16U&&t->host.slot_sz==32U&&
		    t->host.trans_size==16U*4U*8U,
		    "size the descriptor tables for 64-bit DMA");
	cqhci_check(t,cqhci_word(t->registers+CQHCI_TDLBA)==0x71000000U&&
		    cqhci_word(t->registers+CQHCI_TDLBAU)==0U,
		    "program the task list base");

	link=cqhci_task_desc(&t->host,0)+t->host.task_desc_len;
	cqhci_check(t,link[0]==0x31U&&cqhci_wide(link+4)==cqhci_trans_dma(&t->host,0),
		    "link the first slot to its transfer descriptor");
	link=cqhci_task_desc(&t->host,3)+t->host.task_desc_len;
	cqhci_check(t,cqhci_wide(link+4)==cqhci_trans_dma(&t->host,3)&&
		    cqhci_trans_dma(&t->host,3)==0x71001000U+3U*16U*4U,
		    "link each slot to its own transfer segment");

	cqhci_check(t,!cqhci_enable(&t->host,true),
		    "enable the command queue with direct commands");
	cqhci_check(t,(cqhci_word(t->registers+CQHCI_CFG)&
		       (CQHCI_CFG_ENABLE|CQHCI_CFG_TASK_DESC_SZ|CQHCI_CFG_DCMD))==
		    (CQHCI_CFG_ENABLE|CQHCI_CFG_TASK_DESC_SZ|CQHCI_CFG_DCMD),
		    "program 128-bit descriptors and DCMD support");

	while(!cqhci_tag_alloc(&t->host,(void*)(uintptr_t)(count+1),&tag)){
		tags[count++]=tag;
		if(count>=CQHCI_MAX_SLOTS)break;
	}
	cqhci_check(t,count==CQHCI_MAX_SLOTS-1U,
		    "hold every tag except the direct command slot");
	for(unsigned i=0;i<count;i++)
		if(tags[i]==CQHCI_DCMD_SLOT)count=0;
	cqhci_check(t,count==CQHCI_MAX_SLOTS-1U,
		    "never allocate the direct command slot as a data tag");
	cqhci_check(t,cqhci_tag_alloc(&t->host,NULL,&tag)==EBUSY,
		    "report tag exhaustion");
	cqhci_tag_free(&t->host,tags[5]);
	cqhci_check(t,!cqhci_tag_alloc(&t->host,NULL,&tag)&&tag==tags[5],
		    "reuse the first released tag");
	reused=tag;
	cqhci_check(t,cqhci_prepare_transfer(&t->host,tags[0],NULL,0,0,0,0,0)==EINVAL,
		    "reject a transfer without segments");
	for(unsigned i=0;i<count;i++)cqhci_tag_free(&t->host,tags[i]);
	cqhci_tag_free(&t->host,reused);
	cqhci_disable(&t->host);

	cfg.short_trans_desc=true;
	cqhci_check(t,!cqhci_test_start(t,&cfg,0)&&
		    t->host.trans_desc_len==12U&&t->host.link_desc_len==16U&&
		    t->host.slot_sz==24U&&t->host.trans_size==12U*4U*8U,
		    "size the legacy 12-byte transfer descriptors");
	link=cqhci_task_desc(&t->host,1)+t->host.task_desc_len;
	cqhci_check(t,cqhci_wide(link+4)==cqhci_trans_dma(&t->host,1)&&
		    cqhci_trans_dma(&t->host,1)==0x71001000U+12U*4U,
		    "address short transfer descriptors by their real stride");
	cqhci_release(&t->host);
}

static void cqhci_test_descriptors(cqhci_test*t){
	cqhci_config cfg={.slots=8,.depth=4,.max_segs=2,.dma64=true};
	const cqhci_segment segments[]={
		{0x100000000ULL,0x1234U},
		{0x200000000ULL,0x200U},
	};
	const cqhci_segment single={0x100000000ULL,0x10U};
	uint8_t*task,*trans;
	unsigned tag;

	if(!cqhci_check(t,!cqhci_test_start(t,&cfg,CQHCI_CAP_TASK_DESC_SZ_128),
		    "allocate a descriptor table for layout checks"))return;
	if(!cqhci_check(t,!cqhci_enable(&t->host,false)&&
		    !cqhci_tag_alloc(&t->host,NULL,&tag),
		    "allocate a data tag for a transfer"))return;
	cqhci_check(t,!cqhci_prepare_transfer(&t->host,tag,segments,2,
					      0x12U,0xdeadbeefU,false,true),
		    "build task and transfer descriptors");
	task=cqhci_task_desc(&t->host,tag);
	trans=cqhci_trans_desc(&t->host,tag);
	cqhci_check(t,cqhci_wide(task)==0xdeadbeef0012002fULL&&
		    cqhci_wide(task+8)==0,
		    "encode the task descriptor attribute and block fields");
	cqhci_check(t,cqhci_word(trans)==0x12340021U&&
		    cqhci_wide(trans+4)==0x100000000ULL,
		    "encode the first 64-bit transfer descriptor");
	cqhci_check(t,cqhci_word(trans+16)==0x02000023U&&
		    cqhci_wide(trans+20)==0x200000000ULL,
		    "mark the last transfer descriptor with the end bit");
	cqhci_check(t,!cqhci_submit(&t->host,tag)&&
		    cqhci_word(t->registers+CQHCI_TDBR)==BIT(tag)&&
		    t->host.qcnt==1U,
		    "ring the doorbell for the queued tag");
	cqhci_check(t,!cqhci_complete(&t->host,tag)&&t->host.qcnt==0U,
		    "complete a queued task once");
	cqhci_check(t,cqhci_complete(&t->host,tag)==EALREADY,
		    "reject a duplicate completion");

	cqhci_set_busy(&t->host,true);
	cqhci_check(t,cqhci_submit(&t->host,tag)==EBUSY&&
		    cqhci_word(t->registers+CQHCI_TDBR)==BIT(tag),
		    "a busy queue refuses new doorbells");
	cqhci_set_busy(&t->host,false);
	cqhci_check(t,!cqhci_submit(&t->host,tag),
		    "the queue accepts doorbells after busy clears");

	cqhci_check(t,!cqhci_prepare_transfer(&t->host,tag,&single,1,
					      0x10U,0U,true,false),
		    "rewrite a tag after completion");
	trans=cqhci_trans_desc(&t->host,tag);
	cqhci_check(t,cqhci_word(trans)==0x00100023U,
		    "the rewritten descriptor carries the new length and end bit");
}

static void cqhci_test_bounds(cqhci_test*t){
	cqhci_config cfg={.slots=4,.depth=4,.max_segs=1,.dma64=false};
	const cqhci_segment high={0x100000000ULL,0x10U};
	const cqhci_segment low={0x2000U,0x100U};
	const cqhci_segment wrap={UINT64_MAX-4U,8U};
	const cqhci_segment huge={0x3000U,0x10001U};
	uint8_t*trans;
	unsigned tag;

	if(!cqhci_check(t,!cqhci_test_start(t,&cfg,0),
		    "allocate a 32-bit descriptor table"))return;
	cqhci_check(t,t->host.task_desc_len==8U&&t->host.link_desc_len==8U&&
		    t->host.trans_desc_len==8U&&t->host.slot_sz==16U,
		    "size descriptors for 32-bit DMA");
	if(!cqhci_check(t,!cqhci_enable(&t->host,false)&&
		    !cqhci_tag_alloc(&t->host,NULL,&tag),
		    "allocate a tag on the 32-bit host"))return;
	cqhci_check(t,cqhci_prepare_transfer(&t->host,tag,&high,1,
					     1U,0U,false,true)==EOVERFLOW,
		    "reject a transfer above the 32-bit DMA limit");
	cqhci_check(t,cqhci_prepare_transfer(&t->host,tag,&wrap,1,
					     1U,0U,false,true)==EOVERFLOW,
		    "reject a wrapped DMA address");
	cqhci_check(t,cqhci_prepare_transfer(&t->host,tag,&huge,1,
					     1U,0U,false,true)==EOVERFLOW,
		    "reject a transfer longer than one entry");
	cqhci_check(t,!cqhci_prepare_transfer(&t->host,tag,&low,1,
					      2U,0x40U,true,true),
		    "accept a transfer inside 32-bit DMA space");
	trans=cqhci_trans_desc(&t->host,tag);
	cqhci_check(t,cqhci_word(trans)==0x01000023U&&
		    cqhci_word(trans+4)==0x2000U,
		    "store a 32-bit transfer address");
}

static void cqhci_test_allocation_failure(cqhci_test*t){
	cqhci_config cfg={.slots=4,.depth=2,.max_segs=1};

	t->alloc_fail=1;
	cqhci_check(t,cqhci_test_start(t,&cfg,0)==ENOMEM&&!t->host.desc,
		    "fail the command queue when the task table is unavailable");
	t->alloc_fail=2;
	cqhci_check(t,cqhci_test_start(t,&cfg,0)==ENOMEM&&!t->host.desc&&
		    !t->host.trans&&t->frees==1U,
		    "release the task table when the transfer table fails");
	t->alloc_fail=0;
}

static void cqhci_test_completion(cqhci_test*t){
	cqhci_config cfg={.slots=4,.depth=4,.max_segs=1,.dma64=true};
	const cqhci_segment seg={0x80000000ULL,0x200U};
	unsigned first,second;

	cqhci_check(t,!cqhci_test_start(t,&cfg,0)&&
		    !cqhci_enable(&t->host,true),
		    "enable a 64-bit command queue");
	second=t->host.num_slots-1U;
	cqhci_check(t,!cqhci_tag_alloc(&t->host,NULL,&first),
		    "allocate a completion tag");
	cqhci_check(t,!cqhci_prepare_transfer(&t->host,first,&seg,1,
					      1U,0U,false,true)&&
		    !cqhci_submit(&t->host,first),
		    "submit the queued transfer");
	cqhci_writel(&t->host,CQHCI_IS_TCC,CQHCI_IS);
	cqhci_writel(&t->host,BIT(first)|BIT(second),CQHCI_TCN);
	cqhci_check(t,cqhci_irq(&t->host,false,false)==1&&
		    (t->host.slot[first].flags&CQHCI_SLOT_COMPLETED)&&
		    !(t->host.slot[second].flags&CQHCI_SLOT_ALLOCATED),
		    "complete the owned tag and ignore an unowned TCN bit");
	cqhci_writel(&t->host,CQHCI_IS_TCC,CQHCI_IS);
	cqhci_writel(&t->host,BIT(first),CQHCI_TCN);
	cqhci_check(t,cqhci_irq(&t->host,false,false)==0,
		    "a duplicate completion is not delivered twice");
	cqhci_check(t,cqhci_legacy_desc_len(&t->host)==16U,
		    "64-bit hosts need 16-byte legacy descriptors after a halt");
	cqhci_tag_free(&t->host,first);
}

static void cqhci_test_recovery(cqhci_test*t){
	cqhci_config cfg={.slots=4,.depth=2,.max_segs=1};
	unsigned first,second;

	if(!cqhci_check(t,!cqhci_test_start(t,&cfg,0)&&
		    !cqhci_enable(&t->host,true)&&
		    !cqhci_tag_alloc(&t->host,NULL,&first)&&
		    !cqhci_tag_alloc(&t->host,NULL,&second),
		    "prepare two tags before an error"))return;
	cqhci_check(t,cqhci_legacy_desc_len(&t->host)==8U,
		    "32-bit hosts keep 8-byte legacy descriptors");
	cqhci_writel(&t->host,CQHCI_IS_RED,CQHCI_IS);
	cqhci_check(t,cqhci_irq(&t->host,false,false)==-EIO&&
		    t->host.recovery_halt,
		    "a RED interrupt starts recovery");
	cqhci_check(t,cqhci_submit(&t->host,first)==EBUSY,
		    "a recovering queue refuses new doorbells");
	cqhci_check(t,cqhci_halt(&t->host,1U)==ETIMEDOUT&&
		    t->host.desc&&t->host.trans&&
		    t->host.slot[first].flags&CQHCI_SLOT_ALLOCATED,
		    "a halt timeout keeps the DMA resources");
	cqhci_writel(&t->host,CQHCI_IS_HAC,CQHCI_IS);
	cqhci_check(t,!cqhci_recover(&t->host,1U,1U)&&!t->host.qcnt&&
		    !t->host.recovery_halt&&
		    (t->host.slot[first].flags&CQHCI_SLOT_COMPLETED)&&
		    (t->host.slot[second].flags&CQHCI_SLOT_COMPLETED),
		    "recovery drops the queue but leaves tags for the caller");
	cqhci_tag_free(&t->host,first);
	cqhci_tag_free(&t->host,second);
	cqhci_check(t,!cqhci_unhalt(&t->host)&&!t->host.halted,
		    "the recovered queue restarts after buffers retire");
	cqhci_check(t,!cqhci_tag_alloc(&t->host,NULL,&first)&&
		    !cqhci_submit(&t->host,first),
		    "submission works again after recovery");
	cqhci_tag_free(&t->host,first);
}

static int cqhci_selftest(void){
	cqhci_test*t=zalloc(sizeof(*t));
	unsigned failed;
	if(!t)return ENOMEM;
	cqhci_test_layout(t);
	cqhci_release(&t->host);
	cqhci_test_descriptors(t);
	cqhci_release(&t->host);
	cqhci_test_bounds(t);
	cqhci_release(&t->host);
	cqhci_test_allocation_failure(t);
	cqhci_release(&t->host);
	cqhci_test_completion(t);
	cqhci_release(&t->host);
	cqhci_test_recovery(t);
	cqhci_release(&t->host);
	log_info("=== Qualcomm CQHCI self test: %u passed, %u failed ===",
		 t->passed,t->failed);
	failed=t->failed;
	free(t);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mmc_cqhci,"mmc-cqhci","Command queue core",
			 cqhci_selftest,SELFTEST_DEFAULT);
