/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-work-test"
#include"../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include"../../drivers/soc/qcom/ice/qcom-ice.h"
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>

typedef struct sdhci_test_dma{
	iommu_provider provider;
	iommu_domain domain;
	device consumer,*provider_dev;
	fdt tree;
	uint32_t storage[256];
	uint64_t iova,physical;
	size_t span;
	unsigned maps,unmaps,live;
	bool atomic,fail_map,block_map;
	completion map_entered,map_release;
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
	(void)prot;
	test->maps++;
	test->atomic|=cpu_get_current()->atomic_depth!=0;
	if(__atomic_exchange_n(&test->block_map,false,__ATOMIC_ACQ_REL)){
		complete(&test->map_entered);
		while(wait_for_completion(&test->map_release))task_yield();
	}
	if(test->fail_map)return EIO;
	test->iova=iova,test->physical=physical,test->span=size;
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

static uint64_t sdhci_test_translate(iommu_domain*domain,uint64_t iova){
	sdhci_test_dma*test=domain->private;
	return test->live&&iova>=test->iova&&iova-test->iova<test->span?
		test->physical+iova-test->iova:UINT64_MAX;
}

static const iommu_ops sdhci_test_iommu={
	.domain_alloc=sdhci_test_domain,.domain_free=sdhci_test_domain_free,
	.attach_dev=sdhci_test_attach,.detach_dev=sdhci_test_detach,
	.map=sdhci_test_map,.unmap=sdhci_test_unmap,.iova_to_phys=sdhci_test_translate,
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
	completion_init(&test->map_entered,"sdhci-map-entered");
	completion_init(&test->map_release,"sdhci-map-release");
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
	bool core_completing;
	bool core_released;
}sdhci_test_done;

typedef struct sdhci_block_done{
	unsigned calls;
	completion entered,release;
	bool block;
}sdhci_block_done;

static void sdhci_test_complete(mmc_request *request){
	sdhci_test_done *done=request->private;
	cpu *current=cpu_get_current();
	done->calls++;
	done->atomic=current&&current->atomic_depth;
	done->core_completing=request->core_completing;
	done->core_released=request->core_release&&request->core_release->done;
}

static void sdhci_block_complete(mmc_request *request){
	sdhci_block_done *done=request->private;
	done->calls++;
	if(done->block){
		complete(&done->entered);
		while(wait_for_completion(&done->release))task_yield();
	}
}

static int sdhci_test_reset_ok(qcom_sdhci *sdhci,uint8_t mask){
	(void)sdhci,(void)mask;
	return 0;
}

static int sdhci_test_reset_fail(qcom_sdhci *sdhci,uint8_t mask){
	(void)sdhci,(void)mask;
	return ETIMEDOUT;
}

static uint8_t sdhci_cqe_desc[4096];
static uint8_t sdhci_cqe_trans[4096];
static unsigned sdhci_cqe_allocs;

typedef struct mmc_cancel_fixture{
	mmc_host host;
	device dev;
	blk_crypto_profile profile;
	unsigned aborts,prepares,finishes,ios_calls;
	mmc_request*delayed_request;
	mmc_request*accepted;
	completion submitted;
	void*caller_buffer;
	mmc_crypto_ctx*caller_crypto;
	bool complete_on_abort,finish_success;
	bool complete_async,complete_on_request;
	bool fill_bounce,fill_partial,fill_on_abort;
	bool bounce_owned,crypto_owned;
	uint8_t fill_pattern;
	int request_error;
}mmc_cancel_fixture;

static int mmc_cancel_test_request(mmc_host*host,mmc_request*request){
	mmc_cancel_fixture*fixture=container_of(host,mmc_cancel_fixture,host);
	fixture->accepted=request;
	if(fixture->fill_bounce&&request->data&&request->data->buf){
		size_t length=request->data->blocks*request->data->blksz;
		if(fixture->fill_partial&&length>1U)length/=2U;
		memset(request->data->buf,fixture->fill_pattern,length);
	}
	if(fixture->complete_async){
		complete(&fixture->submitted);
		return 0;
	}
	if(fixture->complete_on_request){
		if(fixture->request_error){
			if(request->cmd)request->cmd->error=fixture->request_error;
			if(request->data)request->data->error=fixture->request_error;
		}
		if(request->done)request->done(request);
	}
	return 0;
}

static int mmc_cancel_test_abort(mmc_host*host,mmc_request*request){
	mmc_cancel_fixture*fixture=container_of(host,mmc_cancel_fixture,host);
	fixture->aborts++;
	if(fixture->fill_on_abort&&request->data&&request->data->buf)
		memset(request->data->buf,fixture->fill_pattern,
			request->data->blocks*request->data->blksz);
	if(fixture->complete_on_abort&&request->done){
		request->done(request);
		return 0;
	}
	fixture->delayed_request=request;
	if(request->data){
		fixture->bounce_owned=request->data->buf&&
			request->data->buf!=fixture->caller_buffer;
		fixture->crypto_owned=request->data->crypto&&
			request->data->crypto!=fixture->caller_crypto;
	}
	return 0;
}

static int mmc_cancel_test_set_ios(
	mmc_host*host,unsigned clock,unsigned width,bool power
){
	mmc_cancel_fixture*fixture=container_of(host,mmc_cancel_fixture,host);
	(void)clock;(void)width;(void)power;
	fixture->ios_calls++;
	return 0;
}

static void mmc_test_after_done_delay(mmc_host*host,mmc_request*mrq){
	(void)host;(void)mrq;
	task_msleep(20);
}

static void mmc_test_before_cancel_error(mmc_host*host,mmc_request*mrq){
	host->test_before_cancel=NULL;
	if(mrq->cmd)mrq->cmd->error=EIO;
	if(mrq->data)mrq->data->error=EIO;
	if(mrq->done)mrq->done(mrq);
}

static int mmc_waiter_complete_task(void*argument){
	mmc_cancel_fixture*fixture=argument;
	while(wait_for_completion(&fixture->submitted))task_yield();
	if(fixture->accepted&&fixture->accepted->done)
		fixture->accepted->done(fixture->accepted);
	return 0;
}

static void mmc_cancel_complete_late(mmc_cancel_fixture*fixture,uint8_t pattern){
	mmc_request*request=fixture->delayed_request;
	fixture->delayed_request=NULL;
	if(request&&request->data&&request->data->buf)
		memset(request->data->buf,pattern,
			request->data->blocks*request->data->blksz);
	if(request&&request->done)request->done(request);
}

static int mmc_cancel_test_crypto_prepare(mmc_host*host,mmc_request*request){
	mmc_cancel_fixture*fixture=container_of(host,mmc_cancel_fixture,host);
	(void)request;
	fixture->prepares++;
	return 0;
}

static void mmc_cancel_test_crypto_finish(
	mmc_host*host,mmc_request*request,bool success
){
	mmc_cancel_fixture*fixture=container_of(host,mmc_cancel_fixture,host);
	(void)request;
	fixture->finishes++,fixture->finish_success=success;
}

static blk_crypto_profile*mmc_cancel_test_crypto_profile(mmc_host*host){
	return &container_of(host,mmc_cancel_fixture,host)->profile;
}

static int mmc_cancel_crypto_program(
	blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot
){
	(void)profile,(void)key,(void)slot;
	return 0;
}

static int mmc_cancel_crypto_evict(
	blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot
){
	(void)profile,(void)key,(void)slot;
	return 0;
}

static const mmc_host_ops mmc_cancel_test_ops={
	.request=mmc_cancel_test_request,
	.cancel_request=mmc_cancel_test_abort,
	.set_ios=mmc_cancel_test_set_ios,
	.crypto_prepare=mmc_cancel_test_crypto_prepare,
	.crypto_finish=mmc_cancel_test_crypto_finish,
	.crypto_profile=mmc_cancel_test_crypto_profile,
};

static __attribute__((noinline)) void mmc_cancel_selftest(
	unsigned*passed,unsigned*failed
){
	mmc_cancel_fixture fixture={0};
	mmc_command command={.opcode=17};
	mmc_request request={.cmd=&command};
	mmc_card card={0};
	mmc_crypto_ctx crypto={.data_unit_size=4096,.dun_bytes=8,.valid=true};
	mmc_crypto_ctx slot_crypto={0};
	blk_crypto_key key;
	blk_crypto_keyslot*slot=NULL;
	uint8_t key_bytes[BLK_CRYPTO_MAX_RAW_KEY_SIZE]={0};
	uint8_t*buffer;
	uint64_t elapsed,start;
	task*current;
	signal_state*saved,*signals;
	int r;
	#define cancel_check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s",what);}}while(0)
	if(!(buffer=malloc(4096))){
		cancel_check(false,"allocate the MMC cancellation buffer");
		return;
	}
	memzero(buffer,4096);
	key_bytes[0]=0x5a;
	fixture.host=(mmc_host){.name="mmc-cancel-test",.dev=&fixture.dev,
		.ops=&mmc_cancel_test_ops,
		.max_blk_size=512,.max_blk_count=8,.max_req_size=4096,.bus_width=1};
	spinlock_init(&fixture.host.lock);
	fixture.host.registered=true;
	cancel_check(fixture.host.registered,"register cancellation fixture host");
	r=mmc_submit_request(&fixture.host,&request);
	cancel_check(!r,"accept a request that never completes");
	if(!r){
		start=timer_is_initialized()?timer_read_milliseconds():0;
		r=mmc_cancel_request(&fixture.host,&request,ETIMEDOUT);
		elapsed=timer_is_initialized()?timer_read_milliseconds()-start:0;
		cancel_check(r==ETIMEDOUT&&request.core_active&&fixture.aborts==1&&
			elapsed>=MMC_CANCEL_TIMEOUT_MS&&
			elapsed<MMC_CANCEL_TIMEOUT_MS+2000U,
			"return a bounded timeout while retaining the live request");
		fixture.complete_on_abort=true;
		r=mmc_cancel_request(&fixture.host,&request,ETIMEDOUT);
		cancel_check(r==ETIMEDOUT&&!request.core_active&&!request.core_completing,
			"finish a deferred cancellation on the later driver handoff");
		fixture.complete_on_abort=false;
	}
	fixture.delayed_request=NULL;
	card.host=&fixture.host,card.block_size=512;
	current=task_current(),saved=current?current->signals:NULL;
	signals=signal_state_new();
	if(!signals){cancel_check(false,"allocate a pending-signal crypto fixture");goto out;}
	signals->pending=sigmask(SIGUSR1);
	if(current)current->signals=signals;
	fixture.complete_on_request=true,fixture.complete_on_abort=false;
	fixture.aborts=fixture.prepares=fixture.finishes=0;
	fixture.finish_success=false;
	r=mmc_read_blocks_crypto(&card,0,1,buffer,&crypto);
	if(current)current->signals=saved;
	signal_state_free(signals);
	cancel_check(!r&&fixture.prepares==1&&fixture.aborts==0&&
		fixture.finishes==1&&fixture.finish_success,
		"complete encrypted I/O normally despite a pending signal");
	fixture.complete_on_request=false;

	fixture.complete_on_abort=false;
	fixture.aborts=fixture.prepares=fixture.finishes=0;
	fixture.finish_success=true;
	fixture.delayed_request=NULL;
	fixture.caller_buffer=buffer,fixture.caller_crypto=NULL;
	fixture.bounce_owned=fixture.crypto_owned=false;
	buffer[0]=0xa5;
	start=timer_is_initialized()?timer_read_milliseconds():0;
	r=mmc_read_blocks(&card,0,1,buffer);
	elapsed=timer_is_initialized()?timer_read_milliseconds()-start:0;
	cancel_check(r==ETIMEDOUT&&fixture.aborts==1&&
		fixture.delayed_request!=NULL&&fixture.bounce_owned&&
		elapsed>=MMC_REQUEST_TIMEOUT_MS+MMC_CANCEL_TIMEOUT_MS-100U&&
		elapsed<MMC_REQUEST_TIMEOUT_MS+MMC_CANCEL_TIMEOUT_MS+2000U,
		"return a bounded timeout when the driver never completes the request");
	if(fixture.delayed_request){
		buffer[1]=0xa5;
		mmc_cancel_complete_late(&fixture,0x5a);
		cancel_check(buffer[0]==0xa5&&buffer[1]==0xa5&&
			fixture.finishes==1&&!fixture.finish_success&&
			!fixture.host.active_requests&&!fixture.host.completing_requests,
			"complete a late MMC read without touching the returned caller buffer");
	}else cancel_check(false,"retain the deferred MMC request for late completion");

	cancel_check(!blk_crypto_profile_init(&fixture.profile,1),
		"initialise an MMC keyslot profile for deferred ownership");
	fixture.profile.ll_ops.keyslot_program=mmc_cancel_crypto_program;
	fixture.profile.ll_ops.keyslot_evict=mmc_cancel_crypto_evict;
	fixture.profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096U;
	fixture.profile.max_dun_bytes_supported=8U;
	fixture.profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_RAW;
	cancel_check(!blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),
		BLK_CRYPTO_KEY_TYPE_RAW,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),
		"initialise an MMC keyslot test key");
	cancel_check(!blk_crypto_get_keyslot(&fixture.profile,&key,&slot)&&slot,
		"acquire a caller MMC keyslot");
	fixture.aborts=fixture.prepares=fixture.finishes=0;
	fixture.finish_success=true;
	fixture.delayed_request=NULL;
	fixture.caller_buffer=buffer,fixture.caller_crypto=&slot_crypto;
	fixture.bounce_owned=fixture.crypto_owned=false;
	slot_crypto=(mmc_crypto_ctx){
		.key=&key,.slot=slot,
		.slot_index=blk_crypto_keyslot_index(slot),
		.data_unit_size=4096,.dun_bytes=8,.dun={7U,0U},.valid=true,
	};
	signals=signal_state_new();
	if(!signals){cancel_check(false,"allocate a keyslot signal fixture");goto out;}
	signals->pending=sigmask(SIGUSR1);
	if(current)current->signals=signals;
	r=mmc_read_blocks_crypto(&card,0,8,buffer,&slot_crypto);
	if(current)current->signals=saved;
	signal_state_free(signals);
	cancel_check(r==ETIMEDOUT&&fixture.aborts==1&&fixture.prepares==1&&
		fixture.finishes==0&&fixture.delayed_request!=NULL&&
		fixture.bounce_owned&&fixture.crypto_owned,
		"detach deferred MMC data, crypto, and keyslot from the caller");
	if(slot){
		blk_crypto_put_keyslot(slot);
		slot=NULL;
	}
	cancel_check(blk_crypto_profile_destroy(&fixture.profile)==EBUSY,
		"keep the deferred MMC keyslot pinned after the caller releases it");
	buffer[0]=0xa5;
	mmc_cancel_complete_late(&fixture,0x5a);
	cancel_check(fixture.finishes==1&&!fixture.finish_success&&
		buffer[0]==0xa5&&!fixture.host.active_requests&&
		!fixture.host.completing_requests,
		"finish a late encrypted MMC completion without touching caller state");
	cancel_check(!blk_crypto_profile_destroy(&fixture.profile),
		"release the pinned MMC keyslot after late deferred completion");
	{
		mmc_command cmd={.opcode=13};
		mmc_command complete_cmd={.opcode=13};
		task*completer=NULL;
		int task_code=0;
		uint8_t sentinel[512];
		fixture.complete_async=true;
		fixture.accepted=NULL;
		completion_init(&fixture.submitted,"mmc-waiter-submitted");
		fixture.host.test_after_done=mmc_test_after_done_delay;
		fixture.ios_calls=0;
		completer=task_create_kernel_ex("mmc-waiter-complete",
			mmc_waiter_complete_task,&fixture,
			TASK_PRIORITY_DEFAULT,false);
		if(completer&&!task_start(completer)){
			r=mmc_send_cmd(&fixture.host,&cmd,NULL);
			{
				int ios_result=mmc_set_ios(&fixture.host,
					400000U,1U,true);
				task_join(completer,&task_code);
				completer=NULL;
				cancel_check(!r&&!ios_result&&!task_code&&
					fixture.ios_calls==1&&
					!fixture.host.completing_requests,
					"publish synchronous completion after host accounting");
			}
		}else{
			if(completer)task_free(completer);
			cancel_check(false,
				"start the synchronous waiter completion task");
		}
		fixture.complete_async=false;
		fixture.host.test_after_done=NULL;
		fixture.host.test_before_cancel=mmc_test_before_cancel_error;
		r=mmc_send_cmd(&fixture.host,&complete_cmd,NULL);
		fixture.host.test_before_cancel=NULL;
		cancel_check(r==EIO&&!fixture.host.active_requests&&
			!fixture.host.completing_requests&&complete_cmd.error==EIO,
			"return the completion error that raced the cancellation deadline");
		memset(sentinel,0xa5,sizeof(sentinel));
		fixture.complete_on_request=true;
		fixture.request_error=EIO;
		fixture.fill_bounce=false;
		fixture.fill_partial=false;
		fixture.aborts=fixture.prepares=fixture.finishes=0;
		r=mmc_read_blocks(&card,0,1,sentinel);
		cancel_check(r==EIO&&sentinel[0]==0xa5&&sentinel[511]==0xa5&&
			!fixture.host.active_requests,
			"leave the caller buffer untouched on a failed read with an untouched bounce buffer");
		memset(sentinel,0xa5,sizeof(sentinel));
		fixture.fill_bounce=true;
		fixture.fill_partial=true;
		fixture.fill_pattern=0x5a;
		r=mmc_read_blocks(&card,0,1,sentinel);
		cancel_check(r==EIO&&sentinel[0]==0xa5&&sentinel[255]==0xa5&&
			sentinel[511]==0xa5,
			"leave the caller buffer untouched on a failed read with a partial bounce buffer");
		fixture.fill_bounce=false;
		fixture.fill_partial=false;
		fixture.request_error=0;
		fixture.complete_on_request=false;
		memset(sentinel,0xa5,sizeof(sentinel));
		signals=signal_state_new();
		if(signals){
			signals->pending=sigmask(SIGUSR1);
			if(current)current->signals=signals;
			fixture.complete_on_abort=true;
			fixture.fill_on_abort=true;
			fixture.fill_pattern=0x5a;
			r=mmc_read_blocks(&card,0,1,sentinel);
			if(current)current->signals=saved;
			signal_state_free(signals);
			cancel_check(r==ETIMEDOUT&&sentinel[0]==0xa5&&
				sentinel[511]==0xa5&&fixture.aborts==1,
				"leave the caller buffer untouched when a pending signal precedes timeout cancellation");
		}else cancel_check(false,
			"allocate a cancellation bounce signal fixture");
		fixture.complete_on_abort=false;
		fixture.fill_on_abort=false;
		{
			mmc_cancel_fixture second={0};
			mmc_command scope_cmd={.opcode=13};
			mmc_data scope_data={.buf=sentinel,.blocks=1,.blksz=512,
				.flags=MMC_DATA_READ};
			second.host=(mmc_host){
				.name="mmc-alloc-scope-test",.dev=&second.dev,
				.ops=&mmc_cancel_test_ops,.max_blk_size=512,
				.max_blk_count=8,.max_req_size=4096,
			};
			spinlock_init(&second.host.lock);
			second.host.registered=true;
			second.complete_on_request=true;
			mmc_test_set_alloc_failure(&fixture.host,true);
			r=mmc_send_cmd(&second.host,&scope_cmd,&scope_data);
			mmc_test_set_alloc_failure(&fixture.host,false);
			cancel_check(r==0&&second.host.registered&&
				!second.host.active_requests&&!second.host.completing_requests,
				"scope the MMC allocation failure switch to its synthetic host");
		}
	}
	out:
	if(slot)blk_crypto_put_keyslot(slot);
	free(buffer);
	fixture.host.registered=false;
	#undef cancel_check
}

