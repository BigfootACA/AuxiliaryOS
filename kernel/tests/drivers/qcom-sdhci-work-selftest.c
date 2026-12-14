/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-work-test"
#include"../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

typedef struct sdhci_test_dma{
	iommu_provider provider;
	iommu_domain domain;
	device consumer,*provider_dev;
	fdt tree;
	uint32_t storage[256];
	unsigned maps,unmaps,live;
	bool atomic,fail_map;
}sdhci_test_dma;

static iommu_domain*sdhci_test_domain(iommu_provider*provider,device*consumer,
	const iommu_fwspec*specs,unsigned int count){
	sdhci_test_dma*test=provider->private;
	(void)specs;(void)count;
	if(consumer!=&test->consumer)return NULL;
	test->domain.private=test,test->domain.aperture_end=UINT64_MAX;
	return &test->domain;
}

static void sdhci_test_domain_free(iommu_domain*domain){(void)domain;}

static int sdhci_test_attach(iommu_domain*domain,device*consumer,const iommu_fwspec*spec,unsigned count){
	sdhci_test_dma*test=domain->private;
	return consumer==&test->consumer&&count==1&&spec->args_count==1&&spec->args[0]==0?0:EINVAL;
}

static int sdhci_test_detach(iommu_domain*domain,device*consumer){
	sdhci_test_dma*test=domain->private;
	return consumer!=&test->consumer||test->live?EBUSY:0;
}

static int sdhci_test_map(iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot){
	sdhci_test_dma*test=domain->private;
	(void)iova,(void)physical,(void)size,(void)prot;
	test->maps++;
	test->atomic|=cpu_get_current()->atomic_depth!=0;
	if(test->fail_map)return EIO;
	test->live++;
	return 0;
}

static size_t sdhci_test_unmap(iommu_domain*domain,uint64_t iova,size_t size){
	sdhci_test_dma*test=domain->private;
	(void)iova;
	test->unmaps++;
	test->atomic|=cpu_get_current()->atomic_depth!=0;
	if(!test->live)return 0;
	test->live--;
	return size;
}

static const iommu_ops sdhci_test_iommu={
	.domain_alloc=sdhci_test_domain,.domain_free=sdhci_test_domain_free,
	.attach_dev=sdhci_test_attach,.detach_dev=sdhci_test_detach,
	.map=sdhci_test_map,.unmap=sdhci_test_unmap,
};

static int sdhci_test_probe(device*dev){
	sdhci_test_dma*test=*(sdhci_test_dma**)dev->data;
	test->provider=(iommu_provider){.dev=dev,.private=test,.ops=&sdhci_test_iommu,.iommu_cells=1};
	return iommu_provider_register(&test->provider);
}

static int sdhci_test_remove(device*dev){
	sdhci_test_dma*test=*(sdhci_test_dma**)dev->data;
	return iommu_provider_unregister(&test->provider);
}

static const driver sdhci_test_driver={
	.id="sdhci-work-iommu",.name="SDCC work test IOMMU",.type=DRIVER_GENERIC,
	.data_size=sizeof(sdhci_test_dma*),.probe=sdhci_test_probe,.remove=sdhci_test_remove,
};