static __attribute__((noinline)) void mmc_early_wait_selftest(
	unsigned*passed,unsigned*failed
){
	mmc_cancel_fixture fixture={0};
	mmc_command command={.opcode=13};
	completion ready;
	int r,first,second;
	#define early_check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s",what);}}while(0)
	fixture.host=(mmc_host){
		.name="mmc-early-wait-test",.dev=&fixture.dev,
		.ops=&mmc_cancel_test_ops,.max_blk_size=512,
		.max_blk_count=8,.max_req_size=4096,.bus_width=1,
	};
	spinlock_init(&fixture.host.lock);
	fixture.host.registered=true;
	fixture.complete_async=true;
	completion_init(&ready,"mmc-ready-test");
	complete(&ready);
	sync_test_set_wait_unavailable(true);
	first=wait_for_completion_timeout(&ready,10);
	second=wait_for_completion_timeout(&ready,10);
	r=mmc_send_cmd(&fixture.host,&command,NULL);
	sync_test_set_wait_unavailable(false);
	early_check(first==0&&second==ENOTSUP,
		"check completion before reporting an unavailable timed wait");
	early_check(r==ETIMEDOUT&&fixture.accepted!=NULL&&fixture.aborts==1&&
		fixture.host.active_requests==1&&
		!fixture.host.completing_requests,
		"bound the early-boot wait and retain the live request");
	if(fixture.accepted&&fixture.accepted->done)
		fixture.accepted->done(fixture.accepted);
	early_check(!fixture.host.active_requests&&
		!fixture.host.completing_requests,
		"complete the bounded early-boot request late");
	fixture.host.registered=false;
	#undef early_check
}