static int sdhci_test_dma_init(sdhci_test_dma*test){
	fdt32_t spec[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	int node,r;
	test->tree=test->storage;
	if(fdt_create_empty_tree(test->tree,sizeof(test->storage))||
	   (node=fdt_add_subnode(test->tree,0,"iommu"))<0||
	   fdt_setprop_u32(test->tree,node,"phandle",1)||
	   fdt_setprop_u32(test->tree,node,"#iommu-cells",1)||
	   (node=fdt_add_subnode(test->tree,0,"consumer"))<0||
	   fdt_setprop(test->tree,node,"iommus",spec,sizeof(spec)))return EINVAL;
	test->consumer.of=(of_node){.fdt=&test->tree,.node=node};
	if(!(test->provider_dev=device_create_by_driver(&sdhci_test_driver)))return ENOMEM;
	*(sdhci_test_dma**)test->provider_dev->data=test;
	strlcpy(test->provider_dev->id,"sdhci-work-iommu",sizeof(test->provider_dev->id));
	test->provider_dev->of=(of_node){.fdt=&test->tree,.node=fdt_path_offset(test->tree,"/iommu")};
	if((r=device_register(drv_system,test->provider_dev))!=0)return r;
	if((r=driver_call_probe(test->provider_dev))!=0)return r;
	return iommu_attach_device(&test->consumer);
}

typedef struct sdhci_test_done{
	unsigned calls;
	bool atomic;
}sdhci_test_done;

static void sdhci_test_complete(mmc_request *request){
	sdhci_test_done *done=request->private;
	cpu *current=cpu_get_current();
	done->calls++;
	done->atomic=current&&current->atomic_depth;
}

typedef struct sdhci_blocking_done{
	completion entered,release;
	unsigned calls;
	qcom_sdhci *sdhci;
	bool saw_cqe_initialized;
}sdhci_blocking_done;

static void sdhci_test_blocking_complete(mmc_request*request){
	sdhci_blocking_done*done=request?request->private:NULL;
	if(!done)return;
	done->calls++;
	complete(&done->entered);
	while(wait_for_completion(&done->release)!=0)task_yield();
	done->saw_cqe_initialized=done->sdhci&&done->sdhci->cqe_initialized;
}

typedef struct sdhci_release_call{
	qcom_sdhci *sdhci;
	completion done;
}sdhci_release_call;

static int sdhci_test_release_worker(void*data){
	sdhci_release_call*call=data;
	qcom_sdhci_release(call->sdhci);
	complete(&call->done);
	return 0;
}

typedef struct sdhci_flush_call{
	workqueue*wq;
	completion done;
}sdhci_flush_call;

static int sdhci_test_flush_worker(void*data){
	sdhci_flush_call*call=data;
	flush_workqueue(call->wq);
	complete(&call->done);
	return 0;
}

static uint8_t sdhci_cqe_desc[4096];
static uint8_t sdhci_cqe_trans[4096];
static unsigned sdhci_cqe_allocs;

static void*sdhci_cqe_test_alloc(cqhci_host*h,size_t size,dma_addr_t*dma){
	unsigned index=sdhci_cqe_allocs++;
	(void)h;(void)size;
	if(index==0U){
		*dma=0x73000000ULL;
		return sdhci_cqe_desc;
	}
	*dma=0x73001000ULL;
	return sdhci_cqe_trans;
}

static void sdhci_cqe_test_free(cqhci_host*h,size_t size,void*ptr,
				dma_addr_t dma){
	(void)h;(void)size;(void)ptr;(void)dma;
}

/*
 * Model CLEAR_ALL_TASKS self-clearing, write-one-to-clear interrupt status
 * and HAC becoming set once HALT is requested.
 */
static void sdhci_cqe_test_write(cqhci_host*h,unsigned offset,uint32_t value){
	uint32_t current;
	if(offset==CQHCI_IS){
		current=mmio_read32(h->base+offset);
		mmio_write32(h->base+offset,current&~value);
		return;
	}
	if(offset==CQHCI_CTL){
		value&=~CQHCI_CTL_CLEAR_ALL_TASKS;
		mmio_write32(h->base+offset,value);
		if(value&CQHCI_CTL_HALT){
			current=mmio_read32(h->base+CQHCI_IS);
			mmio_write32(h->base+CQHCI_IS,
				     current|CQHCI_IS_HAC);
		}
		return;
	}
	mmio_write32(h->base+offset,value);
}

static int qcom_sdhci_work_selftest(void){
	qcom_sdhci *sdhci=zalloc(sizeof(*sdhci));
	uint8_t *regs=zalloc(0x1000);
	qcom_sdhci_offsets offsets={.pwrctl_status=0x100,.pwrctl_mask=0x104,.pwrctl_clear=0x108,.pwrctl_ctl=0x10c,.vendor_spec=0x110};
	/* Provider tombstones retain their firmware tree and callback context. */
	sdhci_test_dma *dma=zalloc(sizeof(*dma));
	void *buffer=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	mmc_command command={.opcode=8,.arg=0x1aa,.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
	sdhci_test_done done={0};
	mmc_request request={.cmd=&command,.done=sdhci_test_complete,.private=&done};
	spinlock interrupt_lock=spinlock_initiator;
	uintn_t flags;
	unsigned passed=0,failed=0;
	int r;
	#define check(ok,what) do{if(ok)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
	if(!sdhci||!regs||!dma||!buffer){free(sdhci),free(regs),free(dma);if(buffer)mm_mem_free(buffer);return ENOMEM;}
	sdhci->base=regs;
	sdhci->host.name="sdhci-work-test";
	sdhci->host.ops=&qcom_sdhci_mmc_ops;
	spinlock_init(&sdhci->lock);
	sdhci->core_base=regs;
	sdhci->offsets=&offsets;
	spinlock_init(&sdhci->pwr_lock);
	check(qcom_sdhci_pwr_irq(0,sdhci),"claim a power interrupt already consumed by polling");
	sdhci->core_base=NULL;
	sdhci->offsets=NULL;
	if((r=qcom_sdhci_init_work(sdhci))!=0){free(sdhci),free(regs),free(dma);mm_mem_free(buffer);return r;}
	flags=spinlock_lock_irqsave(&interrupt_lock);
	r=qcom_sdhci_request(&sdhci->host,&request);
	spinlock_unlock_irqrestore(&interrupt_lock,flags);
	check(!r,"accept a request from atomic context without preparing DMA there");
	if(!r){
		flush_workqueue(sdhci->request_wq);
		check(sdhci->request==&request&&!sdhci->preparing,"prepare the request in its ordered worker");
		qcom_write32(sdhci,SDHCI_RESPONSE,0x1aa);
		qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
		flags=spinlock_lock_irqsave(&interrupt_lock);
		bool handled=qcom_sdhci_hc_irq(0,sdhci);
		spinlock_unlock_irqrestore(&interrupt_lock,flags);
		check(handled,"acknowledge command completion in the interrupt handler");
		flush_workqueue(sdhci->request_wq);
		check(done.calls==1&&!done.atomic&&command.resp[0]==0x1aa&&!sdhci->request,
			"complete outside atomic context after releasing request ownership");
		qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
		(void)qcom_sdhci_hc_irq(0,sdhci);
		flush_workqueue(sdhci->request_wq);
		check(done.calls==1,"a late interrupt does not complete the request twice");
		mmc_data invalid={.buf=regs,.blocks=0,.blksz=512,.flags=MMC_DATA_READ};
		request.data=&invalid;
		r=qcom_sdhci_request(&sdhci->host,&request);
		check(!r,"accept asynchronous validation of request data");
		flush_workqueue(sdhci->request_wq);
		check(done.calls==2&&!done.atomic&&command.error==EINVAL&&!sdhci->request,
			"a preparation error completes once in thread context");
		check(!sdhci_test_dma_init(dma),"attach a recording IOMMU to the DMA test device");
		if(iommu_device_is_attached(&dma->consumer)){
			sdhci->dev=&dma->consumer;
			sdhci->host.dev=sdhci->dev;
			sdhci->host.max_blk_size=512,sdhci->host.max_blk_count=64,sdhci->host.max_req_size=32768;
			sdhci->adma=zalloc(QCOM_SDCC_ADMA_DESCS*sizeof(*sdhci->adma));
			check(sdhci->adma!=NULL,"allocate ADMA descriptors for a valid transfer");
			if(sdhci->adma)for(unsigned mode=0;mode<3;mode++){
				mmc_data data={.buf=buffer,.blocks=1,.blksz=512,.flags=MMC_DATA_READ};
				unsigned calls=done.calls,maps=dma->maps,unmaps=dma->unmaps;
				request.data=&data,command.opcode=17;
				dma->fail_map=mode==1;
				sdhci->adma64=mode!=2,sdhci->descriptor_size=sdhci->adma64?12:8;
				sdhci->adma_dma=mode==2?UINT64_MAX:0x100000;
				flags=spinlock_lock_irqsave(&interrupt_lock);
				r=qcom_sdhci_request(&sdhci->host,&request);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				check(!r,"accept data preparation from atomic context");
				if(r)break;
				flush_workqueue(sdhci->request_wq);
				check(dma->maps==maps+1&&!dma->atomic&&sdhci->request==&request&&!sdhci->preparing&&
				      sdhci->using_dma==(mode==0)&&sdhci->mapped==(mode==0),
					"map data outside atomic context and retain ownership through fallback");
				check(dma->unmaps==unmaps+(mode==2)&&dma->live==(mode==0),
					"failed mapping or ADMA preparation leaves no orphan mapping");
				qcom_write32(sdhci,SDHCI_PRESENT_STATE,SDHCI_DATA_AVAILABLE);
				qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END);
				flags=spinlock_lock_irqsave(&interrupt_lock);
				(void)qcom_sdhci_hc_irq(0,sdhci);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				flush_workqueue(sdhci->request_wq);
				check(done.calls==calls+1&&!done.atomic&&!command.error&&!data.error&&
				      !sdhci->request&&!sdhci->mapped&&!dma->live&&!dma->atomic&&
				      dma->unmaps==unmaps+(mode!=1),
					"IRQ completion unmaps and releases data ownership once outside atomic context");
				(void)qcom_sdhci_hc_irq(0,sdhci);
				flush_workqueue(sdhci->request_wq);
				check(done.calls==calls+1&&dma->unmaps==unmaps+(mode!=1),
					"late data IRQs neither complete nor unmap twice");
			}
			free(sdhci->adma);
			sdhci->adma=NULL;
			{
				mmc_data data={.buf=buffer,.blocks=1,.blksz=512,.flags=MMC_DATA_READ};
				unsigned calls=done.calls,maps=dma->maps,unmaps=dma->unmaps;
				request.data=&data,command.opcode=17;
				sdhci->adma64=true;
				flags=spinlock_lock_irqsave(&interrupt_lock);
				r=qcom_sdhci_request(&sdhci->host,&request);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				check(!r,"accept a request without an ADMA descriptor ring");
				if(!r){
					flush_workqueue(sdhci->request_wq);
					check(!sdhci->using_dma&&!sdhci->mapped&&
					      dma->maps==maps&&sdhci->request==&request,
						"a host without ADMA uses PIO without mapping data");
					qcom_write32(sdhci,SDHCI_PRESENT_STATE,SDHCI_DATA_AVAILABLE);
					qcom_write32(sdhci,SDHCI_INT_STATUS,
						     SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END);
					flags=spinlock_lock_irqsave(&interrupt_lock);
					(void)qcom_sdhci_hc_irq(0,sdhci);
					spinlock_unlock_irqrestore(&interrupt_lock,flags);
					flush_workqueue(sdhci->request_wq);
					check(done.calls==calls+1&&!done.atomic&&!sdhci->request&&
					      !sdhci->mapped&&dma->unmaps==unmaps,
						"PIO completion releases the request without DMA");
				}
			}
			request.data=NULL,command.opcode=13;
			{
				unsigned calls=done.calls;
				r=qcom_sdhci_request(&sdhci->host,&request);
				flush_workqueue(sdhci->request_wq);
				qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_CRC);
				flags=spinlock_lock_irqsave(&interrupt_lock);
				(void)qcom_sdhci_hc_irq(0,sdhci);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				flush_workqueue(sdhci->request_wq);
				check(!r&&done.calls==calls+1&&!done.atomic&&
				      command.error==EILSEQ&&!sdhci->request,
					"a command CRC error completes exactly once");
			}
			{
				mmc_data data={.buf=buffer,.blocks=1,.blksz=512,.flags=MMC_DATA_READ};
				unsigned calls=done.calls;
				request.data=&data,command.opcode=17;
				data.error=0,command.error=0;
				r=qcom_sdhci_request(&sdhci->host,&request);
				flush_workqueue(sdhci->request_wq);
				qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_DATA_TIMEOUT);
				flags=spinlock_lock_irqsave(&interrupt_lock);
				(void)qcom_sdhci_hc_irq(0,sdhci);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				flush_workqueue(sdhci->request_wq);
				check(!r&&done.calls==calls+1&&!done.atomic&&
				      data.error==ETIMEDOUT&&!sdhci->request,
					"a data timeout completes exactly once");
			}
			request.data=NULL,command.opcode=8;
			mmc_request core_request={.cmd=&command};
			check(!mmc_add_host(&sdhci->host),"register the SDCC test host");
			r=mmc_submit_request(&sdhci->host,&core_request);
			check(!r,"submit a core-owned request");
			if(!r){
				check(mmc_remove_host(&sdhci->host)==EBUSY,
					"host removal rejects an in-flight request");
				flush_workqueue(sdhci->request_wq);
				qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
				flags=spinlock_lock_irqsave(&interrupt_lock);
				(void)qcom_sdhci_hc_irq(0,sdhci);
				spinlock_unlock_irqrestore(&interrupt_lock,flags);
				flush_workqueue(sdhci->request_wq);
				check(!core_request.core_active,
					"core request ownership ends at completion");
				check(!mmc_remove_host(&sdhci->host),
					"host removal succeeds after the request retires");
			}
			{
				sdhci_blocking_done blocked={0};
				sdhci_flush_call flush={.wq=sdhci->request_wq};
				mmc_command blocked_cmd={.opcode=8,.arg=0x1aa};
				mmc_request blocked_request={
					.cmd=&blocked_cmd,.done=sdhci_test_blocking_complete,
					.private=&blocked,
				};
				task*flush_task=NULL;
				int flush_code=0;
				completion_init(&blocked.entered,"sdhci-blocked-entered");
				completion_init(&blocked.release,"sdhci-blocked-release");
				completion_init(&flush.done,"sdhci-flush-done");
				check(!mmc_add_host(&sdhci->host),
					"register the SDCC host for blocked completion");
				r=mmc_submit_request(&sdhci->host,&blocked_request);
				check(!r,"submit a request with a blocked completion");
				if(!r){
					flush_workqueue(sdhci->request_wq);
					qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
					flags=spinlock_lock_irqsave(&interrupt_lock);
					(void)qcom_sdhci_hc_irq(0,sdhci);
					spinlock_unlock_irqrestore(&interrupt_lock,flags);
					check(!wait_for_completion_timeout(&blocked.entered,100),
						"enter the blocked request completion callback");
					flush_task=task_create_kernel_ex(
						"sdhci-work-flush",sdhci_test_flush_worker,
						&flush,TASK_PRIORITY_DEFAULT,false);
					check(flush_task&&!task_start(flush_task),
						"start a request workqueue drain waiter");
					if(flush_task){
						check(wait_for_completion_timeout(&flush.done,50)==ETIMEDOUT,
							"request workqueue drain waits for the blocked callback");
						qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
						flags=spinlock_lock_irqsave(&interrupt_lock);
						(void)qcom_sdhci_hc_irq(0,sdhci);
						spinlock_unlock_irqrestore(&interrupt_lock,flags);
						check(blocked.calls==1,
							"late interrupt cannot complete a blocked callback twice");
						complete_all(&blocked.release);
						check(!wait_for_completion_timeout(&flush.done,100),
							"request workqueue drain finishes after the callback");
						check(!task_join(flush_task,&flush_code)&&!flush_code,
							"join the request workqueue drain waiter");
					}
					complete_all(&blocked.release);
					check(blocked.calls==1&&!sdhci->request&&
						!blocked_request.core_active,
						"blocked core request completes exactly once");
					check(!mmc_remove_host(&sdhci->host),
						"host removal succeeds after the blocked callback drains");
				}
				complete_all(&blocked.release);
			}
			{
				sdhci_blocking_done blocked={.sdhci=sdhci};
				sdhci_release_call release={.sdhci=sdhci};
				mmc_command blocked_cmd={.opcode=8,.arg=0x1aa};
				mmc_request blocked_request={
					.cmd=&blocked_cmd,.done=sdhci_test_blocking_complete,
					.private=&blocked,
				};
				task*release_task=NULL;
				int release_code=0;
				completion_init(&blocked.entered,"sdhci-release-entered");
				completion_init(&blocked.release,"sdhci-release-unblock");
				completion_init(&release.done,"sdhci-release-done");
				check(!mmc_add_host(&sdhci->host),
					"register the SDCC host for release ordering");
				r=mmc_submit_request(&sdhci->host,&blocked_request);
				check(!r,"submit a request before host release");
				if(!r){
					flush_workqueue(sdhci->request_wq);
					qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
					flags=spinlock_lock_irqsave(&interrupt_lock);
					(void)qcom_sdhci_hc_irq(0,sdhci);
					spinlock_unlock_irqrestore(&interrupt_lock,flags);
					check(!wait_for_completion_timeout(&blocked.entered,100),
						"block request completion during host release");
					sdhci->cqe_initialized=true;
					release_task=task_create_kernel_ex(
						"sdhci-host-release",sdhci_test_release_worker,
						&release,TASK_PRIORITY_DEFAULT,false);
					check(release_task&&!task_start(release_task),
						"start host release with a blocked completion");
					if(release_task){
						check(wait_for_completion_timeout(&release.done,50)==ETIMEDOUT,
							"host release waits for the blocked completion");
						complete_all(&blocked.release);
						check(!wait_for_completion_timeout(&release.done,100),
							"host release finishes after the callback drains");
						check(!task_join(release_task,&release_code)&&!release_code,
							"join the host release task");
					}
					complete_all(&blocked.release);
					check(blocked.calls==1&&blocked.saw_cqe_initialized,
						"host release flushes request work before CQE teardown");
					check(!sdhci->request_wq&&!sdhci->adma,
						"host release destroys its workqueue and ADMA");
					check(!mmc_remove_host(&sdhci->host),
						"host removal succeeds after the release drain");
				}
				complete_all(&blocked.release);
			}
			check(!iommu_detach_device(&dma->consumer),"detach the DMA device after all mappings retire");
		}
		if(dma->provider.registered)check(!device_unregister(dma->provider_dev),"remove the recording IOMMU provider");
	}
	{
		qcom_sdhci *cqe=zalloc(sizeof(*cqe));
		uint8_t *cqeregs=zalloc(0x1000);
		device cqe_dev={0};
		mmc_command cqe_cmd={.opcode=17};
		mmc_data cqe_data={.buf=buffer,.blocks=1,.blksz=512,
				   .flags=MMC_DATA_READ};
		mmc_request cqe_request={.cmd=&cqe_cmd,.data=&cqe_data};
		cqhci_segment cqe_seg={.addr=0x74000000ULL,.length=0x200U};
		unsigned tag;
		sdhci_cqe_allocs=0;
		if(cqe&&cqeregs){
			cqe->dev=&cqe_dev;
			cqe->cqe_base=cqeregs;
			cqe->cqe_length=0x1000;
			cqe->adma64=true;
			cqe->descriptor_size=8;
			cqe->cqe_ops=(cqhci_ops){
				.alloc=sdhci_cqe_test_alloc,
				.free=sdhci_cqe_test_free,
				.write=sdhci_cqe_test_write,
			};
			check(!qcom_sdhci_cqe_init(cqe),
			      "initialise the Qualcomm CQE register block");
			check(cqe->descriptor_size==12U&&
			      (cqe->host.caps&MMC_CAP_MMC_CMDQ),
			      "CQE init uses 12-byte entries for card setup");
			check(!qcom_sdhci_cqe_enable(cqe)&&
			      (cqhci_readl(&cqe->cqe,CQHCI_CFG)&
			       (CQHCI_CFG_ENABLE|CQHCI_CFG_DCMD))==
			      (CQHCI_CFG_ENABLE|CQHCI_CFG_DCMD),
			      "CQE enable sets ENABLE and direct-command mode");
			check(!cqhci_tag_alloc(&cqe->cqe,&cqe_request,&tag)&&
			      !cqhci_prepare_transfer(&cqe->cqe,tag,&cqe_seg,1,
						      1U,0U,false,true)&&
			      !cqhci_submit(&cqe->cqe,tag),
			      "queue a CQE transfer");
			check(qcom_sdhci_cqe_release(cqe)==EBUSY&&
			      cqe->cqe_initialized,
			      "teardown refuses to free an active CQE transfer");
			cqhci_writel(&cqe->cqe,CQHCI_IS_RED,CQHCI_IS);
			check(qcom_sdhci_cqe_irq(cqe,SDHCI_INT_TIMEOUT)==-EIO&&
			      cqe->cqe_halted&&cqe->descriptor_size==16U,
			      "an error IRQ halts DMA and uses 16-byte entries");
			check(!qcom_sdhci_cqe_recover(cqe)&&!cqe->cqe.qcnt&&
			      (cqe->cqe.slot[tag].flags&CQHCI_SLOT_COMPLETED),
			      "CQE recovery clears the queue and keeps the tag");
			cqhci_tag_free(&cqe->cqe,tag);
			check(!qcom_sdhci_cqe_release(cqe)&&
			      !cqe->cqe_initialized&&
			      !(cqe->host.caps&MMC_CAP_MMC_CMDQ),
			      "teardown frees the queue once DMA is idle");
			check(!qcom_sdhci_cqe_init(cqe)&&cqe->cqe_initialized,
			      "CQE can be rebuilt after a clean release");
			check(!qcom_sdhci_cqe_release(cqe),
			      "a rebuilt CQE queue releases cleanly");
		}else check(false,"allocate the CQE test blocks");
		free(cqeregs),free(cqe);
	}
	{
		device *handoff_dev=zalloc(sizeof(*handoff_dev));
		mmc_request blocked={0};
		if(handoff_dev){
			handoff_dev->data=sdhci;
			check(sdhci->request==NULL,
			      "the controller is idle before the handoff checks");
			sdhci->request=&blocked;
			check(qcom_sdhci_handoff_stop(handoff_dev)==EBUSY,
			      "handoff refuses an in-flight non-CQE request");
			sdhci->request=NULL;
			sdhci->cqe_initialized=true;
			sdhci->cqe.qcnt=1;
			check(qcom_sdhci_handoff_stop(handoff_dev)==EBUSY,
			      "handoff refuses an outstanding CQE transfer");
			sdhci->cqe.qcnt=0;
			sdhci->cqe.enabled=true;
			sdhci->cqe.halted=false;
			check(qcom_sdhci_handoff_stop(handoff_dev)==EBUSY,
			      "handoff refuses a CQE engine that has not halted");
			sdhci->cqe_initialized=false;
			free(handoff_dev);
		}else check(false,"allocate the SDCC handoff device");
	}
	if(sdhci->request_wq)destroy_workqueue(sdhci->request_wq);
	mm_mem_free(buffer);
	free(regs),free(sdhci);
	log_info("=== SDCC work self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_work,"qcom-sdhci-work","SDCC request context",qcom_sdhci_work_selftest,SELFTEST_DEFAULT);