typedef struct mmc_crypto_owner_fixture{
	qcom_sdhci sdhci;
	uint8_t host_regs[0x300];
	uint8_t cqe_regs[0x80];
	mmc_host_ops ops;
	mmc_request*retained;
	unsigned requests,aborts;
}mmc_crypto_owner_fixture;

static mmc_crypto_owner_fixture*mmc_crypto_owner_of(mmc_host*host){
	qcom_sdhci*sdhci=container_of(host,qcom_sdhci,host);
	return container_of(sdhci,mmc_crypto_owner_fixture,sdhci);
}

static int mmc_crypto_owner_request(mmc_host*host,mmc_request*request){
	mmc_crypto_owner_fixture*fixture=mmc_crypto_owner_of(host);
	fixture->requests++;
	if(fixture->retained)return EBUSY;
	fixture->retained=request;
	return 0;
}

static int mmc_crypto_owner_abort(mmc_host*host,mmc_request*request){
	mmc_crypto_owner_fixture*fixture=mmc_crypto_owner_of(host);
	(void)request;
	fixture->aborts++;
	return 0;
}

static __attribute__((noinline)) void mmc_crypto_owner_selftest(
	unsigned*passed,unsigned*failed
){
	mmc_crypto_owner_fixture*fixture=zalloc(sizeof(*fixture));
	mmc_card card={0};
	mmc_crypto_ctx crypto_a={
		.data_unit_size=4096,.dun_bytes=4,.slot_index=7,
		.dun={0x11U},.valid=true,
	};
	mmc_crypto_ctx crypto_b={
		.data_unit_size=4096,.dun_bytes=4,.slot_index=9,
		.dun={0x22U},.valid=true,
	};
	uint8_t buf_a[512],buf_b[512];
	signal_state*saved,*signals;
	task*current;
	uint32_t parm,dun;
	int r;
	#define owner_check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s",what);}}while(0)
	if(!fixture){
		owner_check(false,"allocate the MMC crypto ownership fixture");
		return;
	}
	spinlock_init(&fixture->sdhci.lock);
	fixture->sdhci.base=fixture->host_regs;
	fixture->sdhci.cqe_base=fixture->cqe_regs;
	fixture->sdhci.cqe_length=sizeof(fixture->cqe_regs);
	fixture->sdhci.crypto_initialized=true;
	fixture->ops=(mmc_host_ops){
		.request=mmc_crypto_owner_request,
		.cancel_request=mmc_crypto_owner_abort,
		.crypto_prepare=qcom_sdhci_crypto_prepare,
		.crypto_finish=qcom_sdhci_crypto_finish,
	};
	fixture->sdhci.host=(mmc_host){
		.name="mmc-crypto-owner-test",.ops=&fixture->ops,
		.max_blk_size=512,.max_blk_count=8,.max_req_size=4096,
	};
	spinlock_init(&fixture->sdhci.host.lock);
	fixture->sdhci.host.registered=true;
	card.host=&fixture->sdhci.host,card.block_size=512;
	current=task_current(),saved=current?current->signals:NULL;
	signals=signal_state_new();
	if(!signals){
		owner_check(false,"allocate an MMC crypto ownership signal fixture");
		goto out;
	}
	signals->pending=sigmask(SIGUSR1);
	if(current)current->signals=signals;
	memset(buf_a,0xa5,sizeof(buf_a));
	r=mmc_read_blocks_crypto(&card,0,1,buf_a,&crypto_a);
	if(current)current->signals=saved;
	signal_state_free(signals);
	memcpy(&parm,fixture->cqe_regs+0x70,sizeof(parm));
	memcpy(&dun,fixture->cqe_regs+0x74,sizeof(dun));
	owner_check(r==ETIMEDOUT&&fixture->requests==1&&fixture->aborts==1&&
		fixture->retained!=NULL&&(parm&BIT(8))&&(parm&0xffU)==7U&&
		dun==0x11U&&buf_a[0]==0xa5&&buf_a[511]==0xa5,
		"retain an encrypted MMC request and its controller crypto configuration");
	memset(buf_b,0xa5,sizeof(buf_b));
	r=mmc_read_blocks(&card,0,1,buf_b);
	owner_check(r==EBUSY&&fixture->requests==1&&fixture->aborts==1&&
		buf_b[0]==0xa5&&buf_b[511]==0xa5,
		"reject a plaintext read while a retained encrypted request owns crypto");
	r=mmc_read_blocks_crypto(&card,0,1,buf_b,&crypto_b);
	memcpy(&parm,fixture->cqe_regs+0x70,sizeof(parm));
	memcpy(&dun,fixture->cqe_regs+0x74,sizeof(dun));
	owner_check(r==EBUSY&&fixture->requests==1&&fixture->aborts==1&&
		(parm&BIT(8))&&(parm&0xffU)==7U&&dun==0x11U&&
		buf_b[0]==0xa5&&buf_b[511]==0xa5,
		"reject an encrypted read without programming over the retained crypto owner");
	{
		mmc_request*late=fixture->retained;
		fixture->retained=NULL;
		if(late&&late->done)late->done(late);
	}
	memcpy(&parm,fixture->cqe_regs+0x70,sizeof(parm));
	owner_check(!parm&&!fixture->sdhci.crypto_owner&&
		!fixture->sdhci.host.active_requests&&
		!fixture->sdhci.host.completing_requests,
		"clear crypto configuration only when its owner finishes");
out:
	fixture->sdhci.host.registered=false;
	free(fixture);
	#undef owner_check
}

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

static void sdhci_cqe_halt_fail_write(
	cqhci_host*h,unsigned offset,uint32_t value
){
	if(offset==CQHCI_CTL){
		value&=~CQHCI_CTL_CLEAR_ALL_TASKS;
		mmio_write32(h->base+offset,value);
		return;
	}
	sdhci_cqe_test_write(h,offset,value);
}

static void sdhci_test_sdio_handler(mmc_host*host,void*arg){
	(void)host;(void)arg;
}

typedef struct mmc_reserve_fixture{
	qcom_sdhci sdhci;
	uint8_t regs[0x100];
	device dev;
	mmc_host_ops ops;
	completion entered,release;
	void*caller;
	unsigned prepares,finishes;
	bool block,fail_request,bounce_owned;
}mmc_reserve_fixture;

typedef struct mmc_reserve_work{
	mmc_host*host;
	mmc_card*card;
	uint8_t*buffer;
	bool command;
	int result;
}mmc_reserve_work;

static mmc_reserve_fixture*mmc_reserve_of(mmc_host*host){
	qcom_sdhci*sdhci=container_of(host,qcom_sdhci,host);
	return container_of(sdhci,mmc_reserve_fixture,sdhci);
}

static void mmc_reserve_before_submit(mmc_host*host,mmc_request*mrq){
	mmc_reserve_fixture*fixture=mmc_reserve_of(host);
	fixture->bounce_owned=mrq->data&&mrq->data->buf&&
		mrq->data->buf!=fixture->caller;
	if(!fixture->block)return;
	fixture->block=false;
	complete(&fixture->entered);
	while(wait_for_completion(&fixture->release))task_yield();
}

static int mmc_reserve_request(mmc_host*host,mmc_request*request){
	mmc_reserve_fixture*fixture=mmc_reserve_of(host);
	if(fixture->fail_request)return EIO;
	if(request->data&&request->data->buf)
		memset(request->data->buf,0x5a,
			request->data->blocks*request->data->blksz);
	if(request->done)request->done(request);
	return 0;
}

static int mmc_reserve_set_ios(
	mmc_host*host,unsigned clock,unsigned width,bool power
){
	(void)host;(void)clock;(void)width;(void)power;
	return 0;
}

static int mmc_reserve_hw_reset(mmc_host*host){
	(void)host;
	return 0;
}

static int mmc_reserve_crypto_prepare(mmc_host*host,mmc_request*request){
	mmc_reserve_fixture*fixture=mmc_reserve_of(host);
	(void)request;
	fixture->prepares++;
	return 0;
}

static void mmc_reserve_crypto_finish(
	mmc_host*host,mmc_request*request,bool success
){
	mmc_reserve_fixture*fixture=mmc_reserve_of(host);
	(void)request;(void)success;
	fixture->finishes++;
}

static int mmc_reserve_worker_main(void*argument){
	mmc_reserve_work*work=argument;
	if(work->command){
		mmc_command command={.opcode=13};
		work->result=mmc_send_cmd(work->host,&command,NULL);
	}else{
		mmc_crypto_ctx crypto={
			.valid=true,.data_unit_size=4096,.dun_bytes=4,
		};
		work->result=mmc_read_blocks_crypto(
			work->card,0,1,work->buffer,&crypto);
	}
	return 0;
}

static __attribute__((noinline)) void mmc_reserve_removal_selftest(
	unsigned*passed,unsigned*failed
){
	mmc_reserve_fixture*fixture=zalloc(sizeof(*fixture));
	mmc_reserve_work work={0};
	mmc_card card={0};
	uint8_t buffer[512];
	task*worker=NULL;
	int code=0,r;
	#define reserve_check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s",what);}}while(0)
	if(!fixture){
		reserve_check(false,"allocate the MMC reservation fixture");
		return;
	}
	fixture->sdhci.base=fixture->regs;
	fixture->sdhci.dev=&fixture->dev;
	fixture->dev.data=&fixture->sdhci;
	fixture->ops=(mmc_host_ops){
		.request=mmc_reserve_request,
		.set_ios=mmc_reserve_set_ios,
		.hw_reset=mmc_reserve_hw_reset,
		.crypto_prepare=mmc_reserve_crypto_prepare,
		.crypto_finish=mmc_reserve_crypto_finish,
	};
	fixture->sdhci.host=(mmc_host){
		.name="mmc-reserve-removal-test",
		.dev=&fixture->dev,
		.ops=&fixture->ops,
		.max_blk_size=512,.max_blk_count=8,.max_req_size=4096,
	};
	completion_init(&fixture->entered,"mmc-reserve-entered");
	completion_init(&fixture->release,"mmc-reserve-release");
	spinlock_init(&fixture->sdhci.host.lock);
	fixture->sdhci.host.registered=true;
	fixture->sdhci.host.bus_width=1;
	fixture->sdhci.host.test_before_submit=mmc_reserve_before_submit;
	card.host=&fixture->sdhci.host,card.block_size=512;
	fixture->caller=buffer,fixture->block=true;
	work=(mmc_reserve_work){
		.host=&fixture->sdhci.host,.card=&card,.buffer=buffer,
	};
	worker=task_create_kernel_ex("mmc-reserve-worker",
		mmc_reserve_worker_main,&work,TASK_PRIORITY_DEFAULT,false);
	reserve_check(worker&&!task_start(worker),
		"start the reserved MMC request worker");
	reserve_check(!selftest_wait_completion(&fixture->entered)&&
		fixture->bounce_owned&&fixture->prepares==1&&
		fixture->sdhci.host.reserved!=NULL,
		"pause a reserved request with crypto and bounce prepared");
	reserve_check(mmc_remove_host(&fixture->sdhci.host)==EBUSY,
		"reject MMC host removal while a request is reserved");
	reserve_check(mmc_close_host(&fixture->sdhci.host)==EBUSY,
		"reject MMC close while a request is reserved");
	reserve_check(mmc_set_ios(&fixture->sdhci.host,400000U,1U,true)==EBUSY,
		"reject MMC set_ios while a request is reserved");
	reserve_check(mmc_hw_reset(&fixture->sdhci.host)==EBUSY,
		"reject MMC reset while a request is reserved");
	reserve_check(mmc_host_check_idle(&fixture->sdhci.host)==EBUSY,
		"report a reserved MMC host busy");
	reserve_check(qcom_sdhci_remove(&fixture->dev)==EBUSY&&
		fixture->sdhci.host.registered&&
		fixture->sdhci.host.reserved!=NULL&&
		!fixture->sdhci.host.removing,
		"reject SDHCI removal while a request is reserved");
	complete(&fixture->release);
	if(worker)task_join(worker,&code),worker=NULL;
	reserve_check(!code&&work.result==0&&buffer[0]==0x5a&&
		buffer[511]==0x5a&&fixture->finishes==1&&
		!fixture->sdhci.host.reserved&&
		!fixture->sdhci.host.active_requests&&
		!fixture->sdhci.host.completing_requests,
		"complete the reserved request and preserve caller data");
	completion_reinit(&fixture->entered);
	completion_reinit(&fixture->release);
	fixture->block=true,fixture->fail_request=true;
	work.command=true,work.result=EIO;
	worker=task_create_kernel_ex("mmc-reserve-unwind",
		mmc_reserve_worker_main,&work,TASK_PRIORITY_DEFAULT,false);
	reserve_check(worker&&!task_start(worker),
		"start the reserved MMC unwind worker");
	if(!selftest_wait_completion(&fixture->entered))
		complete(&fixture->release);
	if(worker)task_join(worker,&code),worker=NULL;
	reserve_check(!code&&work.result==EIO&&
		!fixture->sdhci.host.reserved&&
		!fixture->sdhci.host.active_requests&&
		!fixture->sdhci.host.completing_requests&&
		fixture->finishes==1,
		"unwind the host reservation on submission failure");
	r=qcom_sdhci_remove(&fixture->dev);
	reserve_check(!r&&!fixture->sdhci.host.registered,
		"retry SDHCI removal after the reservation unwinds");
	free(fixture);
	#undef reserve_check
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
	mmc_cancel_selftest(&passed,&failed);
	mmc_early_wait_selftest(&passed,&failed);
	mmc_crypto_owner_selftest(&passed,&failed);
	mmc_reserve_removal_selftest(&passed,&failed);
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
	qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_ok);
	{
		qcom_sdhci *other=zalloc(sizeof(*other));
		uint8_t *other_regs=zalloc(0x100);
		if(other&&other_regs){
			other->base=other_regs;
			r=qcom_sdhci_reset_controller(other,SDHCI_RESET_CMD);
			check(r==ETIMEDOUT&&
				(other_regs[SDHCI_SOFTWARE_RESET]&SDHCI_RESET_CMD),
				"keep an unrelated SDHCI controller on hardware status while a reset hook is active");
		}else check(false,"allocate a second SDHCI reset fixture");
		free(other_regs),free(other);
	}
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
				check(!mmc_add_host(&sdhci->host),"register the SDCC test host");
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
				{
					mmc_data data={.buf=buffer,.blocks=1,.blksz=512,.flags=MMC_DATA_READ};
					unsigned calls=done.calls,maps=dma->maps,unmaps=dma->unmaps;
					request.data=&data,command.opcode=17;
					data.error=0,command.error=0;
					sdhci->adma64=true,sdhci->descriptor_size=12;
					sdhci->adma_dma=0x100000,dma->fail_map=false;
					r=qcom_sdhci_request(&sdhci->host,&request);
					check(!r,"accept a mapped request for SDHCI reset failure");
					flush_workqueue(sdhci->request_wq);
					qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_DATA_TIMEOUT);
					flags=spinlock_lock_irqsave(&interrupt_lock);
					(void)qcom_sdhci_hc_irq(0,sdhci);
					spinlock_unlock_irqrestore(&interrupt_lock,flags);
					qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_fail);
					flush_workqueue(sdhci->request_wq);
					check(sdhci->request==&request&&sdhci->mapped&&
						dma->live==1&&dma->maps==maps+1&&
						dma->unmaps==unmaps&&done.calls==calls&&
						sdhci->reset_pending,
						"retain SDHCI request and DMA mapping when reset times out");
					check(qcom_sdhci_request(&sdhci->host,&request)==EBUSY,
						"block new SDHCI transfers while reset is pending");
					qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_ok);
					check(!qcom_sdhci_quiesce(sdhci)&&!sdhci->request&&
						!sdhci->mapped&&done.calls==calls+1&&
						!done.atomic&&dma->unmaps==unmaps+1&&
						dma->live==0&&data.error==ETIMEDOUT,
						"retry SDHCI reset before releasing the mapped request");
				}
				{
					mmc_command prep_cmd={.opcode=17,
						.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
					mmc_data prep_data={.buf=buffer,.blocks=1,.blksz=512,
						.flags=MMC_DATA_READ};
					mmc_request prep_request={.cmd=&prep_cmd,
						.data=&prep_data,.done=sdhci_test_complete,
						.private=&done};
					unsigned calls=done.calls,unmaps=dma->unmaps;
					uint64_t prep_start=timer_read_milliseconds();
					uint64_t prep_elapsed=0;
					uint32_t transfer=mmio_read32(regs+SDHCI_TRANSFER_MODE);
					completion_init(&dma->map_entered,"sdhci-block-map-entered");
					completion_init(&dma->map_release,"sdhci-block-map-release");
					qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_ok);
					sdhci->adma64=true,sdhci->descriptor_size=12;
					sdhci->adma_dma=0x100000,dma->fail_map=false;
					__atomic_store_n(&dma->block_map,true,__ATOMIC_RELEASE);
					r=mmc_submit_request(&sdhci->host,&prep_request);
					check(!r,"submit a request whose prepare blocks in DMA mapping");
					if(!r){
						check(!selftest_wait_completion(&dma->map_entered),
							"block the SDHCI prepare worker inside DMA mapping");
						r=mmc_cancel_request(&sdhci->host,&prep_request,ETIMEDOUT);
						if(timer_is_initialized())
							prep_elapsed=timer_read_milliseconds()-prep_start;
						check(r==ETIMEDOUT&&
							(!timer_is_initialized()||
							(prep_elapsed>=QCOM_SDCC_RELEASE_TIMEOUT_MS&&
							prep_elapsed<QCOM_SDCC_RELEASE_TIMEOUT_MS+2000U))&&
							prep_request.core_active&&
							sdhci->request==&prep_request&&sdhci->preparing&&
							sdhci->cancel_request,
							"return a bounded cancel while a prepare worker is blocked");
						check(qcom_sdhci_release(sdhci)==EBUSY&&
							sdhci->request_wq!=NULL&&
							sdhci->request==&prep_request&&dma->live==0,
							"return EBUSY with resources intact when SDHCI release cannot hand off");
						check(mmio_read32(regs+SDHCI_TRANSFER_MODE)==transfer,
							"do not issue a command before a blocked prepare observes cancel");
						complete(&dma->map_release);
						flush_workqueue(sdhci->request_wq);
						check(done.calls==calls+1&&!prep_request.core_active&&
							!prep_request.core_completing&&!sdhci->request&&
							!sdhci->mapped&&!sdhci->preparing&&
							dma->unmaps==unmaps+1&&dma->live==0&&
							prep_cmd.error==ETIMEDOUT,
							"observe cancellation after a blocked prepare and retire the request once");
					}else __atomic_store_n(&dma->block_map,false,__ATOMIC_RELEASE);
				}
				{
					qcom_sdhci *remove=zalloc(sizeof(*remove));
					uint8_t *remove_regs=zalloc(0x1000);
					uint8_t *remove_cqe_regs=zalloc(0x1000);
					qcom_ice remove_ice={0};
					mmc_command rcmd={.opcode=17,
						.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
					mmc_data rdata={.buf=buffer,.blocks=1,.blksz=512,
						.flags=MMC_DATA_READ};
					sdhci_test_done rdone={0};
					mmc_request rreq={.cmd=&rcmd,.data=&rdata,
						.done=sdhci_test_complete,.private=&rdone};
					device remove_dev={0};
					unsigned unmaps=dma->unmaps;
					unsigned live=dma->live;
					if(!remove||!remove_regs||!remove_cqe_regs){
						check(false,"allocate the SDHCI removal fixture");
					}else{
						remove_dev.data=remove;
						remove->base=remove_regs;
						remove->dev=&dma->consumer;
						remove->host.name="sdhci-remove-test";
						remove->host.dev=&dma->consumer;
						remove->host.ops=&qcom_sdhci_mmc_ops;
						remove->host.max_blk_size=512;
						remove->host.max_blk_count=64;
						remove->host.max_req_size=32768;
						spinlock_init(&remove->lock);
						spinlock_init(&remove->pwr_lock);
						remove->adma64=true,remove->descriptor_size=12;
						remove->cqe_base=remove_cqe_regs;
						remove->cqe_length=0x1000;
						remove->adma=dma_alloc_coherent(&dma->consumer,
							QCOM_SDCC_ADMA_DESCS*sizeof(*remove->adma),
							&remove->adma_dma);
						spinlock_init(&remove_ice.lock);
						remove_ice.provider=true,remove_ice.ready=true;
						remove_ice.users=1,remove->ice=&remove_ice;
						if(!remove->adma||blk_crypto_profile_init(&remove->crypto,1)){
							check(false,"initialise the SDHCI removal fixture");
						}else{
							remove->crypto_initialized=true;
							remove->host.caps|=MMC_CAP_MMC_CRYPTO;
							remove->cqe_ops=(cqhci_ops){
								.alloc=sdhci_cqe_test_alloc,
								.free=sdhci_cqe_test_free,
								.write=sdhci_cqe_halt_fail_write,
							};
							sdhci_cqe_allocs=0;
							if(qcom_sdhci_init_work(remove)||
							   qcom_sdhci_cqe_init(remove)){
								check(false,"initialise SDHCI removal dependencies");
							}else{
								unmaps=dma->unmaps;
								live=dma->live;
								qcom_sdhci_test_set_reset_hook(remove,
									sdhci_test_reset_fail);
								check(!mmc_add_host(&remove->host),
									"register the SDHCI removal host");
								r=mmc_submit_request(&remove->host,&rreq);
								check(!r,"submit a mapped request for SDHCI removal");
								if(!r){
									flush_workqueue(remove->request_wq);
									qcom_write32(remove,SDHCI_INT_STATUS,
										SDHCI_INT_DATA_TIMEOUT);
									flags=spinlock_lock_irqsave(&interrupt_lock);
									(void)qcom_sdhci_hc_irq(0,remove);
									spinlock_unlock_irqrestore(&interrupt_lock,flags);
									flush_workqueue(remove->request_wq);
									check(remove->request==&rreq&&remove->mapped&&
										dma->live==live+1&&rdone.calls==0,
										"retain a mapped SDHCI request after reset timeout");
									r=qcom_sdhci_remove(&remove_dev);
									check(r==ETIMEDOUT&&remove->host.registered&&
										remove->request==&rreq&&remove->mapped&&
										dma->live==live+1&&rdone.calls==0&&
										dma->unmaps==unmaps&&remove->adma!=NULL&&
										remove->crypto_initialized&&
										remove->crypto.initialized&&
										remove->ice==&remove_ice&&
										remove_ice.users==1&&
										remove->cqe_initialized,
										"retain SDHCI dependencies and DMA when removal reset fails");
						qcom_sdhci_test_set_reset_hook(remove,
							sdhci_test_reset_fail);
						r=qcom_sdhci_remove(&remove_dev);
						check(r==ENODEV&&remove->host.registered&&
							remove->request==&rreq&&remove->mapped&&
							dma->live==live+1&&dma->unmaps==unmaps&&
							remove->adma!=NULL,
							"keep ENODEV and the mapped request after a second reset failure");
									{
										mmc_command probe_cmd={.opcode=8};
										mmc_request probe={.cmd=&probe_cmd};
										check(mmc_submit_request(&remove->host,&probe)==ENODEV,
											"close SDHCI admission while removal is pending");
									}
									qcom_sdhci_test_set_reset_hook(remove,
										sdhci_test_reset_ok);
									remove->cqe.qcnt=1;
									r=qcom_sdhci_remove(&remove_dev);
									check(r==EBUSY&&remove->host.registered&&
										!remove->request&&!remove->mapped&&
										rdone.calls==1&&dma->unmaps==unmaps+1&&
										dma->live==live&&remove->adma!=NULL&&
										remove->crypto_initialized&&
										remove->crypto.initialized&&
										remove->ice==&remove_ice&&
										remove_ice.users==1&&
										remove->cqe_initialized&&
										remove->cqe.qcnt==1,
										"retain SDHCI dependencies while CQE queue is busy");
									remove->cqe.qcnt=0;
									remove->cqe.enabled=true,remove->cqe.halted=false;
									r=qcom_sdhci_remove(&remove_dev);
									check(r==EBUSY&&remove->host.registered&&
										remove->adma!=NULL&&
										remove->crypto_initialized&&
										remove->crypto.initialized&&
										remove->ice==&remove_ice&&
										remove_ice.users==1&&
										remove->cqe_initialized&&
										!remove->cqe.halted,
										"retain SDHCI dependencies when CQE halt fails");
									remove->cqe_ops.write=sdhci_cqe_test_write;
									remove->host.sdio_irq_handler=
										sdhci_test_sdio_handler;
									r=qcom_sdhci_remove(&remove_dev);
									check(r==EBUSY&&remove->host.registered&&
										remove->adma!=NULL&&
										remove->crypto_initialized&&
										remove->ice==&remove_ice&&
										remove_ice.users==1&&
										remove->cqe_initialized,
										"retain SDHCI dependencies while SDIO IRQ is registered");
									remove->host.sdio_irq_handler=NULL;
									remove->host.completing_requests=1;
									r=qcom_sdhci_remove(&remove_dev);
									check(r==EBUSY&&remove->host.registered&&
										remove->adma!=NULL&&
										remove->crypto_initialized&&
										remove->ice==&remove_ice&&
										remove->cqe_initialized,
										"retain SDHCI dependencies while a request is completing");
									remove->host.completing_requests=0;
									r=qcom_sdhci_remove(&remove_dev);
									check(!r&&!remove->host.registered&&
										!remove->request&&!remove->mapped&&
										rdone.calls==1&&dma->unmaps==unmaps+2&&
										dma->live==live-1&&remove->request_wq==NULL&&
										remove->adma==NULL&&
										!remove->crypto_initialized&&
										!remove->crypto.initialized&&
										remove->ice==NULL&&remove_ice.users==0&&
										!remove->cqe_initialized,
										"retry SDHCI removal after reset and dependencies recover");
								}
							}
						}
					}
					if(remove&&remove->host.registered){
						qcom_sdhci_test_set_reset_hook(remove,
							sdhci_test_reset_ok);
						(void)qcom_sdhci_remove(&remove_dev);
					}
					qcom_sdhci_test_set_reset_hook(remove,NULL);
					if(remove&&remove->ice)qcom_ice_put(remove->ice);
					free(remove_cqe_regs),free(remove_regs),free(remove);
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
			completion core_release;
			completion_init(&core_release,"sdhci-core-release");
			mmc_request core_request={.cmd=&command,.done=sdhci_test_complete,
				.private=&done,.core_release=&core_release};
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
				check(!core_request.core_active&&!core_request.core_completing&&
					done.core_completing&&!done.core_released&&
					wait_for_completion_timeout(&core_release,1)==0,
					"core request release follows the completion handoff");
				{
					mmc_command timeout_command={.opcode=8,
						.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
					mmc_request timeout_request={.cmd=&timeout_command};
					r=mmc_submit_request(&sdhci->host,&timeout_request);
					check(!r,"accept a request for cancellation injection");
					if(!r){
						flush_workqueue(sdhci->request_wq);
						r=mmc_cancel_request(&sdhci->host,&timeout_request,
							ETIMEDOUT);
						check(r==ETIMEDOUT&&!timeout_request.core_active&&
							!timeout_request.core_completing&&
							timeout_command.error==ETIMEDOUT,
							"cancel an accepted request and wait for driver handoff");
					}
				}
				{
					sdhci_block_done block={0};
					sdhci_test_done bdone={0};
					mmc_command a_cmd={.opcode=8,
						.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
					mmc_command b_cmd={.opcode=8,
						.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE};
					mmc_request a_req={.cmd=&a_cmd,
						.done=sdhci_block_complete,.private=&block};
					mmc_request b_req={.cmd=&b_cmd,
						.done=sdhci_test_complete,.private=&bdone};
					completion_init(&block.entered,"sdhci-block-done-entered");
					completion_init(&block.release,"sdhci-block-done-release");
					block.block=true;
					qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_ok);
					r=mmc_submit_request(&sdhci->host,&a_req);
					check(!r,"submit a request with a blocked completion callback");
					if(!r){
						flush_workqueue(sdhci->request_wq);
						qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
						flags=spinlock_lock_irqsave(&interrupt_lock);
						(void)qcom_sdhci_hc_irq(0,sdhci);
						spinlock_unlock_irqrestore(&interrupt_lock,flags);
						check(!selftest_wait_completion(&block.entered),
							"block SDHCI completion work in the response callback");
						check(qcom_sdhci_release(sdhci)==EBUSY&&
							sdhci->request_wq!=NULL&&!sdhci->request,
							"return EBUSY with resources intact while an SDHCI completion worker is blocked");
						r=mmc_submit_request(&sdhci->host,&b_req);
						check(!r&&sdhci->request==&b_req&&sdhci->preparing,
							"accept a second SDHCI request while the completion worker is blocked");
						if(!r){
							r=sdhci->host.ops->cancel_request(&sdhci->host,&a_req);
							check(r==ENOENT&&sdhci->request==&b_req&&
								sdhci->preparing&&
								work_pending(&sdhci->prepare_work),
								"ignore a late abort for a completed request without dequeuing the next prepare");
						}
						block.block=false;
						complete(&block.release);
						flush_workqueue(sdhci->request_wq);
						if(sdhci->request==&b_req){
							qcom_write32(sdhci,SDHCI_INT_STATUS,
								SDHCI_INT_RESPONSE);
							flags=spinlock_lock_irqsave(&interrupt_lock);
							(void)qcom_sdhci_hc_irq(0,sdhci);
							spinlock_unlock_irqrestore(&interrupt_lock,flags);
							flush_workqueue(sdhci->request_wq);
						}
						check(block.calls==1&&bdone.calls==1&&
							!a_req.core_active&&!a_req.core_completing&&
							!b_req.core_active&&!b_req.core_completing&&
							!sdhci->request&&!bdone.atomic,
							"complete the next SDHCI request after ignoring the late abort");
					}
				}
				check(!mmc_remove_host(&sdhci->host),
					"host removal succeeds after the request retires");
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
	if(sdhci->request_wq){
		mmc_command release_cmd={
			.opcode=8,.flags=MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE,
		};
		mmc_request release_request={
			.cmd=&release_cmd,.done=sdhci_test_complete,.private=&done,
		};
		unsigned calls=done.calls;
			qcom_sdhci_test_set_reset_hook(sdhci,sdhci_test_reset_ok);
		r=qcom_sdhci_request(&sdhci->host,&release_request);
		check(!r,"accept an SDHCI request before busy release");
		if(!r){
			flush_workqueue(sdhci->request_wq);
			check(qcom_sdhci_release(sdhci)==EBUSY&&
				sdhci->request==&release_request&&
				sdhci->request_wq!=NULL,
				"return EBUSY from SDHCI release while a request is pending");
			qcom_write32(sdhci,SDHCI_RESPONSE,0x1aa);
			qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
			flags=spinlock_lock_irqsave(&interrupt_lock);
			(void)qcom_sdhci_hc_irq(0,sdhci);
			spinlock_unlock_irqrestore(&interrupt_lock,flags);
			flush_workqueue(sdhci->request_wq);
			check(done.calls==calls+1&&!sdhci->request,
				"complete the SDHCI request for a release retry");
		}
	}
	qcom_sdhci_test_set_reset_hook(sdhci,NULL);
	check(!qcom_sdhci_release(sdhci)&&!sdhci->request_wq,
		"complete SDHCI release after the pending request retires");
	mm_mem_free(buffer);
	free(regs),free(sdhci);
	log_info("=== SDCC work self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_work,"qcom-sdhci-work","SDCC request context",qcom_sdhci_work_selftest,SELFTEST_DEFAULT);
