/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block subsystem self test
 *
 */

#define TAG "block-test"
#include<crc.h>
#include<fcntl.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/block-volume.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>
#include"../../drivers/storage/block/block-inventory-private.h"
#include"../../drivers/storage/block/block-partition-private.h"
#include"../../drivers/storage/block/virtio-block-private.h"
#include"../../drivers/storage/nvme/nvme.h"
#include"../../drivers/pci/pci-internal.h"

static bool block_test_wait_mutex_waiter(mutex*lock){
	uint64_t deadline=timer_read_milliseconds()+selftest_wait_budget();
	for(;;){
		bool waiting;
		sched_lock_acquire();
		waiting=lock->wait.waiters.count!=0;
		sched_lock_release();
		if(waiting)return true;
		if(timer_is_initialized()&&timer_read_milliseconds()>=deadline)
			return false;
		task_yield();
	}
}
#include"../../uefi/loader/uefi_loader.h"

#undef TAG
#include"../fs/fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "block-test"
/* a fake NVMe BAR has to reach the doorbells */
#define BLOCK_TEST_NVME_BAR (NVME_REG_DBS+0x20U)

extern int fat_probe_metadata(void*source,fs_volume_metadata*metadata);
#ifdef CONFIG_FULL_SELFTEST
extern void block_raw_write_test_set_hook(void(*hook)(void));
#endif

static size_t passed,failed;

typedef struct block_transaction_writer{
	gendisk*disk;
	void*owner;
	completion entered,release;
	int result;
}block_transaction_writer;

typedef struct mutex_owner_fixture{
	mutex lock;
	completion locked,release;
	int result;
}mutex_owner_fixture;

static int mutex_owner_task(void*argument){
	mutex_owner_fixture*test=argument;
	test->result=mutex_lock(&test->lock);
	complete(&test->locked);
	while(wait_for_completion(&test->release))task_yield();
	return 0;
}

static int block_transaction_writer_task(void*argument){
	block_transaction_writer*test=argument;
	bool took_lock;
	test->result=blk_raw_write_begin_owner(test->disk,test->owner,test->owner,&took_lock);
	if(!test->result){
		complete(&test->entered);
		while(wait_for_completion(&test->release))task_yield();
		blk_raw_write_end_owner(test->disk,test->owner,test->owner,took_lock);
	}
	return 0;
}

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static void block_test_store_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
	data[3]=(uint8_t)(value>>24);
}

static void block_test_store_le16(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
}

static void block_test_store_le64(uint8_t*data,uint64_t value){
	block_test_store_le32(data,(uint32_t)value);
	block_test_store_le32(data+4U,(uint32_t)(value>>32));
}

static void block_test_store_utf16_name(uint8_t*entry,const char*name){
	for(size_t i=0;name[i]&&i<36U;i++){
		entry[56U+i*2U]=(uint8_t)name[i];
		entry[57U+i*2U]=0;
	}
}

static void block_test_nvme_identity(void){
	static nvme_id_namespace namespace;
	blk_disk_identity identity;
	uint8_t descriptors[20];
	memzero(&namespace,sizeof(namespace));
	memzero(&identity,sizeof(identity));
	for(size_t i=0;i<16U;i++)namespace.namespace_guid[i]=(uint8_t)(0x11U+i);
	for(size_t i=0;i<8U;i++)namespace.eui64[i]=(uint8_t)(0x01U+i);
	nvme_namespace_identity(&identity,&namespace,NULL,0);
	check(!strcmp(identity.designator,
		"eui.1112131415161718191a1b1c1d1e1f20"),
		"prefer an NVMe namespace NGUID over EUI64");
	memzero(&identity,sizeof(identity));
	descriptors[0]=3U,descriptors[1]=16U;
	for(size_t i=0;i<16U;i++)descriptors[4U+i]=(uint8_t)i;
	nvme_namespace_identity(&identity,&namespace,descriptors,sizeof(descriptors));
	check(!strcmp(identity.designator,
		"uuid.00010203-0405-0607-0809-0a0b0c0d0e0f")&&
		identity.namespace_uuid[0]==0U&&identity.namespace_uuid[15]==15U&&
		identity.namespace_nguid[0]==0x11U&&identity.eui64[0]==1U,
		"prefer an NVMe namespace UUID and keep all three identifiers separate");
	memzero(&namespace,sizeof(namespace));
	for(size_t i=0;i<8U;i++)namespace.eui64[i]=(uint8_t)(0xa0U+i);
	memzero(&identity,sizeof(identity));
	nvme_namespace_identity(&identity,&namespace,NULL,0);
	check(!strcmp(identity.designator,"eui.a0a1a2a3a4a5a6a7"),
		"format an NVMe EUI64 as a udev eui identifier");
}

typedef struct block_nvme_wait_sim{
	unsigned disable_waits;
	int enable_result;
	int disable_first,disable_next;
}block_nvme_wait_sim;

static block_nvme_wait_sim*block_test_nvme_wait_active;
static void block_test_nvme_io_complete(nvme_queue*q);

static int block_test_nvme_wait_hook(
	nvme_controller*controller,uint32_t mask,uint32_t value
){
	block_nvme_wait_sim*sim=block_test_nvme_wait_active;
	(void)controller;
	if(!sim)return NVME_TEST_WAIT_NORMAL;
	if(mask==NVME_CSTS_READY&&value==NVME_CSTS_READY)
		return sim->enable_result;
	if(mask==NVME_CSTS_READY&&value==0)
		return sim->disable_waits++?sim->disable_next:sim->disable_first;
	return NVME_TEST_WAIT_NORMAL;
}

static bool block_test_nvme_queues(nvme_controller*c,device*dev,uint16_t depth){
	nvme_queue*q;
	for(unsigned i=0;i<2;i++){
		q=i?&c->io:&c->admin;
		q->controller=c,q->id=i,q->depth=depth,q->completion_phase=1;
		mutex_init(&q->lock,i?"nvme-io":"nvme-admin");
		spinlock_init(&q->irq_lock);
		completion_init(&q->irq_event,
			i?"nvme-io-irq-test":"nvme-admin-irq-test");
		q->submission=dma_alloc_coherent(dev,
			depth*sizeof(*q->submission),&q->submission_dma);
		q->completion=dma_alloc_coherent(dev,
			depth*sizeof(*q->completion),&q->completion_dma);
		q->prp_list=dma_alloc_coherent(dev,
			NVME_PAGE_SIZE,&q->prp_list_dma);
		if(!q->submission||!q->completion||!q->prp_list)return false;
	}
	return true;
}

static __attribute__((noinline)) void block_test_nvme_stop_ownership(void){
	nvme_controller controller={0};
	device dma_device={0};
	static uint8_t regs[BLOCK_TEST_NVME_BAR];
	block_nvme_wait_sim sim={0};
	nvme_controller plain={0};
	device plain_dma={0};
	static uint8_t plain_regs[BLOCK_TEST_NVME_BAR];
	dma_addr_t dma=UINT64_MAX;
	void*buffer;
	int r;
	memzero(regs,sizeof(regs));
	memzero(plain_regs,sizeof(plain_regs));
	buffer=dma_alloc_coherent(&dma_device,NVME_PAGE_SIZE,&dma);
	if(!buffer){
		check(false,"allocate an NVMe ownership fixture");
		return;
	}
	mutex_init(&controller.controller_lock,"nvme-stop-test");
	controller.bar=regs,controller.dma_device=&dma_device,controller.enabled=true;
	controller.ready_timeout=1,controller.data_buffer=buffer,controller.data_dma=dma;
	mmio_write32(regs+NVME_REG_CC,NVME_CC_ENABLE);
	mmio_write32(regs+NVME_REG_CSTS,NVME_CSTS_READY);
	r=nvme_controller_stop(&controller);
	check(r==ETIMEDOUT&&controller.enabled&&controller.stopping&&
		controller.data_buffer==buffer&&dma_device_has_mappings(&dma_device),
		"retain NVMe DMA ownership when disable times out");
	r=nvme_controller_stop(&controller);
	check(r==ETIMEDOUT&&controller.enabled&&controller.stopping&&
		controller.data_buffer==buffer&&dma_device_has_mappings(&dma_device),
		"confirm NVMe RDY on a second stop with CC.EN already clear");
	mmio_write32(regs+NVME_REG_CSTS,0);
	r=nvme_controller_stop(&controller);
	check(!r&&!controller.enabled&&!controller.stopping&&!controller.data_buffer&&
		!dma_device_has_mappings(&dma_device),
		"release NVMe DMA after a retried stop confirms RDY clear");

	memzero(regs,sizeof(regs));
	controller.bar=regs,controller.dma_device=&dma_device,controller.ready_timeout=1;
	controller.capabilities=BIT(37);
	if(!block_test_nvme_queues(&controller,&dma_device,2)){
		check(false,"allocate NVMe reinitialize queues");
		(void)nvme_controller_stop(&controller);
		return;
	}
	controller.enabled=true,controller.failed=false;
	mmio_write32(regs+NVME_REG_CC,NVME_CC_ENABLE);
	mmio_write32(regs+NVME_REG_CSTS,NVME_CSTS_READY);
	sim=(block_nvme_wait_sim){.disable_first=ETIMEDOUT,.disable_next=ETIMEDOUT};
	block_test_nvme_wait_active=&sim;
	nvme_test_set_wait_hook(&controller,block_test_nvme_wait_hook);
	mutex_init(&plain.controller_lock,"nvme-plain-test");
	plain.bar=plain_regs,plain.dma_device=&plain_dma,plain.enabled=true;
	plain.ready_timeout=1;
	mmio_write32(plain_regs+NVME_REG_CC,NVME_CC_ENABLE);
	mmio_write32(plain_regs+NVME_REG_CSTS,0);
	r=nvme_controller_stop(&plain);
	check(!r&&!plain.enabled&&!plain.stopping,
		"keep an unrelated NVMe controller on hardware status while a wait hook is active");
	r=nvme_controller_reinitialize(&controller);
	check(r==ETIMEDOUT&&controller.enabled&&controller.failed&&
		sim.disable_waits==1U,
		"retain NVMe ownership when reinitialize disable times out");

	controller.enabled=true,controller.failed=false;
	sim=(block_nvme_wait_sim){.enable_result=ETIMEDOUT};
	r=nvme_controller_reinitialize(&controller);
	check(r==ETIMEDOUT&&controller.failed&&!controller.enabled&&
		sim.disable_waits==2U,
		"clear NVMe ownership after a reinitialize enable timeout disables RDY");

	controller.enabled=true,controller.failed=false;
	sim=(block_nvme_wait_sim){
		.enable_result=ETIMEDOUT,.disable_first=0,.disable_next=ETIMEDOUT,
	};
	r=nvme_controller_reinitialize(&controller);
	check(r==ETIMEDOUT&&controller.failed&&controller.enabled&&
		sim.disable_waits==2U,
		"retain NVMe ownership when reinitialize enable and disable time out");

	controller.admin.test_before_wait=block_test_nvme_io_complete;
	for(unsigned polling=0;polling<2;polling++){
		controller.enabled=true,controller.failed=false,controller.polling=polling;
		sim=(block_nvme_wait_sim){0};
		mmio_write32(regs+NVME_REG_INTMS,0);
		mmio_write32(regs+NVME_REG_INTMC,0);
		r=nvme_controller_reinitialize(&controller);
		check(!r&&mmio_read32(regs+NVME_REG_INTMS)==UINT32_MAX&&
			mmio_read32(regs+NVME_REG_INTMC)==(polling?0:UINT32_MAX),
			polling?"keep the interrupts of a polled NVMe controller masked":
			"unmask the NVMe interrupts masked for a reinitialize");
	}
	controller.admin.test_before_wait=NULL,controller.polling=false;
	block_test_nvme_wait_active=NULL;
	nvme_test_set_wait_hook(&controller,NULL);
	mmio_write32(regs+NVME_REG_CSTS,0);
	r=nvme_controller_stop(&controller);
	check(!r&&!controller.enabled&&!dma_device_has_mappings(&dma_device),
		"release NVMe reinitialize queues after a later stop confirms RDY");
}

static __attribute__((noinline)) void block_test_nvme_start_failure(void){
	nvme_controller controller={0};
	device dma_device={0};
	static uint8_t regs[BLOCK_TEST_NVME_BAR];
	block_nvme_wait_sim sim={
		.disable_first=ETIMEDOUT,.disable_next=ETIMEDOUT,
	};
	uint64_t cap=64ULL|((uint64_t)1<<24)|((uint64_t)1<<32)|((uint64_t)1<<37);
	int r;
	memzero(regs,sizeof(regs));
	mutex_init(&controller.controller_lock,"nvme-start-test");
	controller.bar=regs,controller.dma_device=&dma_device;
	mmio_write64(regs+NVME_REG_CAP,cap);
	block_test_nvme_wait_active=&sim;
	nvme_test_set_wait_hook(&controller,block_test_nvme_wait_hook);
	r=nvme_controller_start(&controller);
	check(r==ETIMEDOUT&&controller.enabled&&controller.stopping&&
		dma_device_has_mappings(&dma_device),
		"propagate NVMe start disable failure and retain queue ownership");
	block_test_nvme_wait_active=NULL;
	nvme_test_set_wait_hook(&controller,NULL);
	mmio_write32(regs+NVME_REG_CSTS,0);
	r=nvme_controller_stop(&controller);
	check(!r&&!controller.enabled&&!controller.stopping&&
		!dma_device_has_mappings(&dma_device),
		"release NVMe start failure queues after RDY clears");
}

static void block_test_nvme_dev_numbers(void){
	dev_t first,second,partition;
	check(!nvme_namespace_dev_number(0,1,&first),
		"allocate an NVMe namespace device number");
	check(!nvme_namespace_dev_number(0,2,&second)&&
		major(first)!=BLOCK_EXTENDED_MAJOR&&
		minor(first)+BLOCK_MAX_PARTITIONS<=minor(second),
		"separate namespace partitions from the next NVMe namespace");
	partition=makedev(major(first),minor(first)+BLOCK_LEGACY_PARTITIONS);
	check(partition!=second,"keep a namespace partition distinct from namespace 2");
	check(nvme_namespace_dev_number(0,0,&partition)==EINVAL,
		"reject an invalid NVMe namespace id");
	check(nvme_namespace_dev_number(UINT_MAX,1,&partition)==ENOSPC,
		"reject an NVMe minor range that overflows the device encoding");
}

typedef struct block_nvme_event_work{
	nvme_queue*queue;
	uint32_t timeout_ms;
	int result;
}block_nvme_event_work;

static completion*block_test_nvme_event_entered;

static void block_test_nvme_event_hook(nvme_queue*q){
	q->test_before_wait=NULL;
	if(block_test_nvme_event_entered)
		complete(block_test_nvme_event_entered);
}

static void block_test_nvme_io_complete(nvme_queue*q){
	nvme_completion*completion;
	uint16_t head,tail;
	head=q->completion_head;
	tail=(q->submission_tail+q->depth-1U)%q->depth;
	completion=&q->completion[head];
	completion->command_id=q->submission[tail].command_id;
	completion->status=nvme_le16(q->completion_phase);
	mem_barrier();
	(void)nvme_test_irq(q->controller);
}

static int block_test_nvme_event_task(void*argument){
	block_nvme_event_work*work=argument;
	nvme_command command={0};
	nvme_completion completion={0};
	work->result=nvme_queue_command_timeout(
		work->queue,&command,&completion,work->timeout_ms);
	return 0;
}

static __attribute__((noinline)) void block_test_nvme_event_wait(void){
	nvme_controller controller={0};
	device dma_device={0};
	static uint8_t regs[BLOCK_TEST_NVME_BAR];
	block_nvme_event_work work={0};
	completion entered;
	nvme_completion*completion;
	task*worker=NULL;
	int code=0;
	memzero(regs,sizeof(regs));
	mutex_init(&controller.controller_lock,"nvme-event-test");
	controller.bar=regs,controller.dma_device=&dma_device;
	controller.enabled=true,controller.ready_timeout=1;
	if(!block_test_nvme_queues(&controller,&dma_device,2)){
		check(false,"allocate NVMe event wait queues");
		(void)nvme_controller_stop(&controller);
		return;
	}
	completion_init(&entered,"nvme-event-entered");
	block_test_nvme_event_entered=&entered;
	controller.io.test_before_wait=block_test_nvme_event_hook;
	work=(block_nvme_event_work){
		.queue=&controller.io,.timeout_ms=20,.result=EIO,
	};
	worker=task_create_kernel_ex("nvme-event-timeout",
		block_test_nvme_event_task,&work,TASK_PRIORITY_DEFAULT,false);
	if(worker&&!task_start(worker)){
		if(!selftest_wait_completion(&entered)){
			completion=controller.io.completion;
			completion[0].command_id=
				controller.io.submission[0].command_id;
			completion[0].status=nvme_le16(1U);
			mem_barrier();
		}else check(false,"enter the NVMe completion event wait");
		if(worker)task_join(worker,&code),worker=NULL;
		check(!code&&work.result==ETIMEDOUT,
			"time out a posted NVMe completion without its interrupt event");
	}else{
		if(worker)task_free(worker);
		check(false,"start the NVMe completion event worker");
	}
	block_test_nvme_event_entered=NULL;
	controller.io.test_before_wait=NULL;
	memzero(controller.io.submission,
		controller.io.depth*sizeof(nvme_command));
	memzero(controller.io.completion,
		controller.io.depth*sizeof(nvme_completion));
	controller.io.submission_tail=0;
	controller.io.completion_head=0;
	controller.io.completion_phase=1;
	controller.io.command_id=0;
	controller.failed=false;
	completion_init(&entered,"nvme-event-entered");
	block_test_nvme_event_entered=&entered;
	controller.io.test_before_wait=block_test_nvme_event_hook;
	work=(block_nvme_event_work){
		.queue=&controller.io,.timeout_ms=20,.result=EIO,
	};
	worker=task_create_kernel_ex("nvme-event-ok",
		block_test_nvme_event_task,&work,TASK_PRIORITY_DEFAULT,false);
	if(worker&&!task_start(worker)){
		if(!selftest_wait_completion(&entered)){
			completion=controller.io.completion;
			completion[0].command_id=
				controller.io.submission[0].command_id;
			completion[0].status=nvme_le16(1U);
			mem_barrier();
			check(nvme_test_irq(&controller),
				"signal the NVMe completion interrupt event");
		}else check(false,"enter the NVMe event completion wait");
		if(worker)task_join(worker,&code),worker=NULL;
		check(!code&&work.result==0,
			"complete an NVMe command from its interrupt event");
	}else{
		if(worker)task_free(worker);
		check(false,"start the NVMe event completion worker");
	}
	block_test_nvme_event_entered=NULL;
	check(!nvme_controller_stop(&controller)&&!dma_device_has_mappings(&dma_device),
		"release the NVMe event wait queues");
}

typedef struct block_nvme_recovery_race{
	nvme_controller controller;
	device dma_device;
	uint8_t regs[BLOCK_TEST_NVME_BAR];
	nvme_namespace*ns;
	uint8_t identify_buffer[NVME_PAGE_SIZE];
	uint32_t identify_result[4];
	uint32_t version;
	pci_driver driver;
	pci_dev pdev;
	completion recovery_entered;
	completion recovery_release;
	completion quiesce_started;
	completion io_done;
	completion quiesce_done;
	bool recovery_paused;
	bool recovery_finished;
	bool stop_helpers;
	bool stop_disable_called;
	bool stop_disable_after_recovery;
	unsigned hook_calls;
	int io_result;
	int quiesce_result;
}block_nvme_recovery_race;

static int block_test_nvme_recovery_wait(
	nvme_controller*controller,uint32_t mask,uint32_t value
){
	block_nvme_recovery_race*race=container_of(controller,
		block_nvme_recovery_race,controller);
	if(mask!=NVME_CSTS_READY||value!=0)return NVME_TEST_WAIT_NORMAL;
	if(__atomic_fetch_add(&race->hook_calls,1,__ATOMIC_ACQ_REL)==0U){
		race->recovery_paused=true;
		complete(&race->recovery_entered);
		while(wait_for_completion(&race->recovery_release))task_yield();
		return ETIMEDOUT;
	}
	race->stop_disable_called=true;
	for(unsigned i=0;i<1000U&&
		!__atomic_load_n(&race->recovery_finished,__ATOMIC_ACQUIRE);i++)
		task_yield();
	race->stop_disable_after_recovery=
		__atomic_load_n(&race->recovery_finished,__ATOMIC_ACQUIRE);
	return 0;
}

static int block_test_nvme_recovery_io_task(void*argument){
	block_nvme_recovery_race*race=argument;
	race->io_result=nvme_disk_passthru_identify(&race->ns->disk,1U,
		NVME_IDENTIFY_NAMESPACE,race->identify_buffer,
		sizeof(race->identify_buffer),race->identify_result,
		&race->version,1U);
	__atomic_store_n(&race->recovery_finished,true,__ATOMIC_RELEASE);
	complete(&race->io_done);
	return 0;
}

static int block_test_nvme_recovery_quiesce_task(void*argument){
	block_nvme_recovery_race*race=argument;
	complete(&race->quiesce_started);
	race->quiesce_result=pci_quiesce_bound_device(&race->pdev);
	complete(&race->quiesce_done);
	return 0;
}

static int block_test_nvme_recovery_abort_task(void*argument){
	block_nvme_recovery_race*race=argument;
	nvme_completion*completion;
	while(!__atomic_load_n(&race->controller.recovering,__ATOMIC_ACQUIRE))
		if(__atomic_load_n(&race->stop_helpers,__ATOMIC_ACQUIRE))
			return 0;
		else task_yield();
	while(__atomic_load_n(&race->controller.admin.submission_tail,
		__ATOMIC_ACQUIRE)<2U)
		if(__atomic_load_n(&race->stop_helpers,__ATOMIC_ACQUIRE))
			return 0;
		else task_yield();
	completion=race->controller.admin.completion;
	memzero(&completion[0],sizeof(completion[0]));
	completion[0].command_id=nvme_le16(2);
	completion[0].status=nvme_le16(3);
	mem_barrier();
	(void)nvme_test_irq(&race->controller);
	return 0;
}

static __attribute__((noinline)) void block_test_nvme_quiesce(void){
	nvme_controller controller={0};
	device dma_device={0};
	static uint8_t regs[BLOCK_TEST_NVME_BAR];
	pci_driver driver={0};
	pci_dev pdev={0};
	nvme_namespace*ns=zalloc(sizeof(*ns));
	nvme_command command={0};
	nvme_completion completion={0};
	bio_vec vec={0};
	bio request={0};
	uint8_t data[512]={0};
	dma_addr_t dma=UINT64_MAX;
	void*buffer;
	int r;
	memzero(regs,sizeof(regs));
	check(nvme_controller_stop(NULL)==EINVAL,
		"reject a missing NVMe controller during unbind");
	if(!ns||!(buffer=dma_alloc_coherent(&dma_device,NVME_PAGE_SIZE,&dma))){
		check(false,"allocate an NVMe PCI quiesce fixture");
		if(buffer)dma_free_coherent(&dma_device,NVME_PAGE_SIZE,buffer,dma);
		free(ns);
		return;
	}
	mutex_init(&controller.controller_lock,"nvme-pci-test");
	controller.bar=regs,controller.dma_device=&dma_device,controller.enabled=true;
	controller.ready_timeout=1,controller.data_buffer=buffer,controller.data_dma=dma;
	if(!block_test_nvme_queues(&controller,&dma_device,2)){
		check(false,"allocate NVMe PCI quiesce queues");
		dma_free_coherent(&dma_device,NVME_PAGE_SIZE,buffer,dma);
		free(ns);
		return;
	}
	strlcpy(ns->disk.name,"nvme-r2-test",sizeof(ns->disk.name));
	blk_queue_init(&ns->queue);
	ns->controller=&controller,ns->id=1,ns->block_size=512;
	ns->native_blocks=16;
	ns->disk.dev=makedev(244,0),ns->disk.capacity=16;
	ns->disk.logical_block_size=512;
	ns->disk.queue=&ns->queue,ns->disk.ops=&nvme_block_ops;
	ns->disk.private=ns,ns->disk.no_partition_scan=true;
	if((r=add_disk(&ns->disk))!=0){
		check(false,"register an NVMe namespace for PCI quiesce");
		check(!nvme_controller_stop(&controller),
			"release NVMe PCI quiesce fixture after add_disk failure");
		free(ns);
		return;
	}
	controller.namespace_count=1,controller.namespaces[0]=ns;
	controller.max_transfer=NVME_BOUNCE_SIZE;
	vec=(bio_vec){.data=data,.len=sizeof(data)};
	request=(bio){.op=BIO_WRITE,.bytes=sizeof(data),.vecs=&vec,.vec_count=1};
	ns->disk.openers=1;
	r=nvme_controller_stop(&controller);
	check(r==EBUSY&&!controller.stopping&&controller.enabled&&
		ns->disk.registered,
		"keep an NVMe disk online when unbind finds an opener");
	controller.io.test_before_wait=block_test_nvme_io_complete;
	check(nvme_io_transfer(ns,&request)==0,
		"allow an NVMe write after a busy unbind");
	request.op=BIO_READ;
	check(nvme_io_transfer(ns,&request)==0,
		"allow an NVMe read after a busy unbind");
	check(nvme_io_flush(ns)==0,
		"allow an NVMe flush while the disk remains mounted");
	ns->disk.openers=0;
	controller.io.test_before_wait=NULL;
	mmio_write32(regs+NVME_REG_CC,NVME_CC_ENABLE);
	mmio_write32(regs+NVME_REG_CSTS,NVME_CSTS_READY);
	driver.quiesce=nvme_quiesce;
	pdev.dev=&dma_device,pdev.driver=&driver;
	pci_set_drvdata(&pdev,&controller);
	r=pci_quiesce_bound_device(&pdev);
	check(r==ETIMEDOUT&&controller.stopping&&controller.enabled&&
		controller.namespace_count==1&&!ns->disk.registered&&
		controller.namespaces[0]==ns&&
		controller.data_buffer==buffer&&dma_device_has_mappings(&dma_device),
		"retain NVMe namespace and DMA when PCI quiesce disable times out");
	vec=(bio_vec){.data=data,.len=sizeof(data)};
	request=(bio){.op=BIO_READ,.bytes=sizeof(data),.vecs=&vec,.vec_count=1};
	check(nvme_io_transfer(ns,&request)==ENODEV&&nvme_io_flush(ns)==ENODEV,
		"reject NVMe I/O while PCI quiesce is stopping");
	check(nvme_queue_command_timeout(&controller.io,&command,&completion,1)==ENODEV&&
		nvme_controller_reinitialize(&controller)==EBUSY,
		"block NVMe timeout recovery while PCI quiesce is stopping");
	r=pci_quiesce_bound_device(&pdev);
	check(r==ETIMEDOUT&&controller.enabled&&controller.namespaces[0]==ns&&
		dma_device_has_mappings(&dma_device),
		"confirm NVMe RDY when PCI quiesce is retried");
	mmio_write32(regs+NVME_REG_CSTS,0);
	r=pci_quiesce_bound_device(&pdev);
	check(!r&&!controller.enabled&&!controller.stopping&&
		!controller.namespace_count&&!controller.namespaces[0]&&
		!controller.data_buffer&&!dma_device_has_mappings(&dma_device),
		"complete NVMe PCI quiesce after RDY clears and release ownership once");
	pci_set_drvdata(&pdev,NULL);
	{
		block_nvme_recovery_race*race=zalloc(sizeof(*race));
		task*io_task=NULL,*quiesce_task=NULL,*abort_task=NULL;
		bool io_started=false,quiesce_started=false,abort_started=false;
		int task_code=0;
		if(!race){
			check(false,"allocate an NVMe timeout recovery race fixture");
			return;
		}
		completion_init(&race->recovery_entered,"nvme-recovery-entered");
		completion_init(&race->recovery_release,"nvme-recovery-release");
		completion_init(&race->quiesce_started,"nvme-quiesce-started");
		completion_init(&race->io_done,"nvme-recovery-io-done");
		completion_init(&race->quiesce_done,"nvme-recovery-quiesce-done");
		mutex_init(&race->controller.controller_lock,"nvme-recovery-test");
		race->controller.bar=race->regs;
		race->controller.dma_device=&race->dma_device;
		race->controller.enabled=true;
		race->controller.ready_timeout=1;
		if(!block_test_nvme_queues(&race->controller,&race->dma_device,8)){
			check(false,"allocate NVMe recovery race queues");
			free(race);
			return;
		}
		race->controller.data_buffer=dma_alloc_coherent(&race->dma_device,
			NVME_PAGE_SIZE,&race->controller.data_dma);
		race->ns=zalloc(sizeof(*race->ns));
		if(!race->controller.data_buffer||!race->ns){
			check(false,"allocate NVMe recovery race DMA and namespace");
			(void)nvme_controller_stop(&race->controller);
			free(race->ns);
			free(race);
			return;
		}
		strlcpy(race->ns->disk.name,"nvme-recovery-test",
			sizeof(race->ns->disk.name));
		blk_queue_init(&race->ns->queue);
		race->ns->controller=&race->controller,race->ns->id=1;
		race->ns->block_size=512,race->ns->native_blocks=16;
		race->ns->disk.dev=makedev(244,1),race->ns->disk.capacity=16;
		race->ns->disk.logical_block_size=512;
		race->ns->disk.queue=&race->ns->queue;
		race->ns->disk.ops=&nvme_block_ops;
		race->ns->disk.private=race->ns;
		race->ns->disk.no_partition_scan=true;
		if(add_disk(&race->ns->disk)!=0){
			check(false,"register NVMe recovery race namespace");
			(void)nvme_controller_stop(&race->controller);
			free(race->ns);
			free(race);
			return;
		}
		race->controller.namespace_count=1;
		race->controller.namespaces[0]=race->ns;
		mmio_write32(race->regs+NVME_REG_CC,NVME_CC_ENABLE);
		mmio_write32(race->regs+NVME_REG_CSTS,NVME_CSTS_READY);
		memset(race->controller.admin.completion,0,
			race->controller.admin.depth*sizeof(nvme_completion));
		race->driver.quiesce=nvme_quiesce;
		race->pdev.dev=&race->dma_device,race->pdev.driver=&race->driver;
		pci_set_drvdata(&race->pdev,&race->controller);
		nvme_test_set_wait_hook(&race->controller,
			block_test_nvme_recovery_wait);
		io_task=task_create_kernel_ex("nvme-recovery-io",
			block_test_nvme_recovery_io_task,race,
			TASK_PRIORITY_DEFAULT,false);
		abort_task=task_create_kernel_ex("nvme-recovery-abort",
			block_test_nvme_recovery_abort_task,race,
			TASK_PRIORITY_DEFAULT,false);
		quiesce_task=task_create_kernel_ex("nvme-recovery-quiesce",
			block_test_nvme_recovery_quiesce_task,race,
			TASK_PRIORITY_DEFAULT,false);
		if(!io_task||!abort_task||!quiesce_task){
			check(false,"start the NVMe timeout recovery race tasks");
			goto race_out;
		}
		if(task_start(abort_task)){
			check(false,"start the NVMe timeout recovery abort helper");
			goto race_out;
		}
		abort_started=true;
		if(task_start(io_task)){
			check(false,"start the NVMe timeout recovery I/O task");
			goto race_out;
		}
		io_started=true;
		wait_for_completion(&race->recovery_entered);
		if(task_start(quiesce_task)){
			check(false,"start the NVMe timeout recovery quiesce task");
			goto race_out;
		}
		quiesce_started=true;
		wait_for_completion(&race->quiesce_started);
		check(block_test_wait_mutex_waiter(&race->controller.controller_lock),
			"rendezvous on the contended NVMe controller lock");
		bool held=race->recovery_paused&&
			!__atomic_load_n(&race->controller.stopping,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&race->controller.enabled,__ATOMIC_ACQUIRE)&&
			race->controller.namespace_count==1&&
			race->ns->disk.registered&&race->controller.data_buffer&&
			dma_device_has_mappings(&race->dma_device)&&
			race->hook_calls==1U&&!race->stop_disable_called;
		if(!held)log_info("NVMe hold: paused %d stopping %d enabled %d namespaces %u registered %d buffer %d mappings %d hooks %u disabled %d probes %u",
			race->recovery_paused,race->controller.stopping,race->controller.enabled,
			(unsigned)race->controller.namespace_count,race->ns->disk.registered,
			!!race->controller.data_buffer,dma_device_has_mappings(&race->dma_device),
			race->hook_calls,race->stop_disable_called,(unsigned)race->ns->disk.probe_users);
		check(held,"hold NVMe stop before disable and DMA release while recovery is active");
		complete(&race->recovery_release);
		wait_for_completion(&race->io_done);
		wait_for_completion(&race->quiesce_done);
		check(race->io_result==ETIMEDOUT&&race->quiesce_result==0&&
			race->stop_disable_called&&
			race->stop_disable_after_recovery&&race->hook_calls==2U,
			"order NVMe timeout recovery before quiesce disable");
		check(!race->controller.enabled&&!race->controller.stopping&&
			!race->controller.namespace_count&&!race->controller.data_buffer&&
			!dma_device_has_mappings(&race->dma_device),
			"release NVMe DMA only after recovery and disable complete");
	race_out:
		nvme_test_set_wait_hook(&race->controller,NULL);
		__atomic_store_n(&race->stop_helpers,true,__ATOMIC_RELEASE);
		if(race->recovery_paused)
			complete(&race->recovery_release);
		if(io_started)task_join(io_task,&task_code);
		else if(io_task)task_free(io_task);
		if(quiesce_started)task_join(quiesce_task,&task_code);
		else if(quiesce_task)task_free(quiesce_task);
		if(abort_started)task_join(abort_task,&task_code);
		else if(abort_task)task_free(abort_task);
		if(race->controller.namespace_count||race->controller.data_buffer)
			(void)nvme_controller_stop(&race->controller);
		free(race);
	}
}

static void block_test_identity_lifetime(void){
	gendisk*parent=zalloc(sizeof(*parent)),*child=zalloc(sizeof(*child));
	if(!parent||!child){
		check(false,"allocate disk identity lifetime fixtures");
		free(child),free(parent);
		return;
	}
	child->parent=parent;
	check(blk_disk_identity_get(parent)!=NULL,"allocate a whole-disk identity");
	child->identity=parent->identity;
	blk_disk_identity_put(child);
	check(parent->identity!=NULL,"keep a parent identity owned by its shared partitions");
	blk_disk_identity_put(parent);
	check(parent->identity==NULL,"release an unpublished whole-disk identity");
	free(child),free(parent);
}

typedef struct block_release_test{
	gendisk disk;
	request_queue queue;
	completion release_entered,release_continue;
	unsigned releases;
	bool hold_release;
}block_release_test;

static int block_test_release_close(void*data){
	file*opened=data;
	file_unref(opened);
	return 0;
}

static int block_test_release_submit(gendisk*d,bio*b){
	(void)d;
	bio_endio(b,0);
	return 0;
}

static void block_test_release(gendisk*d){
	block_release_test*test=d?d->private:NULL;
	if(test){
		test->releases++;
		if(test->hold_release){
			complete(&test->release_entered);
			while(wait_for_completion_uninterruptible(&test->release_continue)!=0)
				task_yield();
		}
	}
}

static const block_device_operations block_test_release_ops={
	.submit=block_test_release_submit,
	.release=block_test_release,
};

static void block_test_partition_release(void){
	block_release_test*test=zalloc(sizeof(*test));
	file*opened=NULL;
	task*closer=NULL;
	int code;
	if(!test){
		check(false,"allocate a partition release fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,81);
	test->disk.capacity=32U;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_test_release_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"partition-release",sizeof(test->disk.name));
	completion_init(&test->release_entered,"block-release-entered");
	completion_init(&test->release_continue,"block-release-continue");
	if(add_disk(&test->disk)||blk_partition_add(&test->disk,0,8U,8U,NULL,NULL)){
		check(false,"publish a partition release fixture");
		if(test->disk.registry_registered)del_disk(&test->disk);
		free(test);
		return;
	}
	/* Keep metadata link probes from adding a concurrent opener to the race. */
	blk_disk_probe_stop(&test->disk);
	check(file_open(NULL,&opened,"/dev/partition-release1",FILE_READ)==0&&opened,
		"open a partition whose parent owns the release callback");
	if(opened)file_unref(opened);
	check(test->releases==0,
		"closing a partition does not invoke the parent disk release callback");
	check(file_open(NULL,&opened,"/dev/partition-release",FILE_READ)==0&&opened,
		"open the parent for release/removal race coverage");
	if(opened){
		test->hold_release=true;
		closer=task_create_kernel_ex("block-release-close",
			block_test_release_close,opened,TASK_PRIORITY_DEFAULT,false);
	}
	if(opened&&(!closer||task_start(closer))){
		check(false,"start the final-close callback");
		test->hold_release=false;
		file_unref(opened);
		opened=NULL;
	}else if(opened){
		while(wait_for_completion(&test->release_entered)!=0)task_yield();
		check(del_disk(&test->disk)==EBUSY&&test->disk.registered,
			"disk removal waits for the final-close release callback");
		complete(&test->release_continue);
		check(!task_join(closer,&code)&&!code,
			"finish the final-close callback before removal retry");
		opened=NULL;
	}
	test->hold_release=false;
	check(del_disk(&test->disk)==0,"remove the partition release fixture");
	free(test);
}

static __attribute__((noinline)) void block_test_partition_formats(void){
	gendisk*disk=NULL;
	uint8_t sector[BLOCK_SECTOR_SIZE]={0};
	uint8_t extended[BLOCK_SECTOR_SIZE]={0};
	uint8_t malformed[BLOCK_SECTOR_SIZE]={0};
	uint8_t fanout[BLOCK_SECTOR_SIZE]={0};
	int r;
	if(ramdisk_create("partition-format",makedev(241,32),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-format fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,24U);
	sector[446U+4U]=0x05U;
	block_test_store_le32(sector+462U+8U,1U);
	block_test_store_le32(sector+462U+12U,2U);
	sector[462U+4U]=0x83U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an extended MBR container");
	block_test_store_le32(extended+446U+8U,1U);
	block_test_store_le32(extended+446U+12U,2U);
	extended[446U+4U]=0x83U;
	block_test_store_le32(extended+446U+16U+8U,4U);
	block_test_store_le32(extended+446U+16U+12U,20U);
	extended[446U+16U+4U]=0x05U;
	extended[510U]=0x55U,extended[511U]=0xaaU;
	check(blk_write(disk,4U,extended,sizeof(extended))==0,"write extended MBR logical entries");
	block_test_store_le32(extended+446U+16U+8U,8U);
	block_test_store_le32(extended+446U+16U+12U,16U);
	check(blk_write(disk,8U,extended,sizeof(extended))==0,"write second EBR");
	memzero(extended+462U,16U);
	check(blk_write(disk,12U,extended,sizeof(extended))==0,"write third EBR");
	r=blk_parse_partitions(disk);
	check(r==0&&disk->partitions[1]&&disk->partitions[4]&&disk->partitions[5]&&disk->partitions[6],
		"discover a primary and three logical MBR partitions");
	if(disk->partitions[1]&&disk->partitions[4]&&disk->partitions[5]&&disk->partitions[6])
		check(disk->partitions[1]->partition.start_lba==1U&&
			disk->partitions[4]->partition.start_lba==5U&&
			disk->partitions[5]->partition.start_lba==9U&&
			disk->partitions[6]->partition.start_lba==13U&&
			disk->partitions[4]->partition.number==5U&&
			disk->partitions[6]->partition.number==7U,
			"number logical partitions from five and resolve links from the container");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	del_disk(disk);

	if(ramdisk_create("partition-chain",makedev(241,33),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-chain fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	memzero(sector+462U,16U);
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write a recursive MBR container");
	block_test_store_le32(malformed+462U+12U,1U);
	malformed[462U+4U]=0x05U;
	malformed[510U]=0x55U,malformed[511U]=0xaaU;
	check(blk_write(disk,4U,malformed,sizeof(malformed))==0,"write a self-referencing recursive MBR link");
	r=blk_parse_partitions(disk);
	log_debug("recursive MBR parse result: %d",r);
	check(r==ELOOP&&!disk->partitions[0],"bound a cyclic or over-deep MBR chain");
	block_test_store_le32(malformed+462U+8U,2U);
	check(blk_write(disk,4U,malformed,sizeof(malformed))==0,"write an EBR link outside the container");
	r=blk_parse_partitions(disk);
	check(r==ERANGE&&!disk->partitions[4],"reject an EBR link outside its container");
	del_disk(disk);

	if(ramdisk_create("partition-fanout",makedev(241,35),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-fanout fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write a branching MBR container");
	for(uint32_t at=4U;at<10U;at++){
		memzero(fanout,sizeof(fanout));
		if(at<9U)for(unsigned slot=0;slot<4U;slot++){
			uint8_t*entry=fanout+446U+slot*16U;
			block_test_store_le32(entry+8U,1U);
			block_test_store_le32(entry+12U,1U);
			entry[4]=0x05U;
		}
		fanout[510U]=0x55U,fanout[511U]=0xaaU;
		check(blk_write(disk,at,fanout,sizeof(fanout))==0,"write an extended MBR fanout sector");
	}
	r=blk_parse_partitions(disk);
	check((r==ELOOP||r==EINVAL)&&!disk->partitions[0],"bound the total work in a branching extended MBR");
	del_disk(disk);

	if(ramdisk_create("partition-malformed",makedev(241,34),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-malformed fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,31U);
	block_test_store_le32(sector+446U+12U,8U);
	sector[446U+4U]=0x83U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an out-of-range MBR entry");
	check(blk_parse_partitions(disk)==ERANGE&&!disk->partitions[0],"reject a logical partition beyond the disk");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	block_test_store_le32(sector+446U+8U,0xffffffffU);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an out-of-range extended MBR link");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	r=blk_parse_partitions(disk);
	log_debug("overflowing MBR parse result: %d",r);
	check(r==ERANGE&&!disk->partitions[0],"bound an out-of-range extended MBR link");
	del_disk(disk);
}

typedef struct block_nvme_test{
	gendisk*disk;
	completion*start;
}block_nvme_test;

static int block_test_nvme_io(void*data){
	block_nvme_test*test=data;
	uint8_t*written=malloc(BLOCK_SECTOR_SIZE),*read=malloc(BLOCK_SECTOR_SIZE);
	int r;
	if(!written||!read){free(written),free(read);return ENOMEM;}
	if((r=wait_for_completion(test->start))!=0){free(written),free(read);return r;}
	for(unsigned iteration=0;iteration<128U;iteration++){
		memset(written,(int)(iteration+test->disk->dev),BLOCK_SECTOR_SIZE);
		if((r=blk_write(test->disk,32U,written,BLOCK_SECTOR_SIZE))!=0)return r;
		if((r=blk_read(test->disk,32U,read,BLOCK_SECTOR_SIZE))!=0)return r;
		if(memcmp(written,read,BLOCK_SECTOR_SIZE))return EIO;
		task_yield();
	}
	free(written),free(read);
	return 0;
}

typedef struct block_nvme_concurrent_state{
	blk_disk_identity identity;
	block_nvme_test tests[2];
	task*workers[2];
	completion start;
	nvme_namespace*invalid;
	unsigned launched;
	bool identities;
	int r,code;
}block_nvme_concurrent_state;

static void block_test_nvme_concurrent_do(block_nvme_concurrent_state*state){
	static const nvme_id_namespace identify={0};
	if(cmdline_lookup("blkdev_nvme_test")<0)return;
	state->invalid=zalloc(sizeof(*state->invalid));
	check(state->invalid!=NULL,"allocate the invalid NVMe namespace fixture");
	if(!state->invalid)return;
	completion_init(&state->start,"nvme-concurrent-start");
	for(unsigned index=0;index<2U;index++){
		state->tests[index].disk=blk_disk_get_by_name(index?"nvme0n64":"nvme0n63");
		state->tests[index].start=&state->start;
		if(!state->tests[index].disk||!state->tests[index].disk->identity||
			strcmp(state->tests[index].disk->identity->serial,"BLKDEV-ROUND4")){
			check(false,"find two disposable namespaces on the NVMe test controller");
			goto out;
		}
		state->workers[index]=task_create_kernel_ex("nvme-io-test",block_test_nvme_io,
			&state->tests[index],TASK_PRIORITY_DEFAULT,false);
		if(!state->workers[index]||task_start(state->workers[index])){
			check(false,"start concurrent I/O on the real NVMe namespaces");
			goto out;
		}
		state->launched++;
	}
	complete_all(&state->start);
	for(unsigned iteration=0;iteration<128U;iteration++){
		gendisk*disk=state->tests[iteration%2U].disk;
		memzero(&state->identity,sizeof(state->identity));
		state->r=nvme_namespace_read_identity(disk->private,&identify,&state->identity);
		if(state->r||strcmp(state->identity.designator,disk->identity->designator))state->identities=false;
		task_yield();
	}
	check(state->identities,"keep namespace UUIDs intact during concurrent descriptor DMA and I/O");
	state->invalid->controller=((nvme_namespace*)state->tests[0].disk->private)->controller;
	state->invalid->id=UINT32_MAX;
	memzero(&state->identity,sizeof(state->identity));
	state->r=nvme_namespace_read_identity(state->invalid,&identify,&state->identity);
	check(state->r!=0&&!state->identity.designator[0],
		"do not parse descriptor DMA after an unsuccessful NVMe command");
out:
	complete_all(&state->start);
	for(unsigned index=0;index<state->launched;index++)
		check(task_join(state->workers[index],&state->code)==0&&!state->code,
			"preserve NVMe write and read data while namespace descriptors are read");
	for(unsigned index=0;index<2U;index++)
		if(state->tests[index].disk)blk_disk_put(state->tests[index].disk);
	free(state->invalid);
}

static __attribute__((noinline)) void block_test_nvme_concurrent(void){
	block_nvme_concurrent_state*state=malloc(sizeof(*state));
	if(!state)return;
	memzero(state,sizeof(*state)),state->identities=true;
	block_test_nvme_concurrent_do(state);
	free(state);
}

/*
 * A raw write and a claim of a range of the disk cannot both have the
 * disk. One thread asks for the disk to write to it raw, and another
 * takes a range of it at the same time. The hook stands for the moment
 * the raw write is about to decide whether it may have the disk: the
 * other thread claims its range right there.
 */
typedef struct block_test_race{
	gendisk*disk;
	gendisk*partition;
	unsigned char token;
	unsigned char holder;
	completion*decide;
	completion*claimed;
	volatile int claim_result;
}block_test_race;

static void block_test_race_hook(gendisk*disk,void*data){
	block_test_race*race=data;
	(void)disk;
	complete_all(race->decide);
	(void)wait_for_completion_timeout(race->claimed,5000);
}

static int block_test_claim_task(void*data){
	block_test_race*race=data;
	if(wait_for_completion(race->decide)!=0)return EIO;
	race->claim_result=blk_claim_range(race->partition,&race->holder,0U,4U);
	complete_all(race->claimed);
	return 0;
}

static void block_test_raw_write_race(void){
	block_test_race race={0};
	task*worker=NULL;
	completion decide,claimed;
	gendisk*disk=NULL,*partition=NULL;
	bool started=false;
	int r,code=0;
	if(ramdisk_create("raw-race",makedev(241,52),16U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create a RAM-backed disk for the raw write race");
		return;
	}
	if(blk_partition_add(disk,0U,0U,4U,"race",NULL)){
		check(false,"publish the partition the race is about");
		goto out;
	}
	partition=disk->partitions[0];
	if(!partition){
		check(false,"the partition the race is about is there");
		goto out;
	}
	check(!blk_claimed(disk),"the new disk has no claim on it yet");
	completion_init(&decide,"raw-race-decide");
	completion_init(&claimed,"raw-race-claimed");
	race.disk=disk;
	race.partition=partition;
	race.decide=&decide;
	race.claimed=&claimed;
	worker=task_create_kernel_ex("blk-claim",block_test_claim_task,&race,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the thread that claims a range of the disk");
		if(worker)task_free(worker),worker=NULL;
		goto out;
	}
	started=true;
	blk_raw_write_set_test_hook(block_test_race_hook,&race);
	r=blk_raw_write_begin(disk,&race.token);
	blk_raw_write_set_test_hook(NULL,NULL);
	log_info("block race: the raw write returned %d, the claim returned %d",
		r,race.claim_result);
	check(r==EBUSY,
		"a partition claimed as the raw write starts keeps the raw write out");
	if(!r)blk_raw_write_end(disk,&race.token);
	check(task_join(worker,&code)==0&&!code,
		"the thread that claims a range of the disk is done");
	started=false;
	worker=NULL;
	check(!race.claim_result,"the other thread took the range it asked for");
	if(!race.claim_result)blk_release_range(partition,&race.holder,0U,4U);
out:
	blk_raw_write_set_test_hook(NULL,NULL);
	if(started){
		complete_all(&decide);
		check(task_join(worker,&code)==0&&!code,
			"drain the range-claim worker before leaving the race fixture");
		worker=NULL;
	}else if(worker)task_free(worker);
	if(disk)del_disk(disk);
}

/*
 * A disk that is claimed as a whole is refused every write by the range
 * check, so it may still be opened for a raw write; a disk whose mounted
 * partition only covers part of it may not be opened through its
 * whole-disk node, because the rest holds the partition table.
 */
static void block_test_whole_disk_claim_guard(void){
	gendisk*disk=NULL,*partition=NULL;
	unsigned char token=0,holder=0;
	uint8_t data[BLOCK_SECTOR_SIZE];
	bool previous_allowed=blk_raw_write_while_mounted_allowed();
	int r;
	if(ramdisk_create("whole-claim",makedev(241,49),16U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create a RAM-backed disk for the whole-disk claim");
		return;
	}
	memset(data,0x5a,sizeof(data));
	blk_raw_write_set_while_mounted_allowed(false);
	check(!blk_claim_range(disk,&holder,0U,16U),"claim the whole disk");
	check(blk_claimed(disk),"the whole-disk claim covers the disk");
	check(!blk_raw_write_protected(disk),
		"a disk that is claimed as a whole may still be opened");
	r=blk_raw_write_begin(disk,&token);
	check(!r,"a disk that is claimed as a whole may still be taken for a raw write");
	if(!r){
		check(blk_write(disk,0U,data,sizeof(data))==EBUSY,
			"every write to a disk that is claimed as a whole is refused");
		blk_raw_write_end(disk,&token);
	}
	blk_release_range(disk,&holder,0U,16U);
	{
		file*handle=NULL;
		int opened=file_open(NULL,&handle,"/dev/whole-claim",FILE_RW);
		check(!opened&&handle,
			"a disk that is free again may be opened for a raw write");
		if(handle)file_unref(handle);
	}
	check(!blk_partition_add(disk,0U,0U,4U,"whole-claim-part",NULL),
		"publish a partition for the partial claim");
	partition=disk->partitions[0];
	check(partition!=NULL,"the partition for the partial claim exists");
	if(partition){
		check(!blk_claim_range(partition,&holder,0U,4U),
			"claim a range of the partition");
		check(blk_raw_write_protected(disk),
			"a disk whose partition is only partly claimed may not be opened");
		{
			file*handle=NULL;
			int opened=file_open(NULL,&handle,"/dev/whole-claim",FILE_RW);
			check(opened==EBUSY,
				"a partly claimed disk is kept from being opened for writing");
			if(handle)file_unref(handle);
		}
		check(blk_raw_write_begin(disk,&token)==EBUSY,
			"a partly claimed disk is kept out of a raw write");
		blk_release_range(partition,&holder,0U,4U);
	}
	blk_raw_write_set_while_mounted_allowed(previous_allowed);
	del_disk(disk);
}

/*
 * A mounted partition claims its own range of the disk. It does not stop
 * the service or an installer from opening another partition on the same
 * disk for writing: the range checks keep the two apart.
 */
static void block_test_sibling_partition_write(void){
	gendisk*disk=NULL,*first=NULL,*second=NULL;
	unsigned char holder=0,token=0;
	uint8_t data[BLOCK_SECTOR_SIZE];
	char path[128];
	bool previous_allowed=blk_raw_write_while_mounted_allowed();
	if(ramdisk_create("sibling-write",makedev(241,53),16U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create a RAM-backed disk for sibling partition writes");
		return;
	}
	if(blk_partition_add(disk,0U,0U,4U,"sib0",NULL)||
	   blk_partition_add(disk,1U,8U,4U,"sib1",NULL)){
		check(false,"publish two sibling partitions");
		goto out;
	}
	first=disk->partitions[0];
	second=disk->partitions[1];
	if(!first||!second){
		check(false,"both sibling partitions exist");
		goto out;
	}
	memset(data,0x5a,sizeof(data));
	blk_raw_write_set_while_mounted_allowed(false);
	check(!blk_claim_range(first,&holder,0U,4U),
		"claim the mounted sibling range");
	check(!blk_raw_write_protected(second),
		"a mounted sibling does not protect an unmounted partition");
	{
		int used=snprintf(path,sizeof(path),"/dev/%s",second->name);
		if(used<0||(size_t)used>=sizeof(path)){
			check(false,"name the sibling partition node");
			goto release;
		}
	}
	{
		file*handle=NULL;
		int opened=file_open(NULL,&handle,path,FILE_RW);
		check(!opened&&handle,
			"another partition on the same disk may be opened for writing");
		if(handle){
			check(file_pwrite(handle,0,data,sizeof(data))==0,
				"the opened sibling partition accepts writes");
			file_unref(handle);
		}
	}
	check(blk_write(disk,0U,data,sizeof(data))==EBUSY,
		"the mounted sibling range still refuses overlapping writes");
	check(blk_raw_write_begin(disk,&token)==EBUSY,
		"the whole-disk node still refuses a raw write beside a mount");
release:
	blk_release_range(first,&holder,0U,4U);
out:
	blk_raw_write_set_while_mounted_allowed(previous_allowed);
	if(disk)del_disk(disk);
}

static void block_test_gpt_4096(void){
	const size_t block=4096U;
	const uint64_t disk_blocks=32U;
	uint8_t*mbr=zalloc(block),*header=zalloc(block),*entries=zalloc(block);
	gendisk*vendor=NULL;
	gendisk*d=NULL;
	int cleanup;
	int r;
	if(unlikely(!mbr||!header||!entries)){
		check(false,"allocate a 4096-byte-sector GPT fixture");
		goto out;
	}
	if((r=ramdisk_create("gpt-test",makedev(241,16),block*disk_blocks,&d))!=0){
		check(false,"create a 4096-byte-sector GPT disk");
		goto out;
	}
	d->logical_block_size=(unsigned)block;
	d->physical_block_size=(unsigned)block;
	mbr[446U+4U]=0xeeU;
	block_test_store_le32(mbr+446U+8U,1U);
	block_test_store_le32(mbr+446U+12U,(uint32_t)(disk_blocks-1U));
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	entries[0]=0x28U;
	entries[16U]=0x55U;
	block_test_store_le64(entries+32U,8U);
	block_test_store_le64(entries+40U,15U);
	entries[15U*128U]=0x29U;
	entries[15U*128U+16U]=0x56U;
	block_test_store_le64(entries+15U*128U+32U,16U);
	block_test_store_le64(entries+15U*128U+40U,23U);
	block_test_store_utf16_name(entries+15U*128U,"vendor_a");
	memcpy(header,"EFI PART",8U);
	block_test_store_le32(header+8U,0x00010000U);
	block_test_store_le32(header+12U,92U);
	block_test_store_le64(header+24U,1U);
	block_test_store_le64(header+32U,disk_blocks-1U);
	block_test_store_le64(header+40U,3U);
	block_test_store_le64(header+48U,disk_blocks-3U);
	header[56U]=0xa5U;
	block_test_store_le64(header+72U,2U);
	block_test_store_le32(header+80U,16U);
	block_test_store_le32(header+84U,128U);
	block_test_store_le32(header+88U,crc32(entries,16U*128U));
	block_test_store_le32(header+16U,crc32(header,92U));
	r=blk_write(d,0,mbr,block);
	if(!r)r=blk_write(d,block/BLOCK_SECTOR_SIZE,header,block);
	if(!r)r=blk_write(d,2U*block/BLOCK_SECTOR_SIZE,entries,block);
	if(!r)r=blk_parse_partitions(d);
	check(
		r==0&&d->partitions[0]&&d->partitions[0]->start_sector==8U*block/BLOCK_SECTOR_SIZE&&
		d->partitions[0]->capacity==8U*block/BLOCK_SECTOR_SIZE&&d->partitions[0]->logical_block_size==block,
		"parse GPT LBAs in 4096-byte logical sectors without exposing the protective MBR"
	);
	check(
		d->partitions[15]&&d->partitions[15]->start_sector==16U*block/BLOCK_SECTOR_SIZE&&
		d->partitions[15]->capacity==8U*block/BLOCK_SECTOR_SIZE&&
		major(d->partitions[15]->dev)==BLOCK_EXTENDED_MAJOR&&
		!strcmp(d->partitions[15]->part_label,"vendor_a"),
		"register GPT partition 16 with an extended device number and its PARTLABEL"
	);
	vendor=blk_disk_get_by_partlabel("vendor_a");
	check(
		vendor&&vendor==d->partitions[15]&&vendor->parent==d&&vendor->logical_block_size==block,
		"resolve GPT partition 16 through its PARTLABEL"
	);
	if(vendor)blk_disk_put(vendor),vendor=NULL;
	cleanup=del_disk(d);
	check(cleanup==0,"remove a GPT disk and its parsed partitions");
	out:
	free(entries);
	free(header);
	free(mbr);
}

static __attribute__((noinline)) bool block_test_readlink(
	const char*path,const char*target
){
	char buffer[FILE_PATH_MAX];
	size_t used=0;
	int r=devfs_readlink(path,buffer,sizeof(buffer),&used);
	if(r||used>=sizeof(buffer))return false;
	buffer[used]=0;
	if(!target)return true;
	return !strcmp(buffer,target);
}

static bool block_test_wait_link(const char*path,const char*target){
	selftest_wait_loop_state("block symlink matches target","path=%s target=%s matches=0",path,target){
		if(block_test_readlink(path,target))return true;
		task_msleep(50);
	}
}

static bool block_test_wait_missing(const char*path){
	char absolute[FILE_PATH_MAX];
	selftest_wait_loop_state("block node disappears","path=%s missing=0",path){
		file*fo=NULL;
		int r;
		if(path[0]=='/')strlcpy(absolute,path,sizeof(absolute));
		else snprintf(absolute,sizeof(absolute),"/dev/%s",path);
		r=file_open(NULL,&fo,absolute,FILE_READ|FILE_PATH|FILE_NOFOLLOW);
		if(fo)file_unref(fo);
		if(r==ENOENT)return true;
		task_msleep(50);
	}
}

typedef struct block_probe_test{
	gendisk disk;
	request_queue queue;
	completion entered,release,done;
	uint8_t data[4U*BLOCK_SECTOR_SIZE];
	bool hold,change;
	int removed;
	uint64_t entered_ms;
	pid_t holder_pid;
	char holder_name[64];
}block_probe_test;

static int block_test_probe_submit(gendisk*disk,bio*b){
	block_probe_test*test=disk->private;
	size_t offset=(size_t)b->sector*BLOCK_SECTOR_SIZE;
	if(b->op!=BIO_READ)return EINVAL;
	if(test->hold){
		if(!test->entered_ms){
			test->entered_ms=timer_read_milliseconds();
			test->holder_pid=task_current()->pid;
			strlcpy(test->holder_name,task_current()->name,sizeof(test->holder_name));
		}
		complete(&test->entered);
		while(wait_for_completion(&test->release))task_yield();
	}
	if(test->change&&b->sector==3U){
		test->change=false;
		blk_disk_notify_change(disk);
	}
	for(size_t index=0;index<b->vec_count;index++){
		size_t length=b->vecs[index].len;
		memzero(bio_vec_data(&b->vecs[index]),length);
		if(offset<sizeof(test->data))memcpy(bio_vec_data(&b->vecs[index]),
			test->data+offset,MIN(length,sizeof(test->data)-offset));
		offset+=length;
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_test_probe_ops={
	.submit=block_test_probe_submit,
};


typedef struct block_virtio_sync_test{
	completion driver_done,callback_entered,callback_release,wait_done;
	bio request;
	bool wait_returned;
	int result;
}block_virtio_sync_test;

static void block_virtio_sync_end_io(bio*b){
	block_virtio_sync_test*test=b?b->private:NULL;
	if(!test)return;
	complete(&test->driver_done);
	complete(&test->callback_entered);
	while(wait_for_completion(&test->callback_release))task_yield();
}

static int block_virtio_sync_waiter(void*data){
	block_virtio_sync_test*test=data;
	test->result=virtio_blk_sync_wait(&test->request,&test->driver_done);
	__atomic_store_n(&test->wait_returned,true,__ATOMIC_RELEASE);
	complete(&test->wait_done);
	return 0;
}

static int block_virtio_sync_complete(void*data){
	block_virtio_sync_test*test=data;
	bio_endio(&test->request,0);
	return 0;
}

static void block_test_virtio_sync_completion(void){
	block_virtio_sync_test*test=zalloc(sizeof(*test));
	task*waiter=NULL,*complete_task=NULL;
	bool waiter_started=false,complete_started=false;
	uint64_t deadline;
	int code;
	if(!test){
		check(false,"allocate a VirtIO synchronous BIO fixture");
		return;
	}
	completion_init(&test->driver_done,"virtio-sync-driver-done");
	completion_init(&test->callback_entered,"virtio-sync-callback-entered");
	completion_init(&test->callback_release,"virtio-sync-callback-release");
	completion_init(&test->wait_done,"virtio-sync-wait-done");
	test->request=(bio){
		.private=test,.end_io=block_virtio_sync_end_io,
	};
	completion_init(&test->request.done,"virtio-sync-bio-done");
	waiter=task_create_kernel_ex("virtio-sync-waiter",
		block_virtio_sync_waiter,test,TASK_PRIORITY_DEFAULT,false);
	if(!waiter||task_start(waiter)){
		check(false,"start VirtIO synchronous BIO waiter");
		goto out;
	}
	waiter_started=true;
	complete_task=task_create_kernel_ex("virtio-sync-complete",
		block_virtio_sync_complete,test,TASK_PRIORITY_DEFAULT,false);
	if(!complete_task||task_start(complete_task)){
		check(false,"start VirtIO synchronous BIO completion");
		goto out;
	}
	complete_started=true;
	while(wait_for_completion(&test->callback_entered))task_yield();
	deadline=timer_read_milliseconds()+20U;
	while(!__atomic_load_n(&test->wait_returned,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)task_yield();
	check(!__atomic_load_n(&test->wait_returned,__ATOMIC_ACQUIRE),
		"VirtIO sync caller waits for final BIO completion after end_io");
	complete(&test->callback_release);
	while(wait_for_completion(&test->wait_done))task_yield();
	if(complete_started){
		task_join(complete_task,&code);
		complete_started=false;
	}
	if(waiter_started){
		task_join(waiter,&code);
		waiter_started=false;
	}
	check(!test->result&&test->request.status==0,
		"VirtIO synchronous BIO returns its final status");
out:
	if(complete_started){
		complete(&test->callback_release);
		task_join(complete_task,&code);
	}
	if(waiter_started){
		complete(&test->driver_done);
		complete(&test->callback_release);
		task_join(waiter,&code);
	}
	free(test);
}

static int block_test_probe_remove(void*data){
	block_probe_test*test=data;
	test->removed=del_disk(&test->disk);
	complete(&test->done);
	return 0;
}

static bool block_test_wait_probe_stop(gendisk *disk)
{
	u64 deadline = timer_read_milliseconds() + 1000;

	for (;;) {
		bool stopped, active;

		spinlock_lock(&disk->lifetime_lock);
		stopped = disk->probe_stopped;
		active = disk->probe_users != 0;
		spinlock_unlock(&disk->lifetime_lock);
		if (stopped)
			return active;
		if (timer_read_milliseconds() >= deadline)
			return false;
		task_msleep(1);
	}
}

static void block_test_probe_lifetime(void){
	block_probe_test*test=zalloc(sizeof(*test));
	gendisk *probe = NULL;
	task*worker=NULL;
	bool started=false,stopped;
	int code,wait_result;
	if(!test){
		check(false,"allocate a metadata probe lifetime fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.queue=&test->queue;
	test->disk.ops=&block_test_probe_ops;
	test->disk.private=test;
	test->disk.capacity=64U;
	test->disk.no_partition_scan=true;
	test->disk.dev=makedev(243,0);
	strlcpy(test->disk.name,"link-probe",sizeof(test->disk.name));
	completion_init(&test->entered,"probe-entered");
	completion_init(&test->release,"probe-release");
	completion_init(&test->done,"probe-removed");
	test->hold=true;
	if(add_disk(&test->disk)){
		check(false,"publish a disk with a blocked metadata read");
		goto out;
	}
	if(selftest_wait_completion(&test->entered)){
		check(false,"observe the automatic metadata probe entering I/O");
		goto out;
	}
	probe = blk_disk_probe_get_by_id(test->disk.registry_id);
	check(probe == &test->disk, "pin the active metadata probe before removal");
	if (!probe)
		goto out;
	worker=task_create_kernel_ex("probe-remove",block_test_probe_remove,test,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start disk removal during metadata I/O");
		goto out;
	}
	started=true;
	stopped=block_test_wait_probe_stop(&test->disk);
	check(stopped,"disk removal reaches the active metadata probe");
	wait_result=wait_for_completion_timeout(&test->done,30);
	if(wait_result!=ETIMEDOUT)
		log_error("metadata probe removal completed early: wait=%d removal=%d",
			wait_result,test->removed);
	check(stopped&&wait_result==ETIMEDOUT,
		"disk removal waits for the active metadata probe");
	complete_all(&test->release);
	blk_disk_probe_put(probe);
	probe = NULL;
	check(task_join(worker,&code)==0&&!code&&!test->removed,
		"drain the automatic reader before completing disk removal");
	started=false;
	check(!test->disk.registered&&!test->disk.registry_registered&&
		!test->disk.openers&&!test->disk.probe_users,
		"remove every published reference before releasing the disk backend");
out:
	complete_all(&test->release);
	if (probe)
		blk_disk_probe_put(probe);
	if(started)task_join(worker,&code);
	if(test->disk.registry_registered&&del_disk(&test->disk))return;
	free(test);
}

typedef struct block_probe_volume_remove{
	gendisk*disk;
	completion entered,done;
	int result;
}block_probe_volume_remove;

static int block_probe_volume_remove_task(void*data){
	block_probe_volume_remove*remove=data;
	complete(&remove->entered);
	remove->result=del_disk(remove->disk);
	complete(&remove->done);
	return 0;
}

static void block_test_probe_volume_claim(void){
	fat_test_disk*fixture=zalloc(sizeof(*fixture));
	file*probe_root=NULL,*mounted_root=NULL;
	block_probe_volume_remove remove={0};
	task*worker=NULL;
	uint8_t payload[BLOCK_SECTOR_SIZE]={0};
	int code;
	if(!fixture||fat_test_disk_init(fixture,FAT_KIND_12)!=0){
		check(false,"allocate a filesystem probe claim fixture");
		free(fixture);
		return;
	}
	fixture->disk.registered=false;
	strlcpy(fixture->disk.name,"probe-volume-claim",sizeof(fixture->disk.name));
	if(add_disk(&fixture->disk)!=0){
		check(false,"publish a filesystem probe claim fixture");
		fat_test_disk_destroy(fixture);
		free(fixture);
		return;
	}
	int r=file_probe_block_volume(&fat_driver,fixture->disk.registry_id,&probe_root);
	check(!r&&probe_root,"open an ephemeral background filesystem probe");
	if(!probe_root)goto out;
	check(!fixture->disk.shared_claim_count,
		"background filesystem probes do not retain a shared block claim");
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(0x40U+i);
	check(!blk_write(&fixture->disk,fixture->disk.capacity-1U,payload,sizeof(payload)),
		"a write succeeds while a background filesystem probe is open");
	r=file_open_block_volume(&fat_driver,fixture->disk.registry_id,true,&mounted_root);
	check(!r&&mounted_root,"open a real read-only filesystem mount after probing");
	if(mounted_root){
		check(blk_write(&fixture->disk,fixture->disk.capacity-1U,payload,sizeof(payload))==EBUSY,
			"a mounted filesystem still rejects an external write");
		file_unref(mounted_root),mounted_root=NULL;
	}
	remove.disk=&fixture->disk;
	completion_init(&remove.entered,"probe-volume-remove-entered");
	completion_init(&remove.done,"probe-volume-remove-done");
	worker=task_create_kernel_ex("probe-volume-remove",block_probe_volume_remove_task,
		&remove,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start removal while the probe is held");
		if(worker)task_free(worker),worker=NULL;
		goto out;
	}
	check(!wait_for_completion_timeout(&remove.entered,30),
		"start disk removal alongside the filesystem probe");
	check(wait_for_completion_timeout(&remove.done,30)==ETIMEDOUT,
		"disk removal waits for the active filesystem probe");
	file_unref(probe_root),probe_root=NULL;
	check(task_join(worker,&code)==0&&code==0&&remove.result==0,
		"disk removal completes after the filesystem probe closes");
	worker=NULL;
out:
	if(mounted_root)file_unref(mounted_root);
	if(probe_root)file_unref(probe_root);
	if(worker){
		if(probe_root)file_unref(probe_root);
		task_join(worker,&code);
	}
	if(fixture->disk.registry_registered)(void)del_disk(&fixture->disk);
	fat_test_disk_destroy(fixture);
	free(fixture);
}

static void block_test_fat_generation(void){
	block_probe_test*test=zalloc(sizeof(*test));
	fs_volume_metadata metadata;
	uint8_t*boot;
	if(!test){
		check(false,"allocate a FAT media-change fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.queue=&test->queue;
	test->disk.ops=&block_test_probe_ops;
	test->disk.private=test;
	test->disk.capacity=128U;
	test->disk.no_partition_scan=true;
	test->disk.dev=makedev(243,16);
	strlcpy(test->disk.name,"link-media",sizeof(test->disk.name));
	boot=test->data;
	block_test_store_le16(boot+11U,512U);
	boot[13]=1U,boot[16]=2U,boot[38]=0x29U;
	block_test_store_le16(boot+14U,1U);
	block_test_store_le16(boot+17U,16U);
	block_test_store_le16(boot+19U,128U);
	block_test_store_le16(boot+22U,1U);
	boot[39]=0x12U,boot[510]=0x55U,boot[511]=0xaaU;
	memcpy(boot+3U*512U,"NEWLABEL   ",11U);
	boot[3U*512U+11U]=0x08U;
	if(add_disk(&test->disk)){
		check(false,"publish a FAT disk for media generation checks");
		goto out;
	}
	blk_disk_probe_stop(&test->disk);
	test->change=true;
	check(fat_probe_metadata(&test->disk,&metadata)==ESTALE&&
		!metadata.uuid[0]&&!metadata.label[0],
		"reject mixed FAT UUID and label when media changes during the root read");
out:
	if(test->disk.registry_registered&&del_disk(&test->disk))return;
	free(test);
}

static bool block_test_folder(const char*path){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_READ|FILE_DIR);
	bool ok=r==0&&fo&&fo->type==FILE_FOLDER;
	if(fo)file_unref(fo);
	return ok;
}

static int block_test_read(const char*path,char*buffer,size_t size){
	file*fo=NULL;
	size_t done=0;
	int r;
	if((r=file_open(NULL,&fo,path,FILE_READ))!=0)return r;
	r=file_read(fo,buffer,size-1U,&done);
	file_unref(fo);
	if(r)return r;
	buffer[done]=0;
	return 0;
}

static uint64_t block_test_diskseq(const char*name){
	char path[FILE_PATH_MAX],value[64];
	if(snprintf(path,sizeof(path),"/sys/block/%s/diskseq",name)<0)return 0;
	if(block_test_read(path,value,sizeof(value))!=0)return 0;
	return strtoull(value,NULL,10);
}

static uint64_t block_test_wait_diskseq(const char*name){
	selftest_wait_loop_state("block disk sequence becomes nonzero","name=%s diskseq=0",name){
		uint64_t value=block_test_diskseq(name);
		if(value)return value;
		task_msleep(50);
	}
}

static uint64_t block_test_ioctl_sequence(file*fo){
	const uintn_t address=0x13000000U;
	mm_struct*mm=mm_new();
	uint64_t sequence=0;
	intn_t result=-1;
	if(!mm)return 0;
	if(!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!file_ioctl(fo,BLKGETDISKSEQ,address,mm,&result))
		(void)mm_copy_from_user(mm,&sequence,address,sizeof(sequence));
	mm_unref(mm);
	return sequence;
}

static __attribute__((noinline)) void block_test_media_sequence(void){
	gendisk*disk=NULL;
	file*whole=NULL,*partition=NULL,*attribute=NULL;
	blk_disk_record record;
	uint64_t before,after;
	char old_path[128],old_part[128],new_path[128],new_part[128],value[64];
	size_t done=0;
	if(ramdisk_create("link-media-seq",makedev(243,80),64U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create a disk that retains its object across media changes");
		return;
	}
	if(blk_partition_add(disk,0,8U,8U,"seq-part",NULL)){
		check(false,"publish the media-sequence test partition");
		goto out;
	}
	before=block_test_wait_diskseq(disk->name);
	snprintf(old_path,sizeof(old_path),"disk/by-diskseq/%"FMT_U64,before);
	snprintf(old_part,sizeof(old_part),"%s-part1",old_path);
	check(before&&block_test_wait_link(old_path,"/dev/link-media-seq")&&
		block_test_wait_link(old_part,"/dev/link-media-seq1"),
		"publish diskseq links for the original disk and partition");
	if(file_open(NULL,&whole,"/dev/link-media-seq",FILE_READ)||
		file_open(NULL,&partition,"/dev/link-media-seq1",FILE_READ)||
		file_open(NULL,&attribute,"/sys/block/link-media-seq/diskseq",FILE_READ)){
		check(false,"retain the disk, partition and sysfs handles across media replacement");
		goto out;
	}
	char parent_byte=1,part_byte=2;
	int read_error=file_pread(whole,8U*BLOCK_SECTOR_SIZE+17,&parent_byte,1);
	uint64_t reads=disk->partitions[0]->read_ops;
	check(!read_error&&!file_pread(partition,17,&part_byte,1)&&parent_byte==part_byte&&
		disk->partitions[0]->read_ops==reads,
		"a partition reuses metadata already read through the whole disk");
	reads=disk->read_ops;
	check(!file_pread(whole,8U*BLOCK_SECTOR_SIZE+17,&part_byte,1)&&disk->read_ops==reads,
		"a second raw read completes without block I/O");
	check(block_test_ioctl_sequence(whole)==before&&block_test_ioctl_sequence(partition)==before,
		"return the same original diskseq through parent and partition ioctls");
	blk_disk_notify_policy_change(disk);
	check(blk_disk_sequence(disk)==before,"keep diskseq unchanged for a policy-only event");
	blk_disk_notify_change(disk);
	after=blk_disk_sequence(disk);
	snprintf(new_path,sizeof(new_path),"disk/by-diskseq/%"FMT_U64,after);
	snprintf(new_part,sizeof(new_part),"%s-part1",new_path);
	check(after>before&&block_test_wait_link(new_path,"/dev/link-media-seq")&&
		block_test_wait_link(new_part,"/dev/link-media-seq1"),
		"allocate and publish a new global diskseq after media replacement");
	check(block_test_wait_missing(old_path)&&block_test_wait_missing(old_part),
		"remove the old diskseq and partition aliases for the replaced medium");
	check(blk_disk_record_get(disk->partitions[0],&record)==0&&record.diskseq==after&&
		block_test_ioctl_sequence(whole)==after&&block_test_ioctl_sequence(partition)==after,
		"reject an old diskseq comparison on both retained file handles and registry snapshots");
	check(file_read(attribute,value,sizeof(value)-1U,&done)==0&&done<sizeof(value),
		"read the retained diskseq attribute after media replacement");
	if(done>=sizeof(value))done=0;
	value[done]=0;
	check(strtoull(value,NULL,10)==after,"update an already-open diskseq attribute to the new sequence");
out:
	if(attribute)file_unref(attribute);
	if(partition)file_unref(partition);
	if(whole)file_unref(whole);
	if(disk)check(del_disk(disk)==0,"remove the disk after media sequence validation");
}

static int block_test_fat_fixture(
	gendisk*d,uint64_t sector,const char*boot_label,const char*root_label,
	const uint8_t serial[4],uint8_t signature
){
	uint8_t boot[BLOCK_SECTOR_SIZE],root[BLOCK_SECTOR_SIZE];
	int r;
	memzero(boot,sizeof(boot));
	memzero(root,sizeof(root));
	block_test_store_le16(boot+11U,BLOCK_SECTOR_SIZE);
	boot[13U]=1U,boot[16U]=2U,boot[21U]=0xf8U;
	block_test_store_le16(boot+14U,1U);
	block_test_store_le16(boot+17U,16U);
	block_test_store_le16(boot+19U,128U);
	block_test_store_le16(boot+22U,1U);
	boot[38U]=signature;
	memcpy(boot+39U,serial,4U);
	if(boot_label){
		memset(boot+43U,' ',11U);
		memcpy(boot+43U,boot_label,MIN(strlen(boot_label),11U));
	}
	boot[510U]=0x55U,boot[511U]=0xaaU;
	if(root_label){
		memset(root,' ',11U);
		memcpy(root,root_label,MIN(strlen(root_label),11U));
		root[11U]=0x08U;
	}
	if((r=blk_write(d,sector,boot,sizeof(boot)))!=0)return r;
	return blk_write(d,sector+3U,root,sizeof(root));
}

static int block_test_ext_fixture(
	gendisk*d,uint64_t sector,const uint8_t uuid[16],const char*label
){
	uint8_t super[1024];
	memzero(super,sizeof(super));
	block_test_store_le16(super+56U,0xef53U);
	memcpy(super+104U,uuid,16U);
	strlcpy((char*)super+120U,label,16U);
	return blk_write(d,sector+2U,super,sizeof(super));
}

static void block_test_gpt_entry(
	uint8_t*entry,uint64_t first,uint64_t last,uint8_t seed,const char*name
){
	for(size_t i=0;i<16U;i++)entry[i]=(uint8_t)(0xa0U+i);
	for(size_t i=0;i<16U;i++)entry[16U+i]=(uint8_t)(seed+i);
	block_test_store_le64(entry+32U,first);
	block_test_store_le64(entry+40U,last);
	block_test_store_utf16_name(entry,name);
}

static int block_test_gpt_create(gendisk*d){
	const size_t sectors=64U,block=BLOCK_SECTOR_SIZE;
	uint8_t*mbr=zalloc(block),*header=zalloc(block),*entries=zalloc(4U*block);
	int r;
	if(!mbr||!header||!entries){
		r=ENOMEM;
		goto out;
	}
	mbr[446U+4U]=0xeeU;
	block_test_store_le32(mbr+446U+8U,1U);
	block_test_store_le32(mbr+446U+12U,(uint32_t)(sectors-1U));
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	block_test_gpt_entry(entries,8U,15U,1U,"boot_a");
	block_test_gpt_entry(entries+128U,20U,27U,0x11U,"system_a");
	memcpy(header,"EFI PART",8U);
	block_test_store_le32(header+8U,0x00010000U);
	block_test_store_le32(header+12U,92U);
	block_test_store_le64(header+24U,1U);
	block_test_store_le64(header+32U,sectors-1U);
	block_test_store_le64(header+40U,3U);
	block_test_store_le64(header+48U,sectors-3U);
	header[56U]=0xa5U;
	block_test_store_le64(header+72U,2U);
	block_test_store_le32(header+80U,16U);
	block_test_store_le32(header+84U,128U);
	block_test_store_le32(header+88U,crc32(entries,16U*128U));
	block_test_store_le32(header+16U,crc32(header,92U));
	if((r=blk_write(d,0,mbr,block))!=0)goto out;
	if((r=blk_write(d,1,header,block))!=0)goto out;
	if((r=blk_write(d,2,entries,4U*block))!=0)goto out;
	r=blk_parse_partitions(d);
	out:
	free(entries);
	free(header);
	free(mbr);
	return r;
}

static bool block_test_identity(
	gendisk*d,const char*bus,const char*serial,const char*path,
	const char*usb_vendor,const char*usb_product,const char*usb_serial,
	unsigned revision,const char*controller,unsigned target,unsigned lun,
	bool scsi
){
	blk_disk_identity*id=zalloc(sizeof(*id)),*old;
	if(!id)return false;
	strlcpy(id->bus,bus,sizeof(id->bus));
	strlcpy(id->serial,serial,sizeof(id->serial));
	strlcpy(id->path,path,sizeof(id->path));
	strlcpy(id->usb_vendor,usb_vendor,sizeof(id->usb_vendor));
	strlcpy(id->usb_product,usb_product,sizeof(id->usb_product));
	strlcpy(id->usb_serial,usb_serial,sizeof(id->usb_serial));
	strlcpy(id->controller,controller,sizeof(id->controller));
	id->scsi_target=target,id->scsi_lun=lun,id->scsi_valid=scsi;
	id->usb_revision=(uint8_t)revision;
	spinlock_lock(&d->lifetime_lock);
	old=d->identity,d->identity=id;
	spinlock_unlock(&d->lifetime_lock);
	free(old);
	blk_disk_notify_policy_change(d);
	return true;
}

static __attribute__((noinline)) void block_test_boot_select(void){
	gendisk*early=NULL,*boot=NULL;
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	if((r=ramdisk_create("link-boot-early",makedev(242,48),
		16U*BLOCK_SECTOR_SIZE,&early))!=0){
		check(false,"create an early non-boot disk");
		goto out;
	}
	cmdline_set("block-link-boot-test=1",0);
	check(block_test_identity(early,"virtio","EARLY","pci-0000:00:09.0",
		NULL,NULL,NULL,0,"usb/early",0,0,false),
		"publish an earlier non-boot controller");
	check(block_test_wait_missing("block/bootdevice"),
		"do not guess a boot device without boot information");
	cmdline_set("androidboot.boot_devices=/dev/block/platform/soc/later/by-name",0);
	check(block_test_wait_missing("block/bootdevice"),
		"wait for the configured boot controller instead of using an earlier disk");
	if((r=ramdisk_create("link-boot",makedev(242,64),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create the configured boot disk");
		goto out;
	}
	check(block_test_identity(boot,"scsi","BOOT","pci-0000:00:0a.0",
		NULL,NULL,NULL,0,"soc/later",0,0,true),
		"publish the configured boot controller");
	check(blk_partition_add(boot,0,8,8,"boot_a",NULL)==0,
		"add a boot controller partition");
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/later"),
		"select the configured boot controller, not the earliest disk");
	check(block_test_wait_link("block/by-name","/dev/block/platform/soc/later/by-name"),
		"point Android by-name at the configured boot controller");
	check(block_test_wait_link("block/platform/soc/later/by-name/boot_a","/dev/link-boot1"),
		"create Android by-name links below the configured controller");
	check(del_disk(boot)==0,"remove the configured boot disk");
	boot=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"remove boot aliases when the configured controller goes away");
	check(block_test_wait_missing("block/by-name"),
		"do not leave Android by-name on an earlier non-boot disk");
	out:
	if(boot)del_disk(boot);
	if(early)del_disk(early);
	cmdline_set(saved,0);
	free(saved);
}

static __attribute__((noinline)) void block_test_boot_linux_name(void){
	gendisk*boot=NULL,*lun=NULL,*conflict=NULL;
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	cmdline_set(
		"androidboot.bootdevice=1d84000.ufshc "
		"androidboot.boot_devices=soc/1d84000.ufshc",0
	);
	if((r=ramdisk_create("link-ufs",makedev(242,80),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create a Linux-named UFS boot disk");
		goto out;
	}
	check(block_test_identity(boot,"scsi","UFS",
		"platform-1d84000.ufshc-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/1d84000.ufshc",0,0,true),
		"publish a Linux-named UFS controller");
	check(blk_partition_add(boot,0,8,8,"boot_a",NULL)==0,
		"add a UFS boot partition");
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"select the controller from androidboot.boot_devices");
	check(block_test_wait_link("block/by-name",
		"/dev/block/platform/soc/1d84000.ufshc/by-name"),
		"point Android by-name at the Linux-named controller");
	check(block_test_wait_link(
		"block/platform/soc/1d84000.ufshc/by-name/boot_a","/dev/link-ufs1"),
		"create Android by-name links below the Linux platform path");
	check(block_test_wait_link(
		"disk/by-path/platform-1d84000.ufshc-scsi-0:0:0:0","/dev/link-ufs"),
		"use the Linux platform name in udev by-path");
	check(block_test_wait_link(
		"disk/by-path/platform-1d84000.ufshc-scsi-0:0:0:0-part1",
		"/dev/link-ufs1"),
		"use the Linux platform name in udev partition by-path");
	if(ramdisk_create("link-ufs-lun",makedev(242,128),
		64U*BLOCK_SECTOR_SIZE,&lun))goto out;
	check(block_test_identity(lun,"scsi","UFS-LUN",
		"platform-1d84000.ufshc-scsi-0:0:0:1",
		NULL,NULL,NULL,0,"soc/1d84000.ufshc",0,1,true),
		"publish a second LUN on the same boot controller");
	cmdline_set("androidboot.bootdevice=missing",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_missing("block/bootdevice"),
		"clear aliases before testing the basename parameter alone");
	cmdline_set("androidboot.bootdevice=1d84000.ufshc",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"bootdevice alone accepts multiple LUNs on one controller");
	if(ramdisk_create("link-ufs-conflict",makedev(242,144),
		64U*BLOCK_SECTOR_SIZE,&conflict))goto out;
	check(block_test_identity(conflict,"scsi","UFS-CONFLICT","",
		NULL,NULL,NULL,0,"other/1d84000.ufshc",0,0,true),
		"publish another controller with the same basename");
	check(block_test_wait_missing("block/bootdevice"),
		"reject the same basename on different full controller paths");
	check(block_test_wait_missing("block/by-name"),
		"remove Android by-name when the boot controller is ambiguous");
	cmdline_set("androidboot.boot_devices=soc/1d84000.ufshc",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"boot_devices alone selects the full controller path with multiple LUNs");
	check(del_disk(conflict)==0,"remove the conflicting controller");
	conflict=NULL;
	cmdline_set("androidboot.bootdevice=1d84000.ufshc",0);
	check(del_disk(boot)==0,"remove the Linux-named UFS disk");
	boot=NULL;
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"retain bootdevice while another LUN still belongs to its controller");
	check(del_disk(lun)==0,"remove the last LUN on the boot controller");
	lun=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"remove boot aliases with the Linux-named disk");
	out:
	if(conflict)del_disk(conflict);
	if(lun)del_disk(lun);
	if(boot)del_disk(boot);
	cmdline_set(saved,0);
	free(saved);
}

static __attribute__((noinline)) void block_test_boot_fallback(void){
	void*tree=NULL,*saved_fdt=fdt_address;
	gendisk*other=NULL,*boot=NULL;
	blk_boot_partition hint;
	blk_partition_info info;
	struct{
		harddrive_device_path hd;
		efi_device_path_protocol end;
	}path={
		.hd={
			.header={MEDIA_DEVICE_PATH,MEDIA_HARDDRIVE_DP,sizeof(path.hd)},
			.part_number=1U,.part_start=8U,.part_size=8U,
			.mbr_type=MBR_TYPE_EFI_PARTITION_TABLE_HEADER,
			.signature_type=SIGNATURE_TYPE_GUID,
		},
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(path.end)},
	};
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int chosen,r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	cmdline_set("block-link-fallback-test=1",0);
	for(size_t index=0;index<sizeof(path.hd.signature);index++)
		path.hd.signature[index]=(uint8_t)(0xa0U+index);
	if(!uefi_loader_parse_boot_path(&path.hd.header,&hint)){
		check(false,"parse the loaded image hard-drive device path");
		goto out;
	}
	check(hint.scheme==BLK_PARTITION_GPT&&hint.start_lba==8U&&
		hint.size_lba==8U&&hint.signature_type==BLK_BOOT_SIGNATURE_GUID&&
		!memcmp(hint.signature,path.hd.signature,sizeof(hint.signature)),
		"preserve the unique partition GUID from the EFI HD signature");
	if(!(tree=malloc(4096))||fdt_create_empty_tree(tree,4096)||
		(chosen=fdt_add_subnode(tree,0,"chosen"))<0||
		fdt_setprop(tree,chosen,BLK_BOOT_PARTITION_PROP,
		&hint,sizeof(hint))){
		check(false,"build a boot partition hint");
		goto out;
	}
	fdt_address=tree;
	if((r=ramdisk_create("link-fallback-other",makedev(242,96),
		64U*BLOCK_SECTOR_SIZE,&other))!=0){
		check(false,"create a disk with a different boot signature");
		goto out;
	}
	check(block_test_identity(other,"scsi","OTHER",
		"platform-soc_other-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/other",0,0,true),
		"publish a non-boot controller");
	memzero(&info,sizeof(info));
	info.scheme=BLK_PARTITION_GPT;
	info.number=1U;
	info.start_lba=info.size_lba=8U;
	check(blk_partition_add(other,0,8,8,"boot_a",&info)==0,
		"add an unrelated partition with the same geometry");
	if((r=ramdisk_create("link-fallback-boot",makedev(242,112),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create the disk named by the boot partition hint");
		goto out;
	}
	check(block_test_identity(boot,"scsi","FALLBACK",
		"platform-soc_boot-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/boot",0,0,true),
		"publish the controller holding the running boot partition");
	spinlock_lock(&boot->lifetime_lock);
	memzero(&boot->partition,sizeof(boot->partition));
	boot->partition.scheme=BLK_PARTITION_GPT;
	boot->partition.size_lba=64U;
	memcpy(boot->partition.disk_guid,hint.signature,sizeof(hint.signature));
	spinlock_unlock(&boot->lifetime_lock);
	blk_disk_notify_policy_change(boot);
	info.number=1U;
	memcpy(info.unique_guid,hint.signature,sizeof(info.unique_guid));
	check(blk_partition_add(boot,0,8,8,"boot_a",&info)==0,
		"add the partition named by the boot partition hint");
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/boot"),
		"select the boot device from the running boot partition");
	check(block_test_wait_link("block/by-name",
		"/dev/block/platform/soc/boot/by-name"),
		"point Android by-name at the running boot partition");
	check(block_test_wait_link(
		"block/platform/soc/boot/by-name/boot_a","/dev/link-fallback-boot1"),
		"create by-name links for the running boot partition");
	spinlock_lock(&boot->partitions[0]->lifetime_lock);
	memzero(boot->partitions[0]->partition.unique_guid,sizeof(info.unique_guid));
	spinlock_unlock(&boot->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(boot->partitions[0]);
	check(block_test_wait_missing("block/bootdevice"),
		"a parent disk GUID cannot substitute for the EFI partition signature");
	spinlock_lock(&boot->partitions[0]->lifetime_lock);
	boot->partitions[0]->partition=info;
	spinlock_unlock(&boot->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(boot->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/boot"),
		"restore aliases only after the partition GUID matches the EFI signature");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	other->partitions[0]->partition=info;
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_missing("block/bootdevice"),
		"reject cloned partition GUIDs on different controllers");
	check(block_test_wait_missing("block/by-name"),
		"remove Android by-name instead of selecting an arbitrary cloned disk");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	memzero(other->partitions[0]->partition.unique_guid,sizeof(info.unique_guid));
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/boot"),
		"restore the uniquely identified boot controller after the conflict clears");
	check(del_disk(boot)==0,"remove the disk holding the running boot partition");
	boot=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"do not fall back to a partition with a different disk signature");
	info.scheme=BLK_PARTITION_ELTORITO;
	memzero(&hint,sizeof(hint));
	hint.scheme=BLK_PARTITION_ELTORITO;
	hint.start_lba=hint.size_lba=8U;
	check(fdt_setprop(tree,chosen,BLK_BOOT_PARTITION_PROP,&hint,sizeof(hint))==0,
		"publish an unsigned optical boot partition hint");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	other->partitions[0]->partition=info;
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/other"),
		"accept a unique unsigned optical boot candidate");
	if(ramdisk_create("link-optical-copy",makedev(242,160),
		64U*BLOCK_SECTOR_SIZE,&boot))goto out;
	check(block_test_identity(boot,"scsi","OPTICAL-COPY","",
		NULL,NULL,NULL,0,"soc/optical-copy",0,0,true),
		"publish a second controller holding the same optical image");
	check(blk_partition_add(boot,0,8,8,"boot_a",&info)==0,
		"publish identical unsigned optical partition geometry");
	check(block_test_wait_missing("block/bootdevice"),
		"reject multiple unsigned optical candidates on different controllers");
	check(del_disk(boot)==0,"remove the duplicate optical controller");
	boot=NULL;
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/other"),
		"reconcile optical aliases after removing a conflicting controller");
	out:
	if(boot)del_disk(boot);
	if(other)del_disk(other);
	fdt_address=saved_fdt;
	free(tree);
	cmdline_set(saved,0);
	free(saved);
}

static size_t block_test_links_to(const char*dir,const char*target){
	file*fo=NULL;
	char absolute[FILE_PATH_MAX],path[FILE_PATH_MAX];
	char name[FILE_NAME_MAX],value[FILE_PATH_MAX];
	size_t used=0,count=0;
	if(snprintf(absolute,sizeof(absolute),"/dev/%s",dir)<0)return 0;
	if(file_open(NULL,&fo,absolute,FILE_READ|FILE_DIR)!=0)return 0;
	for(size_t i=0,pos=0;i<4096U;i++){
		if(file_readdir(fo,&pos,name,sizeof(name))!=0)break;
		if(!name[0]||name[0]=='.')continue;
		if(snprintf(path,sizeof(path),"%s/%s",dir,name)<0)break;
		if(devfs_readlink(path,value,sizeof(value),&used)!=0)continue;
		if(used>=sizeof(value))continue;
		value[used]=0;
		if(!strcmp(value,target))count++;
	}
	file_unref(fo);
	return count;
}

static __attribute__((noinline)) void block_test_existing(void){
	blk_disk_record*records=NULL;
	size_t written=0,total=0;
	if(blk_registry_snapshot(NULL,0,&written,&total)!=0||!total)return;
	if(!(records=calloc(total,sizeof(*records))))return;
	if(blk_registry_snapshot(records,total,&written,&total)!=0)goto out;
	for(size_t i=0;i<written;i++){
		blk_disk_record*record=&records[i];
		char target[FILE_PATH_MAX],path[FILE_PATH_MAX];
		bool virtio,usb;
		if(record->parent_id)continue;
		if(snprintf(target,sizeof(target),"/dev/%s",record->name)<0)continue;
		snprintf(path,sizeof(path),"block/%s",record->name);
		check(block_test_wait_link(path,target),"link every existing Android block device");
		if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64,
			record->diskseq)<0)continue;
		check(block_test_wait_link(path,target),"link every existing disk by diskseq");
		virtio=!strcmp(record->identity.bus,"virtio")&&record->identity.serial[0];
		usb=record->identity.usb_serial[0]||record->identity.usb_product[0];
		if(virtio||usb)
			check(block_test_links_to("disk/by-id",target)>0,
				"give existing virtio and USB disks a by-id link");
		if(record->identity.path[0])
			check(block_test_links_to("disk/by-path",target)>0,
				"give existing disks a by-path link");
	}
	out:
	free(records);
}

static __attribute__((noinline)) void block_test_links(void){
	static const uint8_t serial_a[4]={1U,2U,3U,4U};
	static const uint8_t serial_b[4]={5U,6U,7U,8U};
	static const uint8_t serial_gpt[4]={0xcdU,0xabU,0x34U,0x12U};
	static const uint8_t ext_uuid[16]={
		0x12U,0x34U,0x56U,0x78U,0x9aU,0xbcU,0xdeU,0xf0U,
		0x11U,0x22U,0x33U,0x44U,0x55U,0x66U,0x77U,0x88U,
	};
	gendisk*gpt=NULL,*dup_a=NULL,*dup_b=NULL,*dup_c=NULL;
	file*diskseq_pin=NULL;
	uint64_t seq=0;
	size_t copied=0;
	uint8_t verify[BLOCK_SECTOR_SIZE];
	char path[FILE_PATH_MAX];
	int r;
	block_test_existing();
	if((r=ramdisk_create("link-gpt",makedev(242,0),64U*BLOCK_SECTOR_SIZE,&gpt))!=0){
		check(false,"create a disk for persistent link tests");
		goto out;
	}
	check(block_test_identity(gpt,"virtio","TESTSERIAL","pci-0000:00:08.0",
		NULL,NULL,NULL,0,"virtual/link-gpt",0,0,false),"publish a virtio disk identity");
	if((r=block_test_gpt_create(gpt))!=0){
		check(false,"create a GPT fixture for link tests");
		goto out;
	}
	check(
		gpt->partitions[0]&&gpt->partitions[1]&&
		!strcmp(gpt->partitions[0]->part_label,"boot_a")&&
		!strcmp(gpt->partitions[1]->part_label,"system_a"),
		"parse the two GPT partitions used by the link tests"
	);
	check(
		block_test_fat_fixture(gpt->partitions[0],0,"BOOTFS","bootfs",serial_gpt,0x29U)==0,
		"write a FAT volume with a root volume label"
	);
	check(
		blk_read(gpt->partitions[0],0,verify,sizeof(verify))==0&&
		verify[16U]==2U&&verify[510U]==0x55U,
		"read back the FAT volume written to the GPT partition"
	);
	check(
		block_test_ext_fixture(gpt->partitions[1],0,ext_uuid,"systemfs")==0,
		"write an ext volume for UUID links"
	);
	gendisk*held=blk_disk_get_by_id(gpt->registry_id);
	check(held&&del_disk(gpt)==EBUSY,"retain a disk with a normal reader during removal");
	if(held)blk_disk_put(held);
	blk_disk_notify_change(gpt);
	if(!(seq=blk_disk_sequence(gpt))){
		check(false,"expose /sys/block/link-gpt/diskseq");
		goto out;
	}
	check(block_test_wait_link("block/link-gpt","/dev/link-gpt"),
		"link an Android block node");
	check(block_test_wait_link("block/link-gpt1","/dev/link-gpt1"),
		"link an Android partition node");
	check(block_test_wait_link(
		"block/platform/virtual/link-gpt/by-name/boot_a","/dev/link-gpt1"),
		"link an Android controller by-name partition");
	check(block_test_folder("/dev/block/platform/virtual/link-gpt/by-name"),
		"create the Android controller by-name folder");
	check(block_test_wait_link(
		"disk/by-id/virtio-TESTSERIAL","/dev/link-gpt"),
		"create the udev virtio by-id link");
	check(block_test_wait_link(
		"disk/by-id/virtio-TESTSERIAL-part1","/dev/link-gpt1"),
		"create the udev virtio partition by-id link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:08.0","/dev/link-gpt"),
		"create the udev by-path link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:08.0-part2","/dev/link-gpt2"),
		"create the udev partition by-path link");
	check(block_test_wait_link(
		"disk/by-partlabel/boot_a","/dev/link-gpt1"),
		"create the udev PARTLABEL link");
	check(block_test_wait_link(
		"disk/by-partuuid/04030201-0605-0807-090a-0b0c0d0e0f10","/dev/link-gpt1"),
		"create the udev PARTUUID link");
	check(block_test_wait_link(
		"disk/by-partuuid/14131211-1615-1817-191a-1b1c1d1e1f20","/dev/link-gpt2"),
		"create the second udev PARTUUID link");
	check(block_test_wait_link("disk/by-label/bootfs","/dev/link-gpt1"),
		"prefer the FAT root label over the boot label");
	check(block_test_wait_missing("disk/by-label/BOOTFS"),
		"do not create a FAT boot label link when a root label exists");
	check(block_test_wait_link("disk/by-uuid/1234-ABCD","/dev/link-gpt1"),
		"create the FAT UUID link without a partition suffix");
	check(block_test_wait_link(
		"disk/by-uuid/12345678-9abc-def0-1122-334455667788","/dev/link-gpt2"),
		"create the ext UUID link without a partition suffix");
	check(block_test_wait_link("disk/by-label/systemfs","/dev/link-gpt2"),
		"create the ext label link");
	if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64,seq)<0)goto out;
	check(block_test_wait_link(path,"/dev/link-gpt"),
		"create the udev by-diskseq link");
	if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64"-part1",seq)<0)goto out;
	check(block_test_wait_link(path,"/dev/link-gpt1"),
		"create the udev partition by-diskseq link");
	block_test_boot_select();
	block_test_boot_linux_name();
	block_test_boot_fallback();
	if((r=ramdisk_create("link-dup-a",makedev(242,16),16U*BLOCK_SECTOR_SIZE,&dup_a))!=0){
		check(false,"create the first duplicate-label disk");
		goto out;
	}
	if((r=ramdisk_create("link-dup-b",makedev(242,32),16U*BLOCK_SECTOR_SIZE,&dup_b))!=0){
		check(false,"create the second duplicate-label disk");
		goto out;
	}
	check(block_test_identity(dup_b,"scsi","","pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:0:0",
		"abcd","1234","SERIAL",2U,"",0,0,true),"publish a USB disk identity");
	if((r=ramdisk_create("link-dup-c",makedev(242,40),16U*BLOCK_SECTOR_SIZE,&dup_c))!=0){
		check(false,"create the second USB LUN disk");
		goto out;
	}
	check(block_test_identity(dup_c,"scsi","","pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:1:0",
		"abcd","1234","SERIAL",2U,"",0,1,true),"publish a second USB LUN identity");
	check(block_test_fat_fixture(dup_a,0,NULL,"DUPLABEL",serial_a,0x28U)==0,
		"write the first duplicate-label FAT volume");
	check(
		blk_read(dup_a,0,verify,sizeof(verify))==0&&
		verify[16U]==2U&&verify[510U]==0x55U,
		"read back the first duplicate-label FAT volume"
	);
	check(block_test_fat_fixture(dup_b,0,"BOOTB","DUPLABEL",serial_b,0x29U)==0,
		"write the second duplicate-label FAT volume");
	blk_disk_notify_change(dup_a);
	blk_disk_notify_change(dup_b);
	check(block_test_wait_link("disk/by-label/DUPLABEL","/dev/link-dup-b"),
		"resolve a label collision to the newest disk");
	check(block_test_wait_missing("disk/by-label/BOOTB"),
		"prefer the root label in a FAT volume with both labels");
	check(block_test_wait_link("disk/by-uuid/0403-0201","/dev/link-dup-a"),
		"read a FAT serial from a 0x28 extended boot signature");
	check(block_test_folder("/dev/block/platform/virtual/link-dup-a/by-name"),
		"create an Android by-name folder for a disk without partitions");
	check(block_test_wait_link("disk/by-id/usb-abcd_1234_SERIAL-0:0","/dev/link-dup-b"),
		"create the udev USB by-id link with target and LUN");
	check(block_test_wait_link("disk/by-id/usb-abcd_1234_SERIAL-0:1","/dev/link-dup-c"),
		"keep the second USB LUN by-id link distinct");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:0:0","/dev/link-dup-b"),
		"create the udev USB by-path link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:14.0-usbv2-0:2:1.0-scsi-0:0:0:0","/dev/link-dup-b"),
		"create the udev USB revision by-path link");
	check(del_disk(dup_c)==0,"remove the second USB LUN disk");
	dup_c=NULL;
	check(block_test_wait_missing("disk/by-id/usb-abcd_1234_SERIAL-0:1"),
		"remove only the second USB LUN by-id link");
	check(del_disk(dup_b)==0,"remove the newest duplicate-label disk");
	dup_b=NULL;
	check(block_test_wait_link("disk/by-label/DUPLABEL","/dev/link-dup-a"),
		"promote the older disk after removing the label collision winner");
	check(block_test_wait_missing("disk/by-id/usb-abcd_1234_SERIAL-0:0"),
		"remove USB links when the disk goes away");
	check(del_disk(dup_a)==0,"remove the older duplicate-label disk");
	dup_a=NULL;
	check(block_test_wait_missing("disk/by-label/DUPLABEL"),
		"remove the last duplicate-label link");
	check(block_test_wait_missing("disk/by-uuid/0403-0201"),
		"remove FAT UUID links when the disk goes away");
	check(block_test_wait_missing("block/link-dup-a"),
		"remove Android block links when the disk goes away");
	check(file_open(NULL,&diskseq_pin,"/sys/block/link-gpt/diskseq",FILE_READ)==0&&
		diskseq_pin,"keep the GPT diskseq attribute open across unplug");
	check(del_disk(gpt)==0,"remove the GPT link-test disk");
	gpt=NULL;
	check(block_test_wait_missing("block/link-gpt"),"remove the Android GPT disk link");
	check(block_test_wait_missing("block/platform/virtual/link-gpt/by-name/boot_a"),
		"remove Android controller by-name links on unplug");
	check(block_test_wait_missing("disk/by-partlabel/boot_a"),
		"remove udev PARTLABEL links on unplug");
	check(block_test_wait_missing("disk/by-label/systemfs"),
		"remove filesystem links on unplug");
	check(diskseq_pin&&block_test_wait_missing("/sys/block/link-gpt/diskseq"),
		"retire a pinned diskseq attribute without blocking link removal");
	check(file_read(diskseq_pin,verify,1,&copied)==ENODEV&&!copied,
		"fence the retired diskseq attribute on its retained file");
	if(diskseq_pin)file_unref(diskseq_pin),diskseq_pin=NULL;
	check(block_test_wait_missing("/sys/block/link-gpt/diskseq"),
		"keep the retired diskseq path absent after its last reader closes");
	out:
	if(diskseq_pin)file_unref(diskseq_pin);
	if(dup_b)del_disk(dup_b);
	if(dup_c)del_disk(dup_c);
	if(dup_a)del_disk(dup_a);
	if(gpt)del_disk(gpt);
}

typedef struct block_inline_wake_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	bio*dispatched[4];
	unsigned count;
	completion wake;
	bio first;
	bio_vec first_vec;
	uint8_t first_data[BLOCK_SECTOR_SIZE];
	completion first_done;
	int first_result;
}block_inline_wake_fixture;

static int block_inline_wake_submit(gendisk*d,bio*b){
	block_inline_wake_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	if(test->count<ARRAY_SIZE(test->dispatched))
		test->dispatched[test->count++]=b;
	spinlock_unlock(&test->lock);
	complete(&test->wake);
	return 0;
}

static const block_device_operations block_inline_wake_ops={
	.submit=block_inline_wake_submit,
};

static bool block_inline_wake_wait(
	block_inline_wake_fixture*test,unsigned count,unsigned timeout
){
	uint64_t deadline=timer_read_milliseconds()+timeout;
	for(;;){
		bool ready;
		spinlock_lock(&test->lock);
		ready=test->count>=count;
		spinlock_unlock(&test->lock);
		if(ready)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static int block_inline_wake_first(void*data){
	block_inline_wake_fixture*test=data;
	test->first_result=submit_bio_wait(&test->first);
	complete(&test->first_done);
	return 0;
}

static __attribute__((noinline)) void block_test_inline_completion_wakeup(void){
	block_inline_wake_fixture*test=zalloc(sizeof(*test));
	uint8_t second_data[BLOCK_SECTOR_SIZE]={0},third_data[BLOCK_SECTOR_SIZE]={0};
	bio_vec second_vec={.data=second_data,.len=sizeof(second_data)};
	bio_vec third_vec={.data=third_data,.len=sizeof(third_data)};
	bio*second=zalloc(sizeof(*second)),*third=zalloc(sizeof(*third));
	task*worker=NULL;
	unsigned completed=0;
	bool started=false,woke=false,second_done=false;
	int code=0,r=0;
	if(!test||!second||!third){
		check(false,"allocate an inline completion wake fixture");
		free(second),free(third),free(test);
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->wake,"block-inline-wake");
	completion_init(&test->first_done,"block-inline-first-done");
	blk_queue_init(&test->queue);
	test->queue.queue_depth=1;
	test->disk.dev=makedev(243,144);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_inline_wake_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"inline-wake",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish an inline completion wake fixture");
		goto out;
	}
	blk_disk_probe_stop(&test->disk);
	test->first_vec=(bio_vec){.data=test->first_data,.len=sizeof(test->first_data)};
	test->first=(bio){.disk=&test->disk,.op=BIO_READ,
		.vecs=&test->first_vec,.vec_count=1,.bytes=sizeof(test->first_data)};
	worker=task_create_kernel_ex("block-inline-wake",block_inline_wake_first,
		test,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the inline completion wake waiter");
		goto out;
	}
	started=true;
	if(!block_inline_wake_wait(test,1,1000)){
		check(false,"dispatch the waited request before the queue fills");
		goto out;
	}
	*second=(bio){.disk=&test->disk,.sector=1,.op=BIO_READ,
		.vecs=&second_vec,.vec_count=1,.bytes=sizeof(second_data)};
	if(submit_bio(second)){
		check(false,"queue a second request behind the waited request");
		goto out;
	}
	task_msleep(1);
	bio_endio(test->dispatched[0],0),completed=1;
	woke=block_inline_wake_wait(test,2,1000);
	check(woke,"inline completion wakes the queued request");
	if(woke){
		bio_endio(test->dispatched[1],0),completed=2;
		second_done=!wait_for_completion_timeout(&second->done,1000);
	}else{
		*third=(bio){.disk=&test->disk,.sector=2,.op=BIO_READ,
			.vecs=&third_vec,.vec_count=1,.bytes=sizeof(third_data)};
		if(!submit_bio(third)&&block_inline_wake_wait(test,2,1000)){
			bio_endio(test->dispatched[1],0),completed=2;
			second_done=!wait_for_completion_timeout(&second->done,1000);
			if(block_inline_wake_wait(test,3,1000)){
				bio_endio(test->dispatched[2],0),completed=3;
				(void)wait_for_completion_timeout(&third->done,1000);
			}
		}
	}
	check(second_done&&second->status==0,
		"finish the queued request after the inline wake");
out:
	complete_all(&test->wake);
	if(test->count>completed)
		for(unsigned i=completed;i<test->count;i++)
			bio_endio(test->dispatched[i],0);
	if(started)check(!task_join(worker,&code)&&!code&&!test->first_result,
		"complete and join the waited BIO after inline dispatch");
	if(test->disk.registry_registered){
		r=del_disk(&test->disk);
		if(r)log_error("inline completion wake fixture removal failed: %d",r);
	}
	free(second),free(third);
	free(test);
}

typedef struct block_nested_fixture block_nested_fixture;

typedef struct block_nested_io{
	block_nested_fixture*fixture;
	gendisk*disk;
	bio request;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	int result;
	completion done;
}block_nested_io;

struct block_nested_fixture{
	gendisk upper[2],lower;
	request_queue upper_queue[2],lower_queue;
	spinlock lock;
	bio*lower_dispatched[2];
	unsigned lower_count;
	completion lower_dispatched_signal;
};

static int block_nested_upper_submit(gendisk*d,bio*b){
	gendisk*lower=d?d->private:NULL;
	bio child;
	int r;
	if(!lower||!b)return EINVAL;
	child=(bio){.disk=lower,.sector=b->sector,.op=b->op,.opf=b->opf,
		.vecs=b->vecs,.vec_count=b->vec_count,.bytes=b->bytes,
		.holder=b->holder,.raw_write_unprotected=b->raw_write_unprotected};
	r=submit_bio_wait(&child);
	bio_endio(b,r);
	return 0;
}

static int block_nested_lower_submit(gendisk*d,bio*b){
	block_nested_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	if(test->lower_count<ARRAY_SIZE(test->lower_dispatched))
		test->lower_dispatched[test->lower_count++]=b;
	spinlock_unlock(&test->lock);
	complete(&test->lower_dispatched_signal);
	return 0;
}

static const block_device_operations block_nested_upper_ops={
	.submit=block_nested_upper_submit,
};

static const block_device_operations block_nested_lower_ops={
	.submit=block_nested_lower_submit,
};

static int block_nested_worker(void*data){
	block_nested_io*io=data;
	io->result=submit_bio_wait(&io->request);
	complete(&io->done);
	return 0;
}

static __attribute__((noinline)) void block_test_nested_submit_progress(void){
	block_nested_fixture*test=zalloc(sizeof(*test));
	block_nested_io*io=zalloc(sizeof(*io)*2);
	task*worker[2]={0};
	bool green=false;
	int code;
	if(!test||!io){
		check(false,"allocate a nested stacked submit fixture");
		free(io),free(test);
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->lower_dispatched_signal,"block-nested-lower-dispatched");
	blk_queue_init(&test->lower_queue);
	test->lower_queue.queue_depth=2;
	test->lower.dev=makedev(243,226);
	test->lower.capacity=8;
	test->lower.queue=&test->lower_queue;
	test->lower.ops=&block_nested_lower_ops;
	test->lower.private=test;
	test->lower.no_partition_scan=true;
	strlcpy(test->lower.name,"nested-lower",sizeof(test->lower.name));
	if(add_disk(&test->lower)){
		check(false,"publish the nested lower disk");
		goto out;
	}
	blk_disk_probe_stop(&test->lower);
	for(unsigned i=0;i<2;i++){
		blk_queue_init(&test->upper_queue[i]);
		test->upper[i].dev=makedev(243,224+i);
		test->upper[i].capacity=8;
		test->upper[i].queue=&test->upper_queue[i];
		test->upper[i].ops=&block_nested_upper_ops;
		test->upper[i].private=&test->lower;
		test->upper[i].no_partition_scan=true;
		snprintf(test->upper[i].name,sizeof(test->upper[i].name),"nested-upper-%u",i);
		if(add_disk(&test->upper[i])){
			check(false,"publish a nested upper disk");
			goto out;
		}
		blk_disk_probe_stop(&test->upper[i]);
	}
	for(unsigned i=0;i<2;i++){
		io[i].fixture=test;
		io[i].disk=&test->upper[i];
		io[i].vec=(bio_vec){.data=io[i].data,.len=sizeof(io[i].data)};
		io[i].request=(bio){.disk=io[i].disk,.op=BIO_READ,
			.vecs=&io[i].vec,.vec_count=1,.bytes=sizeof(io[i].data)};
		completion_init(&io[i].done,i?"block-nested-done-1":"block-nested-done-0");
		worker[i]=task_create_kernel_ex(i?"block-nested-1":"block-nested-0",
			block_nested_worker,&io[i],TASK_PRIORITY_DEFAULT,false);
		if(!worker[i]){
			check(false,"create the nested stacked waiter");
			goto out;
		}
		if(task_start(worker[i])){
			task_free(worker[i]),worker[i]=NULL;
			check(false,"start the nested stacked waiter");
			goto out;
		}
	}
	green=true;
	for(unsigned i=0;i<2;i++){
		if(wait_for_completion_timeout(&test->lower_dispatched_signal,1000)){
			green=false;
			break;
		}
	}
	check(green&&test->lower_count==2,
		"two nested waited submits reach the shared lower queue");
	if(green&&test->lower_count==2){
		for(unsigned i=0;i<2;i++){
			bio*held=NULL;
			spinlock_lock(&test->lock);
			held=test->lower_dispatched[i];
			spinlock_unlock(&test->lock);
			bio_endio(held,0);
		}
		for(unsigned i=0;i<2;i++){
			check(!wait_for_completion_timeout(&io[i].done,1000)&&
				!io[i].result,"complete a nested waited submit");
		}
		for(unsigned i=0;i<2;i++){
			check(!task_join(worker[i],&code)&&!code,
				"join the nested stacked waiter");
			worker[i]=NULL;
		}
	}
out:
	if(!green||test->lower_count!=2)return;
	for(unsigned i=0;i<2;i++)if(test->upper[i].registry_registered)
		check(!del_disk(&test->upper[i]),"remove a nested upper disk");
	if(test->lower.registry_registered)
		check(!del_disk(&test->lower),"remove the nested lower disk");
	free(io),free(test);
}

typedef struct block_swcrypt_write_ctx{
	bio*request;
	completion done;
	int result;
}block_swcrypt_write_ctx;

static int block_swcrypt_write_worker(void*data){
	block_swcrypt_write_ctx*ctx=data;
	ctx->result=submit_bio_wait(ctx->request);
	complete(&ctx->done);
	return 0;
}

static __attribute__((noinline)) void block_test_software_crypto_wait(void){
	gendisk*disk=NULL;
	uint8_t key_bytes[BLK_CRYPTO_MAX_RAW_KEY_SIZE];
	uint8_t*plain=zalloc(4096),*cipher=zalloc(4096),*output=zalloc(4096);
	blk_crypto_key key;
	bio_crypt_ctx context;
	bio_vec vec;
	bio*request=zalloc(sizeof(*request));
	bio_vec*write_vec=zalloc(sizeof(*write_vec));
	block_swcrypt_write_ctx*ctx=zalloc(sizeof(*ctx));
	task*worker=NULL;
	bool worker_started=false,bounded_failure=false;
	int r=-1;
	if(!plain||!cipher||!output||!request||!write_vec||!ctx){
		check(false,"allocate software-crypto buffers");
		free(plain),free(cipher),free(output);
		free(request),free(write_vec),free(ctx);
		return;
	}
	for(unsigned i=0;i<sizeof(key_bytes);i++)key_bytes[i]=(uint8_t)(i*7U+3U);
	for(unsigned i=0;i<4096;i++)plain[i]=(uint8_t)(i*13U+5U);
	if(ramdisk_create("sw-crypto-wait",makedev(241,96),8192U,&disk)){
		check(false,"create a software-crypto RAM disk");
		free(plain),free(cipher),free(output);
		free(request),free(write_vec),free(ctx);
		return;
	}
	blk_disk_probe_stop(disk);
	r=blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),
		BLK_CRYPTO_KEY_TYPE_RAW,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096);
	check(!r,"initialize a software raw AES-XTS key");
	if(!r){
		context=(bio_crypt_ctx){.bc_key=&key,.software=true};
		context.bc_dun[0]=7;
		*write_vec=(bio_vec){.data=plain,.len=4096};
		*request=(bio){.disk=disk,.op=BIO_WRITE,.vecs=write_vec,.vec_count=1,
			.bytes=4096,.crypt_ctx=&context};
		ctx->request=request;
		completion_init(&ctx->done,"sw-crypto-write");
		worker=task_create_kernel_ex("sw-crypto-write",block_swcrypt_write_worker,
			ctx,TASK_PRIORITY_DEFAULT,false);
		if(!worker||task_start(worker)){
			check(false,"start the software-crypto wait worker");
			worker=NULL;
		}else{
			worker_started=true;
			r=wait_for_completion_timeout(&ctx->done,1000);
			if(r){
				bounded_failure=true;
				check(false,"software-crypto write completes through submit_bio_wait");
			}else{
				int code=0;
				check(!task_join(worker,&code)&&!code&&!ctx->result,
					"software-crypto write completes through submit_bio_wait");
				worker_started=false;
				r=ctx->result;
				if(!r){
					check(!blk_read_raw(disk,0,cipher,4096)&&
						memcmp(cipher,plain,4096),
						"software-crypto write encrypts the stored bytes");
					vec=(bio_vec){.data=output,.len=4096};
					*request=(bio){.disk=disk,.op=BIO_READ,.vecs=&vec,.vec_count=1,
						.bytes=4096,.crypt_ctx=&context};
					r=submit_bio_wait(request);
					check(!r&&!memcmp(output,plain,4096),
						"software-crypto read decrypts through submit_bio_wait");
				}
			}
		}
		explicit_bzero(&key,sizeof(key));
	}
	if(!bounded_failure){
		if(worker_started){
			int code=0;
			(void)task_join(worker,&code);
		}
		check(!del_disk(disk),"remove the software-crypto fixture");
		free(plain),free(cipher),free(output);
		free(request),free(write_vec),free(ctx);
	}
}

typedef struct block_unprotected_fixture{
	gendisk disk;
	request_queue queue;
	unsigned submits,opf;
	bool raw_unprotected;
}block_unprotected_fixture;

static int block_unprotected_submit(gendisk*d,bio*b){
	block_unprotected_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->submits++;
	test->raw_unprotected=b->raw_write_unprotected;
	test->opf=b->opf;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_unprotected_ops={
	.submit=block_unprotected_submit,
};

static __attribute__((noinline)) void block_test_unprotected_write(void){
	block_unprotected_fixture*test=zalloc(sizeof(*test));
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	unsigned char mounted=0,foreign=0;
	int r;
	if(!test){
		check(false,"allocate an unprotected write fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,160);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_unprotected_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"unprotected-write",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish an unprotected write fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	check(!blk_claim(&test->disk,&mounted),"claim the disk for a mounted writer");
	r=blk_write_owner_unprotected(&test->disk,0,data,sizeof(data),&foreign,true);
	check(!r&&test->submits==1&&test->raw_unprotected&&test->opf==REQ_SYNC,
		"unprotected raw write preserves its flag and sync operation flags");
	r=blk_write_owner_unprotected(&test->disk,0,data,sizeof(data),&foreign,false);
	check(r==EBUSY&&test->submits==1,
		"protected foreign write still fails against the mounted claim");
	blk_release(&test->disk,&mounted);
	check(!del_disk(&test->disk),"remove the unprotected write fixture");
	free(test);
}

typedef struct block_deferred_fixture{
	gendisk disk;
	request_queue queue;
	bio*dispatch;
}block_deferred_fixture;

static int block_deferred_submit(gendisk*d,bio*b){
	block_deferred_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->dispatch=b;
	return 0;
}

static const block_device_operations block_deferred_ops={
	.submit=block_deferred_submit,
};

static bool block_deferred_init(
	block_deferred_fixture*test,const char*name,dev_t dev
){
	blk_queue_init(&test->queue);
	test->disk.dev=dev;
	test->disk.capacity=32;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_deferred_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,name,sizeof(test->disk.name));
	return !add_disk(&test->disk);
}

static __attribute__((noinline)) void block_test_deferred_partition_release(void){
	block_deferred_fixture*test=zalloc(sizeof(*test));
	file*partition_file=NULL;
	gendisk*partition=NULL;
	int r;
	if(!test){
		check(false,"allocate a deferred partition release fixture");
		return;
	}
	if(!block_deferred_init(test,"deferred-part",makedev(243,176))){
		check(false,"publish a deferred partition release fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	if(blk_partition_add(&test->disk,0,8U,8U,NULL,NULL)){
		check(false,"publish a partition for deferred release");
		goto out;
	}
	partition=test->disk.partitions[0];
	blk_disk_probe_stop(partition);
	check(!file_open(NULL,&partition_file,"/dev/deferred-part1",FILE_READ)&&
		partition_file,"open a partition before deferred removal");
	if(!partition_file)goto out;
	spinlock_lock(&test->disk.lifetime_lock);
	test->disk.removing=true;
	spinlock_unlock(&test->disk.lifetime_lock);
	r=del_disk(&test->disk);
	check(r==EBUSY&&test->disk.removing&&test->disk.registered&&
		test->disk.registry_registered&&
		partition&&partition->registered,
		"busy partition keeps removal intent and both registrations");
	file_unref(partition_file);
	partition_file=NULL;
	r=del_disk(&test->disk);
	check(!r&&!test->disk.registered&&!test->disk.registry_registered,
		"closing the last partition reference allows parent removal");
out:
	if(partition_file)file_unref(partition_file);
	if(test->disk.registry_registered){
		r=del_disk(&test->disk);
		if(r)log_error("deferred partition fixture removal failed: %d",r);
	}
	free(test);
}

static __attribute__((noinline)) void block_test_deferred_inflight_release(void){
	block_deferred_fixture*test=zalloc(sizeof(*test));
	file*partition_file=NULL;
	gendisk*partition=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	bio_vec vec={.data=data,.len=sizeof(data)};
	bio*request=zalloc(sizeof(*request));
	bio*dispatch=NULL;
	uint64_t deadline;
	bool submitted=false,request_done=false;
	int r;
	if(!test||!request){
		check(false,"allocate a deferred in-flight release fixture");
		free(request),free(test);
		return;
	}
	if(!block_deferred_init(test,"deferred-io",makedev(243,192))){
		check(false,"publish a deferred in-flight release fixture");
		free(request),free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	if(blk_partition_add(&test->disk,0,8U,8U,NULL,NULL)){
		check(false,"publish a partition for deferred in-flight release");
		goto out;
	}
	partition=test->disk.partitions[0];
	blk_disk_probe_stop(partition);
	check(!file_open(NULL,&partition_file,"/dev/deferred-io1",FILE_READ)&&
		partition_file,"open a partition for deferred in-flight release");
	if(!partition_file)goto out;
	*request=(bio){.disk=partition,.sector=0,.op=BIO_READ,
		.vecs=&vec,.vec_count=1,.bytes=sizeof(data)};
	if(submit_bio(request)){
		check(false,"submit I/O during deferred in-flight release");
		goto out;
	}
	submitted=true;
	deadline=timer_read_milliseconds()+1000;
	while(!test->dispatch&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(test->dispatch!=NULL,"dispatch I/O before final partition close");
	if(!test->dispatch)goto out;
	spinlock_lock(&test->disk.lifetime_lock);
	test->disk.removing=true;
	spinlock_unlock(&test->disk.lifetime_lock);
	file_unref(partition_file);
	partition_file=NULL;
	check(test->disk.removing&&test->disk.registered,
		"final close preserves the active partition I/O lifetime");
	dispatch=test->dispatch;
	test->dispatch=NULL;
	bio_endio(dispatch,0);
	request_done=!wait_for_completion_timeout(&request->done,1000);
	check(request_done,
		"finish the in-flight partition request");
	r=del_disk(&test->disk);
	check(!r&&!test->disk.registered&&!test->disk.registry_registered,
		"draining partition I/O allows explicit parent removal");
out:
	if(test->dispatch){
		dispatch=test->dispatch;
		test->dispatch=NULL;
		bio_endio(dispatch,0);
		if(submitted)request_done=!wait_for_completion_timeout(&request->done,1000);
	}
	if(partition_file)file_unref(partition_file);
	if(test->disk.registry_registered){
		r=del_disk(&test->disk);
		if(r)log_error("deferred in-flight fixture removal failed: %d",r);
	}
	if(!submitted||request_done){
		free(request);
		free(test);
	}
}

typedef struct block_wait_race_fixture{
	gendisk disk;
	request_queue queue;
	bio*request;
	bio*dispatch;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	completion dispatched,poison_ready,done_poisoned,waiter_done,released;
	unsigned endio_calls,releases;
	int waiter_result;
	bool poisoned,saw_poison;
}block_wait_race_fixture;

static block_wait_race_fixture*block_wait_race_active;

static int block_wait_race_submit(gendisk*d,bio*b){
	block_wait_race_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->dispatch=b;
	complete(&test->dispatched);
	return 0;
}

static void block_wait_race_release(gendisk*d){
	block_wait_race_fixture*test=d?d->private:NULL;
	if(!test)return;
	test->releases++;
	complete(&test->released);
}

static const block_device_operations block_wait_race_ops={
	.submit=block_wait_race_submit,
	.release=block_wait_race_release,
};

static void block_wait_race_end_io(bio*b){
	block_wait_race_fixture*test=block_wait_race_active;
	uint64_t deadline;
	(void)b;
	if(!test)return;
	test->endio_calls++;
	deadline=timer_read_milliseconds()+30;
	while(!__atomic_load_n(&test->poisoned,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)task_yield();
	test->saw_poison=__atomic_load_n(&test->poisoned,__ATOMIC_ACQUIRE);
}

static int block_wait_race_waiter(void*data){
	block_wait_race_fixture*test=data;
	test->waiter_result=submit_bio_wait(test->request);
	complete(&test->waiter_done);
	return 0;
}

static int block_wait_race_poison(void*data){
	block_wait_race_fixture*test=data;
	complete(&test->poison_ready);
	while(wait_for_completion(&test->request->done)!=0)task_yield();
	memset(test->request,0xa5,sizeof(*test->request));
	__atomic_store_n(&test->poisoned,true,__ATOMIC_RELEASE);
	complete(&test->done_poisoned);
	return 0;
}

static __attribute__((noinline)) void block_test_wait_release_completion_race(void){
	block_wait_race_fixture*test=zalloc(sizeof(*test));
	file*opened=NULL;
	task*waiter=NULL,*poison=NULL;
	bool waiter_started=false,poison_started=false;
	int waiter_code=0,poison_code=0,r;
	if(!test){
		check(false,"allocate a completion-release race fixture");
		return;
	}
	test->request=zalloc(sizeof(*test->request));
	if(!test->request){
		check(false,"allocate a completion-release race BIO");
		free(test);
		return;
	}
	blk_queue_init(&test->queue);
	completion_init(&test->dispatched,"block-wait-race-dispatched");
	completion_init(&test->poison_ready,"block-wait-race-poison-ready");
	completion_init(&test->done_poisoned,"block-wait-race-done-poisoned");
	completion_init(&test->waiter_done,"block-wait-race-waiter-done");
	completion_init(&test->released,"block-wait-race-released");
	test->disk.dev=makedev(243,208);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_wait_race_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"wait-release-race",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the completion-release race fixture");
		goto out;
	}
	blk_disk_probe_stop(&test->disk);
	if(file_open(NULL,&opened,"/dev/wait-release-race",FILE_READ)||!opened){
		check(false,"open the completion-release race disk");
		goto out;
	}
	test->vec=(bio_vec){.data=test->data,.len=sizeof(test->data)};
	*test->request=(bio){.disk=&test->disk,.op=BIO_READ,
		.vecs=&test->vec,.vec_count=1,.bytes=sizeof(test->data),
		.end_io=block_wait_race_end_io};
	block_wait_race_active=test;
	waiter=task_create_kernel_ex("block-wait-race-waiter",
		block_wait_race_waiter,test,TASK_PRIORITY_DEFAULT,false);
	if(!waiter||task_start(waiter)){
		check(false,"start the completion-release race waiter");
		goto out;
	}
	waiter_started=true;
	while(wait_for_completion(&test->dispatched)!=0)task_yield();
	spinlock_lock(&test->disk.lifetime_lock);
	test->disk.removing=true;
	spinlock_unlock(&test->disk.lifetime_lock);
	poison=task_create_kernel_ex("block-wait-race-poison",
		block_wait_race_poison,test,TASK_PRIORITY_DEFAULT,false);
	if(!poison||task_start(poison)){
		check(false,"start the completion-release BIO poisoner");
		goto out;
	}
	poison_started=true;
	while(wait_for_completion(&test->poison_ready)!=0)task_yield();
	r=del_disk(&test->disk);
	check(r==EBUSY&&test->disk.registered,
		"disk removal waits for the waited BIO and final opener");
	bio_endio(test->dispatch,0);
	test->dispatch=NULL;
	check(!wait_for_completion_timeout(&test->waiter_done,1000),
		"finish the waited BIO after the disk-exit lifetime drop");
	check(!wait_for_completion_timeout(&test->done_poisoned,1000),
		"wake the BIO completion waiter before poisoning it");
	check(test->poisoned&&!test->saw_poison,
		"poison the BIO only after its completion callback ran");
	check(test->endio_calls==1&&test->waiter_result==0,
		"run one completion callback and return the BIO status");
	if(waiter_started){
		check(!task_join(waiter,&waiter_code)&&!waiter_code,
			"join the completion-release race waiter");
		waiter_started=false,waiter=NULL;
	}
	if(poison_started){
		check(!task_join(poison,&poison_code)&&!poison_code,
			"join the completion-release BIO poisoner");
		poison_started=false,poison=NULL;
	}
	file_unref(opened),opened=NULL;
	check(!wait_for_completion_timeout(&test->released,1000)&&
		test->releases==1&&test->disk.registered,
		"final close callback runs after the waiter retires");
	r=del_disk(&test->disk);
	check(!r&&!test->disk.registered,
		"remove the disk after its final close callback returns");
out:
	block_wait_race_active=NULL;
	if(test->dispatch){
		bio_endio(test->dispatch,0);
		test->dispatch=NULL;
	}
	if(opened)file_unref(opened);
	if(waiter_started)task_join(waiter,&waiter_code);
	else if(waiter)task_free(waiter);
	if(poison_started)task_join(poison,&poison_code);
	else if(poison)task_free(poison);
	if(test->disk.registry_registered){
		r=del_disk(&test->disk);
		if(r)log_error("completion-release race fixture removal failed: %d",r);
	}
	free(test->request);
	free(test);
}

typedef struct block_fua_work_fixture{
	gendisk disk;
	request_queue queue;
	work_struct completion;
	spinlock lock;
	bio*dispatch;
	task*completion_task;
	unsigned flushes;
	bool flush_inline;
}block_fua_work_fixture;

static void block_fua_work_fn(work_struct*work){
	block_fua_work_fixture*test=container_of_work(work,
		block_fua_work_fixture,completion);
	bio*dispatch;
	spinlock_lock(&test->lock);
	dispatch=test->dispatch;
	test->dispatch=NULL;
	test->completion_task=task_current();
	spinlock_unlock(&test->lock);
	if(dispatch)bio_endio(dispatch,0);
}

static int block_fua_work_submit(gendisk*d,bio*b){
	block_fua_work_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	test->dispatch=b;
	spinlock_unlock(&test->lock);
	queue_work(system_highpri_wq,&test->completion);
	return 0;
}

static int block_fua_work_flush(gendisk*d){
	block_fua_work_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	test->flushes++;
	if(task_current()==test->completion_task)test->flush_inline=true;
	spinlock_unlock(&test->lock);
	return 0;
}

static const block_device_operations block_fua_work_ops={
	.submit=block_fua_work_submit,
	.flush=block_fua_work_flush,
};

static __attribute__((noinline)) void block_test_fua_work_completion(void){
	block_fua_work_fixture*test=zalloc(sizeof(*test));
	bio_vec vec;
	bio request;
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	int r;
	if(!test){check(false,"allocate the FUA work fixture");return;}
	spinlock_init(&test->lock);
	INIT_WORK(&test->completion,block_fua_work_fn);
	blk_queue_init(&test->queue);
	test->queue.limits.fua_supported=false;
	test->disk.dev=makedev(243,128);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_fua_work_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	test->disk.write_caching=true;
	strlcpy(test->disk.name,"fua-work",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the FUA work fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	vec=(bio_vec){.data=data,.len=sizeof(data)};
	request=(bio){.disk=&test->disk,.sector=0,.op=BIO_WRITE,
		.vecs=&vec,.vec_count=1,.bytes=sizeof(data),
		.opf=REQ_SYNC|REQ_FUA};
	r=submit_bio_wait(&request);
	check(!r&&test->flushes==1&&!test->flush_inline,
		"FUA write completion from work context flushes outside the completion work");
	check(!del_disk(&test->disk),"remove the FUA work fixture");
	flush_work(&test->completion);
	free(test);
}

typedef struct block_plug_order_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	char trace[8];
	unsigned count;
}block_plug_order_fixture;

static void block_plug_order_record(block_plug_order_fixture*test,char event){
	spinlock_lock(&test->lock);
	if(test->count<sizeof(test->trace)-1)test->trace[test->count++]=event;
	spinlock_unlock(&test->lock);
}

static int block_plug_order_submit(gendisk*d,bio*b){
	block_plug_order_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	block_plug_order_record(test,b->op==BIO_WRITE?'W':'X');
	bio_endio(b,0);
	return 0;
}

static int block_plug_order_flush(gendisk*d){
	block_plug_order_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	block_plug_order_record(test,'F');
	return 0;
}

static const block_device_operations block_plug_order_ops={
	.submit=block_plug_order_submit,
	.flush=block_plug_order_flush,
};

static __attribute__((noinline)) void block_test_waited_plug_flush(void){
	block_plug_order_fixture*test=zalloc(sizeof(*test));
	blk_plug plug;
	bio_vec vec;
	bio write;
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	uintn_t flags;
	bool ordered=false;
	int r;
	if(!test){check(false,"allocate the waited plug fixture");return;}
	spinlock_init(&test->lock);
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,136);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_plug_order_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"waited-plug",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the waited plug fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	vec=(bio_vec){.data=data,.len=sizeof(data)};
	write=(bio){.disk=&test->disk,.sector=0,.op=BIO_WRITE,
		.vecs=&vec,.vec_count=1,.bytes=sizeof(data)};
	blk_start_plug(&plug);
	r=submit_bio(&write);
	if(!r)r=blk_flush(&test->disk);
	blk_finish_plug(&plug);
	while(wait_for_completion(&write.done)!=0)task_yield();
	flags=spinlock_lock_irqsave(&test->lock);
	ordered=test->count==2&&test->trace[0]=='W'&&test->trace[1]=='F';
	spinlock_unlock_irqrestore(&test->lock,flags);
	check(!r&&ordered,
		"a waited flush flushes the task plug before enqueueing");
	check(!del_disk(&test->disk),"remove the waited plug fixture");
	free(test);
}

typedef struct block_flush_matrix_fixture{
	gendisk disk;
	request_queue queue;
	unsigned submits,flushes;
}block_flush_matrix_fixture;

static int block_flush_matrix_submit(gendisk*d,bio*b){
	block_flush_matrix_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->submits++;
	bio_endio(b,0);
	return 0;
}

static int block_flush_matrix_flush(gendisk*d){
	block_flush_matrix_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->flushes++;
	return 0;
}

static const block_device_operations block_no_flush_ops={
	.submit=block_flush_matrix_submit,
};

static const block_device_operations block_ok_flush_ops={
	.submit=block_flush_matrix_submit,
	.flush=block_flush_matrix_flush,
};

static __attribute__((noinline)) void block_test_flush_matrix(void){
	block_flush_matrix_fixture*test=zalloc(sizeof(*test));
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	if(!test){check(false,"allocate the flush matrix fixture");return;}
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,144);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_no_flush_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"no-flush",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the no-flush fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	test->disk.write_caching=false;
	check(blk_flush(&test->disk)==0&&test->submits==0,
		"flush without a cache and without ops->flush succeeds");
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_PREFLUSH)==0&&test->submits==1,
		"PREFLUSH without a cache and without ops->flush succeeds");
	test->submits=0;
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_FUA)==0&&test->submits==1,
		"FUA without a cache and without ops->flush succeeds");
	test->disk.write_caching=true;
	test->submits=0;
	check(blk_flush(&test->disk)==ENOTSUP&&test->submits==0,
		"flush with a cache but without ops->flush is unsupported");
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_PREFLUSH)==ENOTSUP&&test->submits==0,
		"PREFLUSH with a cache but without ops->flush is unsupported");
	test->submits=0;
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_FUA)==ENOTSUP&&test->submits==1,
		"FUA write with a cache but without ops->flush reports ENOTSUP");
	test->disk.ops=&block_ok_flush_ops;
	test->submits=test->flushes=0;
	check(blk_flush(&test->disk)==0&&test->flushes==1&&test->submits==0,
		"flush uses the single flush helper when ops->flush exists");
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_PREFLUSH)==0&&test->flushes==2&&test->submits==1,
		"PREFLUSH uses the single flush helper");
	check(blk_write_flags(&test->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_FUA)==0&&test->flushes==3&&test->submits==2,
		"post-write FUA uses the single flush helper");
	check(!del_disk(&test->disk),"remove the flush matrix fixture");
	free(test);
}

typedef struct block_mq_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	char trace[8];
	unsigned count;
	bool hold_reads;
	bio*held;
	completion held_ready;
	completion op_done;
	int op_result;
}block_mq_fixture;

static void block_mq_record(block_mq_fixture*test,char event){
	spinlock_lock(&test->lock);
	if(test->count<sizeof(test->trace)-1)test->trace[test->count++]=event;
	spinlock_unlock(&test->lock);
}

static int block_mq_submit(gendisk*d,bio*b){
	block_mq_fixture*test=d?d->private:NULL;
	char event;
	if(!test)return EINVAL;
	switch(b->op){
		case BIO_READ:event='R';break;
		case BIO_WRITE:event='W';break;
		case BIO_DISCARD:event='D';break;
		case BIO_SECURE_ERASE:event='E';break;
		default:event='?';break;
	}
	block_mq_record(test,event);
	if(b->op==BIO_READ&&test->hold_reads){
		spinlock_lock(&test->lock);
		test->held=b;
		spinlock_unlock(&test->lock);
		complete(&test->held_ready);
		return 0;
	}
	bio_endio(b,0);
	return 0;
}

static int block_mq_flush(gendisk*d){
	block_mq_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	block_mq_record(test,'F');
	return 0;
}

static const block_device_operations block_mq_ops={
	.submit=block_mq_submit,
	.flush=block_mq_flush,
};

static int block_mq_discard_worker(void*data){
	block_mq_fixture*test=data;
	test->op_result=blk_discard(&test->disk,0,BLOCK_SECTOR_SIZE,false);
	complete(&test->op_done);
	return 0;
}

static __attribute__((noinline)) void block_test_mq_deadline_discard(void){
	block_mq_fixture*test=zalloc(sizeof(*test));
	task*worker=NULL;
	int code=0;
	if(!test){check(false,"allocate the mq-deadline discard fixture");return;}
	spinlock_init(&test->lock);
	blk_queue_init(&test->queue);
	test->queue.scheduler=BLK_SCHED_MQ_DEADLINE;
	completion_init(&test->op_done,"mq-discard-done");
	test->disk.dev=makedev(243,160);
	test->disk.capacity=8;
	test->disk.max_discard_sectors=8;
	test->disk.discard_granularity=BLOCK_SECTOR_SIZE;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_mq_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"mq-discard",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the mq-deadline discard fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	worker=task_create_kernel_ex("mq-discard",block_mq_discard_worker,
		test,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the mq-deadline discard worker");
		if(worker)task_free(worker);
		free(test);
		return;
	}
	if(wait_for_completion_timeout(&test->op_done,1000)){
		check(false,"mq-deadline dispatches a waited discard without a barrier");
		return;
	}
	check(!test->op_result&&test->count==1&&test->trace[0]=='D',
		"mq-deadline dispatches a waited discard without a barrier");
	check(!task_join(worker,&code)&&!code,
		"join the mq-deadline discard worker");
	check(!del_disk(&test->disk),"remove the mq-deadline discard fixture");
	free(test);
}

static __attribute__((noinline)) void block_test_mq_deadline_barrier(void){
	block_mq_fixture*test=zalloc(sizeof(*test));
	bio*read=zalloc(sizeof(*read));
	bio*discard=zalloc(sizeof(*discard));
	bio*flush=zalloc(sizeof(*flush));
	bio_vec*vec=zalloc(sizeof(*vec));
	uint8_t*data=zalloc(BLOCK_SECTOR_SIZE);
	bio*held=NULL;
	uintn_t flags;
	bool ok=false,flush_done=false,discard_done=false;
	if(!test||!read||!discard||!flush||!vec||!data){
		check(false,"allocate the mq-deadline barrier fixture");
		goto out;
	}
	spinlock_init(&test->lock);
	blk_queue_init(&test->queue);
	test->queue.scheduler=BLK_SCHED_MQ_DEADLINE;
	test->queue.queue_depth=2;
	test->hold_reads=true;
	completion_init(&test->held_ready,"mq-read-held");
	test->disk.dev=makedev(243,168);
	test->disk.capacity=8;
	test->disk.max_discard_sectors=8;
	test->disk.discard_granularity=BLOCK_SECTOR_SIZE;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_mq_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"mq-barrier",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the mq-deadline barrier fixture");
		goto out;
	}
	blk_disk_probe_stop(&test->disk);
	*vec=(bio_vec){.data=data,.len=BLOCK_SECTOR_SIZE};
	*read=(bio){.disk=&test->disk,.sector=0,.op=BIO_READ,
		.vecs=vec,.vec_count=1,.bytes=BLOCK_SECTOR_SIZE};
	*discard=(bio){.disk=&test->disk,.sector=1,.op=BIO_DISCARD,
		.bytes=BLOCK_SECTOR_SIZE};
	*flush=(bio){.disk=&test->disk,.op=BIO_FLUSH,.opf=REQ_SYNC};
	if(submit_bio(read)||submit_bio(discard)){
		check(false,"queue the mq-deadline read and discard");
		goto out;
	}
	while(wait_for_completion(&test->held_ready)!=0)task_yield();
	task_msleep(20);
	if(submit_bio(flush)){
		check(false,"queue the mq-deadline flush barrier");
		goto out;
	}
	task_msleep(10);
	flags=spinlock_lock_irqsave(&test->lock);
	held=test->held,test->held=NULL;
	spinlock_unlock_irqrestore(&test->lock,flags);
	if(held)bio_endio(held,0);
	flush_done=!wait_for_completion_timeout(&flush->done,1000);
	discard_done=!wait_for_completion_timeout(&discard->done,500);
	flags=spinlock_lock_irqsave(&test->lock);
	ok=test->count==3&&test->trace[0]=='R'&&test->trace[1]=='D'&&
		test->trace[2]=='F'&&flush_done&&discard_done;
	spinlock_unlock_irqrestore(&test->lock,flags);
	check(ok,"mq-deadline dispatches the oldest non-RW request before a barrier");
out:
	if(ok){
		check(!del_disk(&test->disk),"remove the mq-deadline barrier fixture");
		free(data);free(vec);free(flush);free(discard);free(read);free(test);
	}
}

typedef struct block_release_io_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	bio io;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	bio*dispatch;
	completion dispatched,waiter_done,released;
	unsigned releases;
	int io_result;
}block_release_io_fixture;

static int block_release_io_submit(gendisk*d,bio*b){
	block_release_io_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	test->dispatch=b;
	spinlock_unlock(&test->lock);
	complete(&test->dispatched);
	return 0;
}

static void block_release_io_release(gendisk*d){
	block_release_io_fixture*test=d?d->private:NULL;
	if(!test)return;
	test->releases++;
	complete(&test->released);
}

static const block_device_operations block_release_io_ops={
	.submit=block_release_io_submit,
	.release=block_release_io_release,
};

static int block_release_io_worker(void*data){
	block_release_io_fixture*test=data;
	test->io_result=submit_bio_wait(&test->io);
	complete(&test->waiter_done);
	return 0;
}

static __attribute__((noinline)) void block_test_release_with_inflight_io(void){
	block_release_io_fixture*test=zalloc(sizeof(*test));
	file*opened=NULL;
	task*worker=NULL;
	bio*dispatch=NULL;
	int code=0;
	if(!test){check(false,"allocate the release in-flight fixture");return;}
	spinlock_init(&test->lock);
	completion_init(&test->dispatched,"release-io-dispatched");
	completion_init(&test->waiter_done,"release-io-waiter");
	completion_init(&test->released,"release-io-released");
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,176);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_release_io_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"release-inflight",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the release in-flight fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	if(file_open(NULL,&opened,"/dev/release-inflight",FILE_READ)||!opened){
		check(false,"open the release in-flight fixture");
		(void)del_disk(&test->disk);
		free(test);
		return;
	}
	test->vec=(bio_vec){.data=test->data,.len=sizeof(test->data)};
	test->io=(bio){.disk=&test->disk,.op=BIO_READ,
		.vecs=&test->vec,.vec_count=1,.bytes=sizeof(test->data)};
	worker=task_create_kernel_ex("release-inflight-io",block_release_io_worker,
		test,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the release in-flight waiter");
		if(worker)task_free(worker);
		file_unref(opened);
		(void)del_disk(&test->disk);
		free(test);
		return;
	}
	while(wait_for_completion(&test->dispatched)!=0)task_yield();
	spinlock_lock(&test->disk.lifetime_lock);
	test->disk.removing=true;
	spinlock_unlock(&test->disk.lifetime_lock);
	file_unref(opened),opened=NULL;
	check(!wait_for_completion_timeout(&test->released,1000)&&
		test->releases==1&&test->disk.registered,
		"last close callback leaves active I/O pinned");
	spinlock_lock(&test->lock);
	dispatch=test->dispatch;
	test->dispatch=NULL;
	spinlock_unlock(&test->lock);
	if(dispatch)bio_endio(dispatch,0);
	check(!wait_for_completion_timeout(&test->waiter_done,1000),
		"the release test BIO drains after the final close");
	if(worker){
		(void)task_join(worker,&code);
		worker=NULL;
	}
	if(test->disk.registry_registered){
		int r=del_disk(&test->disk);
		check(!r&&!test->disk.registered,
			"remove the release fixture after its BIO drains");
		if(r)return;
	}
	free(test);
}

typedef struct block_sw_uaf_fixture{
	unsigned endio_calls;
	completion done;
}block_sw_uaf_fixture;

static void block_sw_uaf_end_io(bio*b){
	block_sw_uaf_fixture*fixture=b?b->private:NULL;
	if(!fixture)return;
	fixture->endio_calls++;
	b->disk=NULL;
	complete(&fixture->done);
}

static __attribute__((noinline)) void
block_test_software_completion_order(void){
	gendisk*disk=NULL;
	uint8_t key_bytes[BLK_CRYPTO_MAX_RAW_KEY_SIZE];
	uint8_t*plain=zalloc(4096);
	blk_crypto_key key;
	bio_crypt_ctx context;
	bio_vec vec;
	bio*request=zalloc(sizeof(*request));
	block_sw_uaf_fixture fixture={0};
	unsigned in_flight=0;
	int r=-1;
	if(!plain||!request){
		check(false,"allocate the software completion fixture");
		free(plain),free(request);
		return;
	}
	for(unsigned i=0;i<sizeof(key_bytes);i++)key_bytes[i]=(uint8_t)(i*7U+3U);
	for(unsigned i=0;i<4096;i++)plain[i]=(uint8_t)(i*13U+5U);
	if(ramdisk_create("sw-order",makedev(241,104),8192U,&disk)){
		check(false,"create the software completion RAM disk");
		free(plain),free(request);
		return;
	}
	blk_disk_probe_stop(disk);
	completion_init(&fixture.done,"sw-order-done");
	r=blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),
		BLK_CRYPTO_KEY_TYPE_RAW,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096);
	check(!r,"initialize the software completion raw AES-XTS key");
	if(!r){
		context=(bio_crypt_ctx){.bc_key=&key,.software=true};
		context.bc_dun[0]=7;
		vec=(bio_vec){.data=plain,.len=4096};
		*request=(bio){.disk=disk,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
			.bytes=4096,.crypt_ctx=&context,
			.end_io=block_sw_uaf_end_io,.private=&fixture};
		r=submit_bio(request);
		check(r==0&&!wait_for_completion_timeout(&fixture.done,1000)&&
			fixture.endio_calls==1,
			"software BIO completes through submit_bio");
		spinlock_lock(&disk->lifetime_lock);
		in_flight=disk->in_flight;
		spinlock_unlock(&disk->lifetime_lock);
		check(in_flight==0,
			"software BIO drops its disk reference before end_io can reuse it");
		if(in_flight)blk_disk_exit_io(disk);
		explicit_bzero(&key,sizeof(key));
	}
	check(!del_disk(disk),"remove the software completion fixture");
	free(plain);free(request);
}

typedef struct block_inline_fixture{
	gendisk disk;
	request_queue queue;
	int submit_status;
	unsigned submits;
	bool tail_present;
	int last_status;
	unsigned endios;
}block_inline_fixture;

static void block_inline_end_io(bio*b){
	block_inline_fixture*test=b?b->private:NULL;
	if(!test)return;
	spinlock_lock(&test->queue.lock);
	test->tail_present=test->queue.completed_tail!=NULL;
	spinlock_unlock(&test->queue.lock);
	test->last_status=b->status;
	test->endios++;
}

static int block_inline_submit(gendisk*d,bio*b){
	block_inline_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	test->submits++;
	bio_endio(b,test->submit_status);
	return 0;
}

static const block_device_operations block_inline_ops={
	.submit=block_inline_submit,
};

static __attribute__((noinline)) void block_test_inline_sched_off(void){
	block_inline_fixture*test=zalloc(sizeof(*test));
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	bio_vec vec={.data=data,.len=sizeof(data)};
	bio request;
	int r;
	if(!test){
		check(false,"allocate the scheduler-off inline fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,240);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_inline_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"inline-sched-off",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the scheduler-off inline fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	blk_test_set_sched_off(true);
	for(unsigned i=0;i<2;i++){
		test->submit_status=i?EIO:0;
		test->last_status=0;
		test->endios=0;
		test->tail_present=false;
		request=(bio){.disk=&test->disk,.sector=0,.op=BIO_READ,
			.vecs=&vec,.vec_count=1,.bytes=sizeof(data),
			.end_io=block_inline_end_io,.private=test};
		r=submit_bio_wait(&request);
		check(r==test->submit_status&&test->endios==1&&
			test->last_status==test->submit_status&&!test->tail_present,
			i?"scheduler-off inline error completes once":
				"scheduler-off inline success completes once");
	}
	blk_test_set_sched_off(false);
	request=(bio){.disk=&test->disk,.sector=0,.op=BIO_READ,
		.vecs=&vec,.vec_count=1,.bytes=sizeof(data)};
	test->queue.limits.virt_boundary=4096;
	check(submit_bio_wait(&request)==ENOTSUP,
		"reject unsupported virt_boundary queue limit");
	test->queue.limits.virt_boundary=0;
	test->queue.limits.dma_alignment=512;
	check(submit_bio_wait(&request)==ENOTSUP,
		"reject unsupported dma_alignment queue limit");
	test->queue.limits.dma_alignment=0;
	test->submit_status=0;
	check(!submit_bio_wait(&request),
		"inline fixture works with scheduling restored");
	check(!del_disk(&test->disk),"remove the scheduler-off inline fixture");
	free(test);
}

typedef struct block_release_hold_fixture{
	gendisk disk;
	request_queue queue;
	completion removed;
	int remove_result;
	unsigned releases;
}block_release_hold_fixture;

static completion block_release_hold_entered;
static completion block_release_hold_go;

static int block_release_hold_close(void*data){
	file*opened=data;
	if(opened)file_unref(opened);
	return 0;
}

static void block_release_hold_release(gendisk*d){
	block_release_hold_fixture*test=d?d->private:NULL;
	if(!test)return;
	test->releases++;
	complete(&block_release_hold_entered);
	while(wait_for_completion(&block_release_hold_go)!=0)task_yield();
}

static int block_release_hold_submit(gendisk*d,bio*b){
	(void)d;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_release_hold_ops={
	.submit=block_release_hold_submit,
	.release=block_release_hold_release,
};

static int block_release_hold_remove(void*data){
	block_release_hold_fixture*test=data;
	test->remove_result=del_disk(&test->disk);
	complete(&test->removed);
	return 0;
}

static __attribute__((noinline)) void block_test_release_hold_race(void){
	block_release_hold_fixture*test=zalloc(sizeof(*test));
	file*opened=NULL;
	task*closer=NULL,*remover=NULL;
	int close_code=0,remove_code=0,r;
	if(!test){
		check(false,"allocate the release-hold fixture");
		return;
	}
	completion_init(&test->removed,"release-hold-removed");
	completion_init(&block_release_hold_entered,"release-hold-entered");
	completion_init(&block_release_hold_go,"release-hold-go");
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(243,241);
	test->disk.capacity=8;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_release_hold_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"release-hold",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the release-hold fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	if(file_open(NULL,&opened,"/dev/release-hold",FILE_READ)||!opened){
		check(false,"open the release-hold fixture");
		goto out;
	}
	closer=task_create_kernel_ex("release-hold-close",block_release_hold_close,
		opened,TASK_PRIORITY_DEFAULT,false);
	if(!closer||task_start(closer)){
		check(false,"start the release-hold close task");
		if(closer)task_free(closer),closer=NULL;
		goto out;
	}
	opened=NULL;
	check(!wait_for_completion_timeout(&block_release_hold_entered,1000),
		"last close enters the driver release callback");
	remover=task_create_kernel_ex("release-hold-remove",
		block_release_hold_remove,test,TASK_PRIORITY_DEFAULT,false);
	if(remover&&!task_start(remover)){
		check(wait_for_completion_timeout(&test->removed,50)==0&&
			test->remove_result==EBUSY,
			"removal stays busy while the release callback holds the opener");
	}else{
		check(false,"start the release-hold removal task");
		if(remover)task_free(remover),remover=NULL;
	}
	complete_all(&block_release_hold_go);
	if(closer){
		check(!task_join(closer,&close_code)&&!close_code,
			"complete the final close after releasing its callback");
		closer=NULL;
	}
	check(test->releases==1,
		"the last opener invokes the driver release callback once");
	if(remover){
		check(!task_join(remover,&remove_code)&&!remove_code&&
			test->remove_result==EBUSY,
			"busy removal returns cleanly while close is in progress");
		remover=NULL;
	}
	r=del_disk(&test->disk);
	check(!r&&!test->disk.registered,
		"remove the disk after the final close callback returns");
out:
	complete_all(&block_release_hold_go);
	if(opened)file_unref(opened);
	if(closer)(void)task_join(closer,&close_code);
	if(remover)(void)task_join(remover,&remove_code);
	if(test->disk.registry_registered){
		r=del_disk(&test->disk);
		if(r){
			log_error("release-hold fixture removal failed: %d",r);
			return;
		}
	}
	free(test);
}

typedef struct block_nested_pin_fixture block_nested_pin_fixture;

typedef struct block_nested_pin_io{
	block_nested_pin_fixture*fixture;
	bio request;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	int result;
	completion done;
}block_nested_pin_io;

struct block_nested_pin_fixture{
	gendisk upper,lower;
	request_queue upper_queue,lower_queue;
	spinlock lock;
	bio*lower_dispatch;
	unsigned lower_submits;
	completion paused,proceed,lower_done;
};

static block_nested_pin_fixture*block_nested_pin_active;

static void block_nested_pin_child_end_io(bio*b){
	block_nested_pin_fixture*test=b?b->private:NULL;
	if(test)complete(&test->lower_done);
}

static void block_nested_pin_hook(void){
	block_nested_pin_fixture*test=block_nested_pin_active;
	if(!test)return;
	complete(&test->paused);
	while(wait_for_completion(&test->proceed)!=0)task_yield();
}

static int block_nested_pin_upper_submit(gendisk*d,bio*b){
	block_nested_pin_fixture*test=d?d->private:NULL;
	bio child;
	int r;
	if(!test||!b)return EINVAL;
	child=(bio){.disk=&test->lower,.sector=b->sector,.op=b->op,
		.opf=b->opf,.vecs=b->vecs,.vec_count=b->vec_count,.bytes=b->bytes,
		.end_io=block_nested_pin_child_end_io,.private=test};
	r=submit_bio_wait(&child);
	bio_endio(b,r);
	return 0;
}

static int block_nested_pin_lower_submit(gendisk*d,bio*b){
	block_nested_pin_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	test->lower_dispatch=b;
	test->lower_submits++;
	spinlock_unlock(&test->lock);
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_nested_pin_upper_ops={
	.submit=block_nested_pin_upper_submit,
};

static const block_device_operations block_nested_pin_lower_ops={
	.submit=block_nested_pin_lower_submit,
};

static int block_nested_pin_worker(void*data){
	block_nested_pin_io*io=data;
	io->result=submit_bio_wait(&io->request);
	complete(&io->done);
	return 0;
}

static __attribute__((noinline)) void block_test_nested_wait_pin(void){
	block_nested_pin_fixture*test=zalloc(sizeof(*test));
	block_nested_pin_io*io=zalloc(sizeof(*io));
	task*worker=NULL;
	int code=0,r;
	if(!test||!io){
		check(false,"allocate the nested wait pin fixture");
		free(io),free(test);
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->paused,"nested-pin-paused");
	completion_init(&test->proceed,"nested-pin-proceed");
	completion_init(&test->lower_done,"nested-pin-lower-done");
	blk_queue_init(&test->lower_queue);
	test->lower_queue.queue_depth=4;
	test->lower.dev=makedev(243,227);
	test->lower.capacity=8;
	test->lower.queue=&test->lower_queue;
	test->lower.ops=&block_nested_pin_lower_ops;
	test->lower.private=test;
	test->lower.no_partition_scan=true;
	strlcpy(test->lower.name,"nested-pin-lower",sizeof(test->lower.name));
	if(add_disk(&test->lower)){
		check(false,"publish the nested wait pin lower disk");
		goto out;
	}
	blk_disk_probe_stop(&test->lower);
	blk_queue_init(&test->upper_queue);
	test->upper.dev=makedev(243,228);
	test->upper.capacity=8;
	test->upper.queue=&test->upper_queue;
	test->upper.ops=&block_nested_pin_upper_ops;
	test->upper.private=test;
	test->upper.no_partition_scan=true;
	strlcpy(test->upper.name,"nested-pin-upper",sizeof(test->upper.name));
	if(add_disk(&test->upper)){
		check(false,"publish the nested wait pin upper disk");
		goto out;
	}
	blk_disk_probe_stop(&test->upper);
	io->fixture=test;
	io->vec=(bio_vec){.data=io->data,.len=sizeof(io->data)};
	io->request=(bio){.disk=&test->upper,.op=BIO_READ,
		.vecs=&io->vec,.vec_count=1,.bytes=sizeof(io->data)};
	completion_init(&io->done,"nested-pin-done");
	block_nested_pin_active=test;
	blk_test_set_nested_wait_hook(block_nested_pin_hook);
	worker=task_create_kernel_ex("nested-pin-waiter",block_nested_pin_worker,
		io,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the nested wait pin worker");
		if(worker)task_free(worker),worker=NULL;
		goto out;
	}
	check(!wait_for_completion_timeout(&test->paused,1000),
		"nested waiter reaches the direct dispatch hook");
	check(!wait_for_completion_timeout(&test->lower_done,1000),
		"the lower request completes before the paused direct dispatch");
	r=del_disk(&test->lower);
	check(r==EBUSY,
		"nested waiter pins the lower disk queue across direct dispatch");
	complete_all(&test->proceed);
	check(!task_join(worker,&code)&&!code&&!io->result,
		"the nested waiter completes after the paused dispatch");
	worker=NULL;
	if(r==EBUSY)
		check(!del_disk(&test->lower),"remove the lower disk after the pin drops");
	if(test->upper.registered)
		check(!del_disk(&test->upper),"remove the nested pin upper disk");
out:
	if(worker){
		complete_all(&test->proceed);
		(void)task_join(worker,&code);
	}
	blk_test_set_nested_wait_hook(NULL);
	block_nested_pin_active=NULL;
	if(test->upper.registry_registered)(void)del_disk(&test->upper);
	if(test->lower.registry_registered)(void)del_disk(&test->lower);
	free(io);
	free(test);
}

#define BLOCK_POOL_UPPERS 8U

typedef struct block_pool_fixture block_pool_fixture;

typedef struct block_pool_end{
	block_pool_fixture*fixture;
	unsigned index;
}block_pool_end;

struct block_pool_fixture{
	gendisk upper[BLOCK_POOL_UPPERS],lower[BLOCK_POOL_UPPERS];
	request_queue upper_queue[BLOCK_POOL_UPPERS];
	request_queue lower_queue[BLOCK_POOL_UPPERS];
	block_pool_end upper_ctx[BLOCK_POOL_UPPERS];
	block_pool_end lower_ctx[BLOCK_POOL_UPPERS];
	spinlock lock;
	bio*lower_dispatch[BLOCK_POOL_UPPERS];
	unsigned lower_submits,lower_flushes,upper_done;
	bio upper_bio[BLOCK_POOL_UPPERS];
	bio_vec upper_vec[BLOCK_POOL_UPPERS];
	uint8_t upper_data[BLOCK_POOL_UPPERS][BLOCK_SECTOR_SIZE];
	completion upper_signal;
	completion last_entered,last_release;
	gendisk*paused_disk;
	bool pause_last,last_paused;
};

static void block_pool_upper_end_io(bio*b){
	block_pool_fixture*test=b?b->private:NULL;
	if(!test)return;
	if(__atomic_add_fetch(&test->upper_done,1U,__ATOMIC_ACQ_REL)==
		BLOCK_POOL_UPPERS)complete(&test->upper_signal);
}

static void block_pool_finish_bio_hook(bio*b,void*context){
	if(!b||b->end_io!=block_pool_upper_end_io)return;
	block_pool_fixture*test=context;
	if(!test||b->private!=test||!test->pause_last||
		__atomic_load_n(&test->upper_done,__ATOMIC_ACQUIRE)!=
		BLOCK_POOL_UPPERS)return;
	if(__atomic_exchange_n(&test->last_paused,true,__ATOMIC_ACQ_REL))return;
	test->paused_disk=b->disk;
	complete(&test->last_entered);
	while(wait_for_completion_uninterruptible(&test->last_release)!=0)
		task_yield();
}

static int block_pool_upper_submit(gendisk*d,bio*b){
	block_pool_end*end=d?d->private:NULL;
	block_pool_fixture*test=end?end->fixture:NULL;
	bio child;
	int r;
	if(!test||!b)return EINVAL;
	child=(bio){.disk=&test->lower[end->index],.sector=b->sector,
		.op=BIO_WRITE,
		.opf=REQ_SYNC|REQ_FUA,.vecs=b->vecs,.vec_count=b->vec_count,
		.bytes=b->bytes};
	r=submit_bio_wait(&child);
	bio_endio(b,r);
	return 0;
}

static int block_pool_lower_submit(gendisk*d,bio*b){
	block_pool_end*end=d?d->private:NULL;
	block_pool_fixture*test=end?end->fixture:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	if(test->lower_submits<BLOCK_POOL_UPPERS)
		test->lower_dispatch[test->lower_submits]=b;
	test->lower_submits++;
	spinlock_unlock(&test->lock);
	return 0;
}

static int block_pool_lower_flush(gendisk*d){
	block_pool_end*end=d?d->private:NULL;
	block_pool_fixture*test=end?end->fixture:NULL;
	if(!test)return EINVAL;
	__atomic_add_fetch(&test->lower_flushes,1U,__ATOMIC_RELAXED);
	return 0;
}

static const block_device_operations block_pool_upper_ops={
	.submit=block_pool_upper_submit,
};

static const block_device_operations block_pool_lower_ops={
	.submit=block_pool_lower_submit,
	.flush=block_pool_lower_flush,
};

static __attribute__((noinline)) void block_test_pool_progress(void){
	block_pool_fixture*test=zalloc(sizeof(*test));
	bio*held[BLOCK_POOL_UPPERS]={0};
	uint64_t deadline;
	bool received=false,completed=false,any_disk=false;
	bool paused=false,final_done=true,removed=true;
	int r;
	if(!test){
		check(false,"allocate the dispatch pool fixture");
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->upper_signal,"block-pool-upper-done");
	completion_init(&test->last_entered,"block-pool-last-entered");
	completion_init(&test->last_release,"block-pool-last-release");
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++){
		blk_queue_init(&test->lower_queue[i]);
		test->lower_queue[i].queue_depth=1;
		test->lower_queue[i].limits.fua_supported=false;
		test->lower_ctx[i]=(block_pool_end){.fixture=test,.index=i};
		test->lower[i].dev=makedev(243,232+i);
		test->lower[i].capacity=64;
		test->lower[i].queue=&test->lower_queue[i];
		test->lower[i].ops=&block_pool_lower_ops;
		test->lower[i].private=&test->lower_ctx[i];
		test->lower[i].no_partition_scan=true;
		test->lower[i].write_caching=true;
		snprintf(test->lower[i].name,sizeof(test->lower[i].name),
			"pool-lower-%u",i);
		if(add_disk(&test->lower[i])){
			check(false,"publish a dispatch pool lower disk");
			goto out;
		}
		any_disk=true;
		blk_disk_probe_stop(&test->lower[i]);
		blk_queue_init(&test->upper_queue[i]);
		test->upper_ctx[i]=(block_pool_end){.fixture=test,.index=i};
		test->upper[i].dev=makedev(243,248+i);
		test->upper[i].capacity=64;
		test->upper[i].queue=&test->upper_queue[i];
		test->upper[i].ops=&block_pool_upper_ops;
		test->upper[i].private=&test->upper_ctx[i];
		test->upper[i].no_partition_scan=true;
		snprintf(test->upper[i].name,sizeof(test->upper[i].name),
			"pool-upper-%u",i);
		if(add_disk(&test->upper[i])){
			check(false,"publish a dispatch pool upper disk");
			goto out;
		}
		blk_disk_probe_stop(&test->upper[i]);
	}
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++){
		test->upper_vec[i]=(bio_vec){
			.data=test->upper_data[i],.len=sizeof(test->upper_data[i])
		};
		test->upper_bio[i]=(bio){.disk=&test->upper[i],.sector=i,.op=BIO_READ,
			.vecs=&test->upper_vec[i],.vec_count=1,
			.bytes=sizeof(test->upper_data[i]),
			.end_io=block_pool_upper_end_io,.private=test};
		if(submit_bio(&test->upper_bio[i])){
			check(false,"submit a dispatch pool upper request");
			goto out;
		}
	}
	deadline=timer_read_milliseconds()+1000;
	while(test->lower_submits<BLOCK_POOL_UPPERS&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	received=test->lower_submits==BLOCK_POOL_UPPERS;
	check(received,"eight nested upper waiters reach the lower queue");
	if(!received)goto out;
	spinlock_lock(&test->lock);
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++)held[i]=test->lower_dispatch[i];
	spinlock_unlock(&test->lock);
	task_msleep(20);
	test->pause_last=true;
	blk_test_set_finish_bio_hook(block_pool_finish_bio_hook,test);
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++)
		if(held[i])bio_endio(held[i],0);
	completed=!wait_for_completion_timeout(&test->upper_signal,1000);
	check(completed&&test->upper_done==BLOCK_POOL_UPPERS&&
		test->lower_flushes==BLOCK_POOL_UPPERS,
		"eight nested waits complete with lower post-FUA progress");
	if(!completed)return;
	paused=!wait_for_completion_timeout(&test->last_entered,1000);
	if(paused){
		r=del_disk_no_notify(test->paused_disk);
		check(r==EBUSY,
			"saturation fixture keeps the last disk pinned through end_io");
		blk_disk_probe_stop(test->paused_disk);
		complete(&test->last_release);
	}
	blk_test_set_finish_bio_hook(NULL,NULL);
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++){
		if(wait_for_completion_timeout(&test->upper_bio[i].done,1000)!=0||
			test->upper_bio[i].status!=0)
			final_done=false;
	}
	check(paused&&final_done,
		"saturation fixture waits for every final BIO completion");
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++)
		if(del_disk(&test->upper[i])!=0)removed=false;
	for(unsigned i=0;i<BLOCK_POOL_UPPERS;i++)
		if(del_disk(&test->lower[i])!=0)removed=false;
	check(removed,"saturation fixture removes every disk before freeing storage");
	check(removed&&final_done&&paused,
		"saturation teardown never frees with a live BIO or failed removal");
out:
	if(any_disk&&(!completed||!final_done||!removed))return;
	free(test);
}

typedef struct block_pool_scope_fixture{
	gendisk disk;
	request_queue queue;
	bio request;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	completion done;
}block_pool_scope_fixture;

static int block_pool_scope_submit(gendisk*d,bio*b){
	(void)d;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_pool_scope_ops={
	.submit=block_pool_scope_submit,
};

static int block_pool_scope_worker(void*data){
	block_pool_scope_fixture*other=data;
	(void)submit_bio_wait(&other->request);
	complete(&other->done);
	return 0;
}

static __attribute__((noinline)) void block_test_pool_hook_scope(void){
	block_pool_fixture*test=zalloc(sizeof(*test));
	block_pool_scope_fixture*other=zalloc(sizeof(*other));
	task*worker=NULL;
	bool paused=false,completed=false,joined=false,removed=true;
	bool any_disk=false;
	int code=0;
	if(!test||!other){
		check(false,"allocate the saturation hook scope fixture");
		free(test),free(other);
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->last_entered,"block-scope-entered");
	completion_init(&test->last_release,"block-scope-release");
	completion_init(&other->done,"block-scope-done");
	test->pause_last=true;
	test->upper_done=BLOCK_POOL_UPPERS;
	blk_queue_init(&other->queue);
	other->disk.dev=makedev(244,81);
	other->disk.capacity=16;
	other->disk.queue=&other->queue;
	other->disk.ops=&block_pool_scope_ops;
	other->disk.private=other;
	other->disk.no_partition_scan=true;
	strlcpy(other->disk.name,"scope-other",sizeof(other->disk.name));
	if(add_disk(&other->disk)){
		check(false,"publish the unrelated completion fixture");
		free(test),free(other);
		return;
	}
	any_disk=true;
	blk_disk_probe_stop(&other->disk);
	other->vec=(bio_vec){.data=other->data,.len=sizeof(other->data)};
	other->request=(bio){.disk=&other->disk,.op=BIO_READ,
		.vecs=&other->vec,.vec_count=1,.bytes=sizeof(other->data)};
	blk_test_set_finish_bio_hook(block_pool_finish_bio_hook,test);
	worker=task_create_kernel_ex("block-scope-complete",block_pool_scope_worker,
		other,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start the unrelated completion task");
		if(worker)task_free(worker);
		worker=NULL;
		goto out;
	}
	paused=!wait_for_completion_timeout(&test->last_entered,50);
	if(paused)complete(&test->last_release);
	completed=!wait_for_completion_timeout(&other->done,1000);
	joined=task_join(worker,&code)==0&&!code;
	worker=NULL;
	check(!paused&&completed&&joined,
		"saturation pause ignores unrelated BIO completions");
out:
	blk_test_set_finish_bio_hook(NULL,NULL);
	complete(&test->last_release);
	if(worker){
		complete(&test->last_release);
		if(wait_for_completion_timeout(&other->done,1000)==0)
			(void)task_join(worker,&code);
		else task_free(worker);
	}
	if(any_disk&&del_disk(&other->disk)!=0)removed=false;
	if(removed){
		free(other);
		if(!any_disk||(!paused&&completed&&joined))free(test);
	}
}

#define BLOCK_PLUG_BOUND_COUNT 33U

typedef struct block_plug_bound_fixture{
	gendisk disk;
	request_queue queue;
	bio bios[BLOCK_PLUG_BOUND_COUNT];
	bio_vec vecs[BLOCK_PLUG_BOUND_COUNT];
	uint8_t data[BLOCK_PLUG_BOUND_COUNT][BLOCK_SECTOR_SIZE];
	completion done;
	unsigned submits,completions;
}block_plug_bound_fixture;

static void block_plug_bound_end_io(bio*b){
	block_plug_bound_fixture*test=b?b->private:NULL;
	if(!test)return;
	if(__atomic_add_fetch(&test->completions,1U,__ATOMIC_ACQ_REL)==
		BLOCK_PLUG_BOUND_COUNT)complete(&test->done);
}

static int block_plug_bound_submit(gendisk*d,bio*b){
	block_plug_bound_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	__atomic_add_fetch(&test->submits,1U,__ATOMIC_RELAXED);
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_plug_bound_ops={
	.submit=block_plug_bound_submit,
};

static __attribute__((noinline)) void block_test_plug_bound(void){
	block_plug_bound_fixture*test=zalloc(sizeof(*test));
	blk_plug plug;
	uint64_t deadline;
	bool plugged=true,removed=false,final_done=true;
	if(!test){
		check(false,"allocate the plug bound fixture");
		return;
	}
	blk_queue_init(&test->queue);
	completion_init(&test->done,"block-plug-bound-done");
	test->disk.dev=makedev(243,242);
	test->disk.capacity=BLOCK_PLUG_BOUND_COUNT*2U;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_plug_bound_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"plug-bound",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the plug bound fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	blk_start_plug(&plug);
	for(unsigned i=0;i<BLOCK_PLUG_BOUND_COUNT;i++){
		test->vecs[i]=(bio_vec){.data=test->data[i],.len=BLOCK_SECTOR_SIZE};
		test->bios[i]=(bio){.disk=&test->disk,.sector=i*2U,.op=BIO_WRITE,
			.vecs=&test->vecs[i],.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
			.opf=REQ_NOMERGE,
			.end_io=block_plug_bound_end_io,.private=test};
	}
	for(unsigned i=0;i<32;i++)
		if(submit_bio(&test->bios[i]))plugged=false;
	check(plugged,"plug a bounded set of requests");
	check(test->submits==0,"the plug holds the first 32 requests");
	check(!submit_bio(&test->bios[32]),
		"submitting past the plug bound succeeds");
	deadline=timer_read_milliseconds()+1000;
	while(test->submits<BLOCK_PLUG_BOUND_COUNT&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	check(test->submits==BLOCK_PLUG_BOUND_COUNT,
		"the plug flushes at its request bound");
	blk_finish_plug(&plug);
	check(!wait_for_completion_timeout(&test->done,1000)&&
		test->completions==BLOCK_PLUG_BOUND_COUNT,
		"all bounded plug requests complete");
	for(unsigned i=0;i<BLOCK_PLUG_BOUND_COUNT;i++)
		if(wait_for_completion_timeout(&test->bios[i].done,1000)!=0)
			final_done=false;
	check(final_done,"bounded plug requests reach final completion");
	if(!del_disk(&test->disk))removed=true;
	check(removed,"remove the plug bound fixture");
	if(removed&&final_done)free(test);
}

#define BLOCK_NESTED_PLUG_MAX 64U

typedef struct block_nested_plug_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	uint8_t ops[BLOCK_NESTED_PLUG_MAX];
	unsigned opfs[BLOCK_NESTED_PLUG_MAX];
	sector_t sectors[BLOCK_NESTED_PLUG_MAX];
	unsigned events,submits,flushes;
	bio bios[BLOCK_NESTED_PLUG_MAX];
	bio_vec vecs[BLOCK_NESTED_PLUG_MAX];
	uint8_t data[BLOCK_NESTED_PLUG_MAX][BLOCK_SECTOR_SIZE];
}block_nested_plug_fixture;

static void block_nested_plug_event(
	block_nested_plug_fixture*test,bio_op op,unsigned opf,sector_t sector
){
	spinlock_lock(&test->lock);
	if(test->events<BLOCK_NESTED_PLUG_MAX){
		test->ops[test->events]=(uint8_t)op;
		test->opfs[test->events]=opf;
		test->sectors[test->events]=sector;
		test->events++;
	}
	spinlock_unlock(&test->lock);
}

static int block_nested_plug_submit(gendisk*d,bio*b){
	block_nested_plug_fixture*test=d?d->private:NULL;
	if(!test||!b)return EINVAL;
	block_nested_plug_event(test,b->op,b->opf,b->sector);
	__atomic_add_fetch(&test->submits,1U,__ATOMIC_RELAXED);
	bio_endio(b,0);
	return 0;
}

static int block_nested_plug_flush(gendisk*d){
	block_nested_plug_fixture*test=d?d->private:NULL;
	if(!test)return EINVAL;
	block_nested_plug_event(test,BIO_FLUSH,0,UINT64_MAX);
	__atomic_add_fetch(&test->flushes,1U,__ATOMIC_RELAXED);
	return 0;
}

static const block_device_operations block_nested_plug_ops={
	.submit=block_nested_plug_submit,
	.flush=block_nested_plug_flush,
};

static void block_nested_plug_bio(
	block_nested_plug_fixture*test,unsigned index,sector_t sector,unsigned opf
){
	test->vecs[index]=(bio_vec){
		.data=test->data[index],.len=BLOCK_SECTOR_SIZE
	};
	test->bios[index]=(bio){.disk=&test->disk,.sector=sector,.op=BIO_WRITE,
		.vecs=&test->vecs[index],.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
		.opf=opf};
}

static void block_nested_plug_flush_bio(
	block_nested_plug_fixture*test,unsigned index
){
	test->bios[index]=(bio){.disk=&test->disk,.op=BIO_FLUSH};
}

static bool block_nested_plug_wait(
	block_nested_plug_fixture*test,unsigned count
){
	for(unsigned i=0;i<count;i++)
		if(wait_for_completion_timeout(&test->bios[i].done,2000)!=0)
			return false;
	return true;
}

static __attribute__((noinline)) void block_test_plug_order(void){
	block_nested_plug_fixture*test=zalloc(sizeof(*test));
	blk_plug root,mid,leaf;
	bool final1=false,order1=false,final2=false,order2=false,removed=false;
	unsigned n,events;
	if(!test){
		check(false,"allocate the plug order fixture");
		return;
	}
	spinlock_init(&test->lock);
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(244,10);
	test->disk.capacity=128;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_nested_plug_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"plug-order",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the plug order fixture");
		free(test);
		return;
	}
	blk_disk_probe_stop(&test->disk);
	n=0;
	block_nested_plug_bio(test,n++,0,REQ_NOMERGE);
	block_nested_plug_flush_bio(test,n++);
	blk_start_plug(&root);
	if(submit_bio(&test->bios[0])||submit_bio(&test->bios[1]))
		check(false,"submit the outer barrier plug requests");
	blk_start_plug(&mid);
	for(unsigned i=0;i<33;i++){
		block_nested_plug_bio(test,n,i+2U,REQ_NOMERGE);
		if(submit_bio(&test->bios[n]))check(false,"submit a bounded inner plug write");
		n++;
	}
	blk_finish_plug(&mid);
	blk_finish_plug(&root);
	final1=block_nested_plug_wait(test,n);
	spinlock_lock(&test->lock);
	events=test->events;
	order1=events==35&&test->ops[0]==BIO_WRITE&&
		test->sectors[0]==0&&test->ops[1]==BIO_FLUSH;
	for(unsigned i=0;order1&&i<33;i++)
		order1=test->ops[i+2]==BIO_WRITE&&test->sectors[i+2]==i+2U;
	test->events=0;
	test->submits=0;
	test->flushes=0;
	spinlock_unlock(&test->lock);
	check(final1&&order1,
		"nested plug keeps parent barrier ahead of bounded inner writes");
	test->disk.write_caching=true;
	n=0;
	block_nested_plug_bio(test,n++,0,REQ_PREFLUSH|REQ_NOMERGE);
	blk_start_plug(&root);
	if(submit_bio(&test->bios[0]))
		check(false,"submit the PREFLUSH parent write");
	blk_start_plug(&mid);
	for(unsigned i=0;i<32;i++){
		block_nested_plug_bio(test,n,i+1U,REQ_NOMERGE);
		if(submit_bio(&test->bios[n]))check(false,"submit a full parent plug write");
		n++;
	}
	blk_start_plug(&leaf);
	for(unsigned i=0;i<2;i++){
		block_nested_plug_bio(test,n,40U+i,REQ_NOMERGE);
		if(submit_bio(&test->bios[n]))check(false,"submit a child splice plug write");
		n++;
	}
	blk_finish_plug(&leaf);
	blk_finish_plug(&mid);
	blk_finish_plug(&root);
	final2=block_nested_plug_wait(test,n);
	spinlock_lock(&test->lock);
	events=test->events;
	order2=events==36&&test->ops[0]==BIO_FLUSH&&
		test->ops[1]==BIO_WRITE&&test->sectors[1]==0;
	for(unsigned i=0;order2&&i<32;i++)
		order2=test->ops[i+2]==BIO_WRITE&&test->sectors[i+2]==i+1U;
	for(unsigned i=0;order2&&i<2;i++)
		order2=test->ops[34+i]==BIO_WRITE&&test->sectors[34+i]==40U+i;
	spinlock_unlock(&test->lock);
	check(final2&&order2,
		"plug splice flushes full parents ahead of child writes");
	if(!del_disk(&test->disk))removed=true;
	check(removed,"remove the plug order fixture");
	if(removed)free(test);
}

typedef struct block_wake_fixture{
	gendisk disk;
	request_queue queue;
	bio*held;
	completion driver_done;
	bool hold_submit;
}block_wake_fixture;

static int block_wake_submit(gendisk*d,bio*b){
	block_wake_fixture*test=d?d->private:NULL;
	if(!test||!b)return EINVAL;
	if(test->hold_submit&&!test->held){
		test->held=b;
		complete(&test->driver_done);
		return 0;
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_wake_ops={
	.submit=block_wake_submit,
};

typedef struct block_wake_ctx{
	block_wake_fixture*fixture;
	bio request;
	bio_vec vec;
	uint8_t data[BLOCK_SECTOR_SIZE];
	completion hook_entered,hook_resume,hook_exited,producer_done,driver_done;
	bool hook_active,complete,completion_case;
	int result;
}block_wake_ctx;

static void block_wake_pause_hook(
	request_queue*q,bool completion_wake,void*context
){
	block_wake_ctx*ctx=context;
	if(!ctx||!ctx->hook_active||q!=&ctx->fixture->queue||
		completion_wake!=ctx->completion_case)return;
	ctx->hook_active=false;
	ctx->complete=completion_wake;
	complete(&ctx->hook_entered);
	while(wait_for_completion_uninterruptible(&ctx->hook_resume)!=0)
		task_yield();
	complete(&ctx->hook_exited);
}

static int block_wake_enqueue_producer(void*data){
	block_wake_ctx*ctx=data;
	ctx->result=submit_bio(&ctx->request);
	complete(&ctx->producer_done);
	return 0;
}

static int block_wake_complete_producer(void*data){
	block_wake_ctx*ctx=data;
	bio_endio(ctx->fixture->held,0);
	complete(&ctx->producer_done);
	return 0;
}

static bool block_test_queue_wake_case(bool completion_case){
	block_wake_fixture*test=zalloc(sizeof(*test));
	block_wake_ctx*ctx=zalloc(sizeof(*ctx));
	task*producer=NULL;
	bool hook_seen=false,early_removed=false,removed=true;
	uint64_t deadline;
	int code=0,r=0;
	if(!test||!ctx){
		check(false,"allocate the queue wake fixture");
		free(test),free(ctx);
		return false;
	}
	blk_queue_init(&test->queue);
	test->disk.dev=makedev(244,20U+(completion_case?1U:0U));
	test->disk.capacity=32;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_wake_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	snprintf(test->disk.name,sizeof(test->disk.name),"wake-%s",
		completion_case?"complete":"enqueue");
	completion_init(&test->driver_done,"block-wake-driver-done");
	if(add_disk(&test->disk)){
		check(false,"publish the queue wake fixture");
		free(test),free(ctx);
		return false;
	}
	blk_disk_probe_stop(&test->disk);
	test->hold_submit=completion_case;
	ctx->fixture=test;
	ctx->completion_case=completion_case;
	ctx->vec=(bio_vec){.data=ctx->data,.len=sizeof(ctx->data)};
	ctx->request=(bio){.disk=&test->disk,.op=BIO_READ,.vecs=&ctx->vec,
		.vec_count=1,.bytes=sizeof(ctx->data)};
	completion_init(&ctx->hook_entered,"block-wake-hook-entered");
	completion_init(&ctx->hook_resume,"block-wake-hook-resume");
	completion_init(&ctx->hook_exited,"block-wake-hook-exited");
	completion_init(&ctx->producer_done,"block-wake-producer-done");
	if(completion_case){
		if(submit_bio(&ctx->request)){
			check(false,"submit the completion wake request");
			goto out;
		}
		if(wait_for_completion_timeout(&test->driver_done,1000)!=0){
			check(false,"hold the completion wake request in flight");
			goto out;
		}
		/* A completion inside the dispatch call never wakes the queue. */
		deadline=timer_read_milliseconds()+1000;
		while(__atomic_load_n(&test->queue.dispatch_active,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		check(!__atomic_load_n(&test->queue.dispatch_active,__ATOMIC_ACQUIRE),
			"finish dispatching the held request before completing it");
	}
	ctx->hook_active=true;
	blk_test_set_queue_wake_hook(block_wake_pause_hook,ctx);
	if(completion_case){
		producer=task_create_kernel_ex("block-wake-complete",
			block_wake_complete_producer,ctx,TASK_PRIORITY_DEFAULT,false);
	}else producer=task_create_kernel_ex("block-wake-enqueue",
		block_wake_enqueue_producer,ctx,TASK_PRIORITY_DEFAULT,false);
	if(!producer||task_start(producer)){
		check(false,"start the queue wake producer task");
		if(producer)task_free(producer);
		producer=NULL;
		goto out;
	}
	hook_seen=!wait_for_completion_timeout(&ctx->hook_entered,1000);
	if(hook_seen){
		if(completion_case)
			test->queue.complete_work.func(&test->queue.complete_work);
		else{
			test->queue.work.func(&test->queue.work);
			if(wait_for_completion_timeout(&ctx->request.done,1000)!=0)
				check(false,"enqueue fixture publishes final BIO completion");
			ctx->request.disk=NULL;
		}
		r=del_disk(&test->disk);
		early_removed=(r==0);
	}
	check(hook_seen&&!early_removed,
		completion_case?
			"completion wake retains queue ownership until publication":
			"enqueue wake retains queue ownership until publication");
	if(hook_seen){
		complete(&ctx->hook_resume);
		if(wait_for_completion_timeout(&ctx->hook_exited,1000)!=0)
			check(false,"queue wake hook exits after the publication work");
		if(wait_for_completion_timeout(&ctx->producer_done,1000)==0)
			(void)task_join(producer,&code);
		producer=NULL;
	}
	blk_test_set_queue_wake_hook(NULL,NULL);
	if(!early_removed){
		r=del_disk(&test->disk);
		if(r){
			removed=false;
			check(false,completion_case?
				"completion wake releases the queue after publication":
				"enqueue wake unpins the original disk after BIO reuse");
		}
	}else removed=true;
	flush_work(&test->queue.work);
	flush_work(&test->queue.progress_work);
	flush_work(&test->queue.complete_work);
out:
	blk_test_set_queue_wake_hook(NULL,NULL);
	if(producer){
		complete(&ctx->hook_resume);
		if(wait_for_completion_timeout(&ctx->producer_done,1000)==0)
			(void)task_join(producer,&code);
		else task_free(producer);
	}
	flush_work(&test->queue.work);
	flush_work(&test->queue.progress_work);
	flush_work(&test->queue.complete_work);
	if(!test->disk.registry_registered||removed){
		if(test->disk.registry_registered)(void)del_disk(&test->disk);
		free(ctx);
		free(test);
		return true;
	}
	check(false,"remove the queue wake fixture");
	return false;
}

static __attribute__((noinline)) void block_test_queue_wake_ownership(void){
	(void)block_test_queue_wake_case(false);
	(void)block_test_queue_wake_case(true);
}

#define BLOCK_SHARED_UPPERS 8U

typedef struct block_shared_fixture block_shared_fixture;
typedef struct block_shared_end{
	block_shared_fixture*fixture;
	unsigned index;
}block_shared_end;

struct block_shared_fixture{
	gendisk lower,upper[BLOCK_SHARED_UPPERS];
	request_queue lower_queue,upper_queue[BLOCK_SHARED_UPPERS];
	block_shared_end lower_ctx,upper_ctx[BLOCK_SHARED_UPPERS];
	spinlock lock;
	bio*lower_held[BLOCK_SHARED_UPPERS+2U];
	unsigned lower_submits,upper_started,upper_done;
	bio lower_bio,ordinary_bio,upper_bio[BLOCK_SHARED_UPPERS];
	bio_vec lower_vec,ordinary_vec,upper_vec[BLOCK_SHARED_UPPERS];
	uint8_t lower_data[BLOCK_SECTOR_SIZE];
	uint8_t ordinary_data[BLOCK_SECTOR_SIZE];
	uint8_t upper_data[BLOCK_SHARED_UPPERS][BLOCK_SECTOR_SIZE];
	unsigned upper_status[BLOCK_SHARED_UPPERS];
	bool ordinary_done;
	completion upper_signal;
};

static void block_shared_upper_end_io(bio*b){
	block_shared_end*end=b?b->private:NULL;
	block_shared_fixture*test=end?end->fixture:NULL;
	if(!test)return;
	test->upper_status[end->index]=b->status;
	if(__atomic_add_fetch(&test->upper_done,1U,__ATOMIC_ACQ_REL)==
		BLOCK_SHARED_UPPERS)complete(&test->upper_signal);
}

static void block_shared_ordinary_end_io(bio*b){
	block_shared_fixture*test=b?b->private:NULL;
	if(test)__atomic_store_n(&test->ordinary_done,true,__ATOMIC_RELEASE);
}

static int block_shared_upper_submit(gendisk*d,bio*b){
	block_shared_end*end=d?d->private:NULL;
	block_shared_fixture*test=end?end->fixture:NULL;
	bio child;
	int r;
	if(!test||!b)return EINVAL;
	__atomic_add_fetch(&test->upper_started,1U,__ATOMIC_ACQ_REL);
	child=(bio){.disk=&test->lower,.sector=b->sector,.op=BIO_WRITE,
		.opf=REQ_SYNC|REQ_FUA,.vecs=b->vecs,.vec_count=b->vec_count,
		.bytes=b->bytes};
	r=submit_bio_wait(&child);
	bio_endio(b,r);
	return 0;
}

static int block_shared_lower_submit(gendisk*d,bio*b){
	block_shared_end*end=d?d->private:NULL;
	block_shared_fixture*test=end?end->fixture:NULL;
	if(!test)return EINVAL;
	spinlock_lock(&test->lock);
	if(test->lower_submits<BLOCK_SHARED_UPPERS+2U)
		test->lower_held[test->lower_submits]=b;
	test->lower_submits++;
	spinlock_unlock(&test->lock);
	return 0;
}

static const block_device_operations block_shared_upper_ops={
	.submit=block_shared_upper_submit,
};

static const block_device_operations block_shared_lower_ops={
	.submit=block_shared_lower_submit,
};

static __attribute__((noinline)) void block_test_shared_lower_full(void){
	block_shared_fixture*test=zalloc(sizeof(*test));
	uint64_t deadline;
	bool any_disk=false,received=false,completed=false;
	bool final_done=true,removed=true;
	unsigned completed_lower=0;
	if(!test){
		check(false,"allocate the shared lower fixture");
		return;
	}
	spinlock_init(&test->lock);
	completion_init(&test->upper_signal,"block-shared-lower-upper");
	blk_queue_init(&test->lower_queue);
	test->lower_queue.queue_depth=1;
	test->lower_queue.limits.fua_supported=false;
	test->lower_ctx=(block_shared_end){.fixture=test,.index=0};
	test->lower.dev=makedev(244,40);
	test->lower.capacity=64;
	test->lower.queue=&test->lower_queue;
	test->lower.ops=&block_shared_lower_ops;
	test->lower.private=&test->lower_ctx;
	test->lower.no_partition_scan=true;
	test->lower.write_caching=false;
	strlcpy(test->lower.name,"shared-lower",sizeof(test->lower.name));
	if(add_disk(&test->lower)){
		check(false,"publish the shared lower disk");
		goto out;
	}
	any_disk=true;
	blk_disk_probe_stop(&test->lower);
	for(unsigned i=0;i<BLOCK_SHARED_UPPERS;i++){
		blk_queue_init(&test->upper_queue[i]);
		test->upper_ctx[i]=(block_shared_end){.fixture=test,.index=i};
		test->upper[i].dev=makedev(244,41+i);
		test->upper[i].capacity=64;
		test->upper[i].queue=&test->upper_queue[i];
		test->upper[i].ops=&block_shared_upper_ops;
		test->upper[i].private=&test->upper_ctx[i];
		test->upper[i].no_partition_scan=true;
		snprintf(test->upper[i].name,sizeof(test->upper[i].name),
			"shared-upper-%u",i);
		if(add_disk(&test->upper[i])){
			check(false,"publish a shared upper disk");
			goto out;
		}
		blk_disk_probe_stop(&test->upper[i]);
	}
	test->lower_vec=(bio_vec){
		.data=test->lower_data,.len=sizeof(test->lower_data)
	};
	test->lower_bio=(bio){.disk=&test->lower,.sector=0,.op=BIO_READ,
		.vecs=&test->lower_vec,.vec_count=1,
		.bytes=sizeof(test->lower_data)};
	if(submit_bio(&test->lower_bio)){
		check(false,"submit the shared lower initial request");
		goto out;
	}
	deadline=timer_read_milliseconds()+1000;
	while(test->lower_submits<1&&timer_read_milliseconds()<deadline)
		task_msleep(1);
	if(test->lower_submits!=1){
		check(false,"hold one initial request on the shared lower queue");
		goto out;
	}
	for(unsigned i=0;i<BLOCK_SHARED_UPPERS;i++){
		test->upper_vec[i]=(bio_vec){
			.data=test->upper_data[i],.len=sizeof(test->upper_data[i])
		};
		test->upper_bio[i]=(bio){.disk=&test->upper[i],.sector=i,
			.op=BIO_READ,.vecs=&test->upper_vec[i],.vec_count=1,
			.bytes=sizeof(test->upper_data[i]),
			.end_io=block_shared_upper_end_io,
			.private=&test->upper_ctx[i]};
		if(submit_bio(&test->upper_bio[i])){
			check(false,"submit a shared lower upper waiter");
			goto out;
		}
	}
	deadline=timer_read_milliseconds()+1000;
	while(test->upper_started<BLOCK_SHARED_UPPERS&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	received=test->upper_started==BLOCK_SHARED_UPPERS;
	check(received,"eight upper waiters queue on one shared lower");
	if(!received)goto out;
	task_msleep(20);
	test->ordinary_vec=(bio_vec){
		.data=test->ordinary_data,.len=sizeof(test->ordinary_data)
	};
	test->ordinary_bio=(bio){.disk=&test->lower,.sector=8,.op=BIO_READ,
		.vecs=&test->ordinary_vec,.vec_count=1,
		.bytes=sizeof(test->ordinary_data),
		.end_io=block_shared_ordinary_end_io,.private=test};
	if(submit_bio(&test->ordinary_bio)){
		check(false,"submit an ordinary lower async BIO");
		goto out;
	}
	bio_endio(test->lower_held[0],0);
	completed_lower=1;
	deadline=timer_read_milliseconds()+1500;
	while((test->upper_done<BLOCK_SHARED_UPPERS||
		!__atomic_load_n(&test->ordinary_done,__ATOMIC_ACQUIRE))&&
		timer_read_milliseconds()<deadline){
		bio*pending[BLOCK_SHARED_UPPERS]={0};
		unsigned count=0;
		spinlock_lock(&test->lock);
		for(unsigned i=completed_lower;i<test->lower_submits&&
			i<BLOCK_SHARED_UPPERS+2U&&count<BLOCK_SHARED_UPPERS;i++)
			pending[count++]=test->lower_held[i];
		completed_lower+=count;
		spinlock_unlock(&test->lock);
		if(!count){
			task_msleep(1);
			continue;
		}
		for(unsigned i=0;i<count;i++)
			if(pending[i])bio_endio(pending[i],0);
	}
	completed=test->upper_done==BLOCK_SHARED_UPPERS&&
		__atomic_load_n(&test->ordinary_done,__ATOMIC_ACQUIRE);
	check(completed,
		"shared full lower progresses past an ordinary queued wake");
	if(!completed)goto out;
	if(wait_for_completion_timeout(&test->lower_bio.done,1000)!=0)
		final_done=false;
	if(wait_for_completion_timeout(&test->ordinary_bio.done,1000)!=0||
		test->ordinary_bio.status!=0)
		final_done=false;
	for(unsigned i=0;i<BLOCK_SHARED_UPPERS;i++)
		if(wait_for_completion_timeout(&test->upper_bio[i].done,1000)!=0||
			test->upper_status[i]!=0)
			final_done=false;
	check(final_done,
		"shared lower fixture waits for every final BIO completion");
	for(unsigned i=0;i<BLOCK_SHARED_UPPERS;i++)
		if(del_disk(&test->upper[i])!=0)removed=false;
	if(del_disk(&test->lower)!=0)removed=false;
	check(removed,
		"shared lower fixture removes every disk after final completions");
out:
	if(any_disk&&(!completed||!final_done||!removed))return;
	free(test);
}

typedef struct block_recycle_fixture{
	gendisk disk;
	request_queue queue;
	bio held_a,bio_b;
	bio_vec vec_a,vec_b;
	uint8_t data_a[BLOCK_SECTOR_SIZE],data_b[BLOCK_SECTOR_SIZE];
	completion a_submitted,b_done,work_entered,work_release,work_exited;
	completion remove_started,remove_done;
	bio*held_bio;
	task*paused_task;
	bool pause_work,work_paused;
	unsigned submits;
	int remove_result;
}block_recycle_fixture;

static block_recycle_fixture*block_recycle_target;

static void block_recycle_work_hook(work_struct*work,bool before){
	block_recycle_fixture*test=block_recycle_target;
	if(!test||work!=&test->queue.work)return;
	if(!before){
		if(test->paused_task&&task_current()==test->paused_task)
			complete(&test->work_exited);
		return;
	}
	if(!test->pause_work)return;
	if(__atomic_exchange_n(&test->work_paused,true,__ATOMIC_ACQ_REL))return;
	test->paused_task=task_current();
	complete(&test->work_entered);
	while(wait_for_completion_uninterruptible(&test->work_release)!=0)
		task_yield();
}

static int block_recycle_submit(gendisk*d,bio*b){
	block_recycle_fixture*test=d?d->private:NULL;
	if(!test||!b)return EINVAL;
	__atomic_add_fetch(&test->submits,1U,__ATOMIC_RELAXED);
	if(!test->held_bio){
		test->held_bio=b;
		complete(&test->a_submitted);
		return 0;
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_recycle_ops={
	.submit=block_recycle_submit,
};

static int block_recycle_remove_task(void*data){
	block_recycle_fixture*test=data;
	complete(&test->remove_started);
	test->remove_result=del_disk(&test->disk);
	complete(&test->remove_done);
	return 0;
}

static __attribute__((noinline)) void block_test_preentry_removal(void){
	block_recycle_fixture*test=zalloc(sizeof(*test));
	task*remover=NULL;
	uint64_t deadline;
	bool any_disk=false,hook_seen=false,early_removed=false,joined=false;
	int code=0;
	if(!test){
		check(false,"allocate the pre-entry removal fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->queue.queue_depth=1;
	completion_init(&test->a_submitted,"block-recycle-a");
	completion_init(&test->work_entered,"block-recycle-hook");
	completion_init(&test->work_release,"block-recycle-release");
	completion_init(&test->work_exited,"block-recycle-exited");
	completion_init(&test->remove_started,"block-recycle-remove-start");
	completion_init(&test->remove_done,"block-recycle-remove-done");
	test->disk.dev=makedev(244,60);
	test->disk.capacity=32;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_recycle_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,"recycle-work",sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the pre-entry removal fixture");
		free(test);
		return;
	}
	any_disk=true;
	blk_disk_probe_stop(&test->disk);
	test->vec_a=(bio_vec){.data=test->data_a,.len=sizeof(test->data_a)};
	test->held_a=(bio){.disk=&test->disk,.sector=0,.op=BIO_READ,
		.vecs=&test->vec_a,.vec_count=1,.bytes=sizeof(test->data_a)};
	if(submit_bio(&test->held_a)){
		check(false,"submit the first pre-entry request");
		goto out;
	}
	if(wait_for_completion_timeout(&test->a_submitted,1000)!=0){
		check(false,"hold the first pre-entry request in flight");
		goto out;
	}
	deadline=timer_read_milliseconds()+1000;
	while(__atomic_load_n(&test->queue.dispatch_active,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	test->pause_work=true;
	block_recycle_target=test;
	work_test_set_run_hook(block_recycle_work_hook);
	test->vec_b=(bio_vec){.data=test->data_b,.len=sizeof(test->data_b)};
	test->bio_b=(bio){.disk=&test->disk,.sector=1,.op=BIO_READ,
		.vecs=&test->vec_b,.vec_count=1,.bytes=sizeof(test->data_b)};
	if(submit_bio(&test->bio_b)){
		check(false,"queue the second pre-entry request");
		goto out;
	}
	hook_seen=!wait_for_completion_timeout(&test->work_entered,1000);
	if(hook_seen){
		bio_endio(test->held_bio,0);
		if(wait_for_completion_timeout(&test->held_a.done,1000)!=0||
			wait_for_completion_timeout(&test->bio_b.done,1000)!=0){
			check(false,"complete requests before pre-entry removal");
			goto out;
		}
		remover=task_create_kernel_ex("block-recycle-remove",
			block_recycle_remove_task,test,TASK_PRIORITY_DEFAULT,false);
		if(!remover||task_start(remover)){
			check(false,"start the pre-entry removal task");
			if(remover)task_free(remover);
			remover=NULL;
			goto out;
		}
		if(wait_for_completion_timeout(&test->remove_started,1000)!=0){
			check(false,"start the pre-entry removal task");
			goto out;
		}
		early_removed=!wait_for_completion_timeout(&test->remove_done,50);
		check(!early_removed,
			"removal waits for a delayed dispatch callback");
	}
out:
	work_test_set_run_hook(NULL);
	block_recycle_target=NULL;
	test->pause_work=false;
	complete(&test->work_release);
	if(remover){
		if(wait_for_completion_timeout(&test->remove_done,1000)!=0)return;
		joined=task_join(remover,&code)==0&&!code;
		remover=NULL;
		if(!joined)return;
	}
	if(hook_seen){
		if(wait_for_completion_timeout(&test->work_exited,1000)!=0)return;
		check(test->remove_result==0,
			"pre-entry removal completes after callback release");
	}
	flush_work(&test->queue.work);
	flush_work(&test->queue.progress_work);
	flush_work(&test->queue.complete_work);
	if(!hook_seen)
		check(false,"dispatch worker pauses before queue callback");
	if(any_disk&&test->disk.registry_registered&&del_disk(&test->disk)!=0)
		return;
	free(test);
}

typedef struct block_put_fixture{
	gendisk disk;
	request_queue queue;
	completion put_entered,put_release,put_done;
}block_put_fixture;

static block_put_fixture*block_put_target;

static void block_put_pause_hook(gendisk*d){
	block_put_fixture*test=block_put_target;
	if(!test||d!=&test->disk)return;
	complete(&test->put_entered);
	while(wait_for_completion_uninterruptible(&test->put_release)!=0)
		task_yield();
}

static int block_put_submit(gendisk*d,bio*b){
	(void)d,(void)b;
	return EIO;
}

static const block_device_operations block_put_ops={
	.submit=block_put_submit,
};

static int block_put_task(void*data){
	block_put_fixture*test=data;
	blk_disk_put(&test->disk);
	complete(&test->put_done);
	return 0;
}

static bool block_test_put_order(bool io_first,const char*message){
	block_put_fixture*test=zalloc(sizeof(*test));
	task*put=NULL;
	bool any_disk=false,io_held=false,ref_held=false,ok=false,joined=false;
	unsigned openers=0,in_flight=0;
	int code=0;
	if(!test){
		check(false,"allocate the registry put fixture");
		return false;
	}
	blk_queue_init(&test->queue);
	completion_init(&test->put_entered,"block-put-entered");
	completion_init(&test->put_release,"block-put-release");
	completion_init(&test->put_done,"block-put-done");
	test->disk.dev=makedev(244,70U+(io_first?1U:0U));
	test->disk.capacity=16;
	test->disk.queue=&test->queue;
	test->disk.ops=&block_put_ops;
	test->disk.private=test;
	test->disk.no_partition_scan=true;
	strlcpy(test->disk.name,io_first?"put-race-io":"put-race-put",
		sizeof(test->disk.name));
	if(add_disk(&test->disk)){
		check(false,"publish the registry put fixture");
		free(test);
		return false;
	}
	any_disk=true;
	blk_disk_probe_stop(&test->disk);
	if(!blk_disk_get_by_name(test->disk.name)){
		check(false,"acquire a registry reference");
		goto out;
	}
	ref_held=true;
	if(blk_disk_enter_io(&test->disk)!=0){
		check(false,"hold one I/O across deferred removal");
		goto out;
	}
	io_held=true;
	spinlock_lock(&test->disk.lifetime_lock);
	test->disk.removing=true;
	spinlock_unlock(&test->disk.lifetime_lock);
	if(io_first){
		blk_disk_exit_io(&test->disk);
		io_held=false;
	}
	block_put_target=test;
	blk_test_set_put_hook(block_put_pause_hook);
	put=task_create_kernel_ex("block-put-race",block_put_task,test,
		TASK_PRIORITY_DEFAULT,false);
	if(!put||task_start(put)){
		check(false,"start the registry put task");
		if(put)task_free(put);
		put=NULL;
		goto out;
	}
	ref_held=false;
	if(wait_for_completion_timeout(&test->put_entered,1000)!=0){
		check(false,"pause the last registry put");
		goto out;
	}
	if(!io_first){
		blk_disk_exit_io(&test->disk);
		io_held=false;
	}
	complete(&test->put_release);
	if(wait_for_completion_timeout(&test->put_done,1000)!=0){
		check(false,"complete the last registry put");
		goto out;
	}
	joined=task_join(put,&code)==0&&!code;
	put=NULL;
	spinlock_lock(&test->disk.lifetime_lock);
	openers=test->disk.openers;
	in_flight=test->disk.in_flight;
	spinlock_unlock(&test->disk.lifetime_lock);
	ok=joined&&!openers&&!in_flight;
	check(ok,message);
out:
	blk_test_set_put_hook(NULL);
	block_put_target=NULL;
	complete(&test->put_release);
	if(put){
		if(wait_for_completion_timeout(&test->put_done,1000)==0)
			(void)task_join(put,&code);
		else task_free(put);
		put=NULL;
		ref_held=false;
	}
	if(ref_held)blk_disk_put(&test->disk);
	if(io_held){
		blk_disk_exit_io(&test->disk);
		io_held=false;
	}
	if(any_disk){
		spinlock_lock(&test->disk.lifetime_lock);
		test->disk.removing=false;
		spinlock_unlock(&test->disk.lifetime_lock);
		if(test->disk.registry_registered&&del_disk(&test->disk)!=0)
			return ok;
	}
	free(test);
	return ok;
}

static __attribute__((noinline)) void block_test_put_release_race(void){
	(void)block_test_put_order(false,
		"last registry put and I/O drain leave no openers when put runs first");
	(void)block_test_put_order(true,
		"last registry put and I/O drain leave no openers when I/O drains first");
}

static void block_test_buffer_unprotected_write(void){
	gendisk*d=NULL;
	file*fo=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE]={0x5a};
	uint8_t holder=0;
	bool mapped=false,allowed=blk_raw_write_while_mounted_allowed();
	if(ramdisk_create("buffer-unprotected",makedev(243,250),16U*BLOCK_SECTOR_SIZE,&d)){
		check(false,"create the buffered unprotected fixture");
		return;
	}
	mapped=!bdev_mapping_get(d);
	check(mapped,"attach the buffered unprotected fixture mapping");
	check(!blk_claim_range(d,&holder,0,2),
		"claim the buffered fixture range");
	if(!file_open(NULL,&fo,"/dev/buffer-unprotected",FILE_RW)){
		blk_raw_write_set_while_mounted_allowed(false);
		check(file_pwrite(fo,0,data,sizeof(data))==EBUSY,
			"ordinary buffered writers stay inside protected ranges");
		blk_raw_write_set_while_mounted_allowed(true);
		check(!file_pwrite(fo,0,data,sizeof(data)),
			"explicit unprotected buffered writers bypass protected ranges");
		/* Drain the file writeback reference before removing its disk opener. */
		check(!file_sync(fo),"flush buffered unprotected writes before closing");
		check(!file_close(fo),"close the buffered unprotected fixture opener");
		fo=NULL;
	}else check(false,"open the buffered unprotected fixture");
	blk_release_range(d,&holder,0,2);
	blk_raw_write_set_while_mounted_allowed(allowed);
	if(mapped)bdev_mapping_put(d);
	check(!del_disk(d),"remove the buffered unprotected fixture");
}

/* Out of line: its sector buffers do not fit in one frame with those of the inlined tests. */
static __attribute__((noinline)) void block_test_ramdisk(void){
	gendisk*d=NULL;
	uint8_t in[BLOCK_SECTOR_SIZE],out[BLOCK_SECTOR_SIZE];
	unsigned i;
	int r;
	file*opened=NULL;
	for(i=0;i<sizeof(in);i++)in[i]=(uint8_t)i;
	memzero(out,sizeof(out));
	r=ramdisk_create("blk-test",makedev(241,0),BLOCK_SECTOR_SIZE*16,&d);
	check(r==0&&d,"create a RAM-backed disk");
	{
		mutex_owner_fixture fixture={0};
		task*worker;
		mutex_init(&fixture.lock,"block-selftest-mutex-owner");
		completion_init(&fixture.locked,"block-selftest-mutex-locked");
		completion_init(&fixture.release,"block-selftest-mutex-release");
		worker=task_create_kernel_ex("mutex-owner-test",mutex_owner_task,
			&fixture,TASK_PRIORITY_DEFAULT,false);
		check(worker&&task_start(worker)==0,"start mutex owner diagnostic task");
		check(worker&&selftest_wait_completion(&fixture.locked)==0,"worker acquires mutex");
		mutex_unlock(&fixture.lock);
#ifdef CONFIG_DEBUG_MUTEX
		check(fixture.lock.owner_mismatch,"report cross-task mutex unlock");
#endif
		complete_all(&fixture.release);
		check(worker&&task_join(worker,NULL)==0,"join mutex owner diagnostic task");
	}
	if(d){
		check(blk_write(d,2,in,sizeof(in))==0,"write one sector");
		check(blk_read(d,2,out,sizeof(out))==0&&memcmp(in,out,sizeof(in))==0,"read one sector");
		check(blk_read(d,d->capacity,out,sizeof(out))==EIO,"reject a request beyond capacity");
		d->read_only=true;
		check(blk_write(d,2,in,sizeof(in))==EROFS,"reject writes to a read-only disk");
		d->read_only=false;
		check(blk_flush(d)==0,"flush a RAM disk");
		{
			uint8_t data[BLOCK_SECTOR_SIZE]={0};
			bio_vec vecs[2]={
				{.data=data,.len=sizeof(data)},
				{.data=data,.len=sizeof(data)},
			};
			bio bios[2]={
				{.disk=d,.sector=4,.op=BIO_READ,.vecs=&vecs[0],
					.vec_count=1,.bytes=sizeof(data)},
				{.disk=d,.sector=5,.op=BIO_READ,.vecs=&vecs[1],
					.vec_count=1,.bytes=sizeof(data)},
			};
			uintn_t flags;
			bool empty;
			int first=submit_bio_wait(&bios[0]);
			int second=first?first:submit_bio_wait(&bios[1]);
			flags=spinlock_lock_irqsave(&d->queue->lock);
			empty=!d->queue->head&&!d->queue->completed_head&&
				!d->queue->in_flight;
			spinlock_unlock_irqrestore(&d->queue->lock,flags);
			check(!first&&!second&&empty,
				"finish idle synchronous requests without retaining queue links");
		}
		check(!file_open(NULL,&opened,"/dev/blk-test",FILE_READ),
			"open a disk while testing removal");
		check(del_disk(d)==EBUSY&&d->registered,
			"retain a registered disk while an opener is held");
		if(opened){
			check(!file_close(opened),"close the opener before retrying removal");
			opened=NULL;
		}
		check(!del_disk(d),"remove the disk after its opener closes");
	}
}

static void block_selftest(void){
	passed=failed=0;
	log_debug("=== block self test start ===");
	block_test_ramdisk();
	block_test_gpt_4096();
	block_test_identity_lifetime();
	block_test_virtio_sync_completion();
	block_test_partition_release();
	block_test_buffer_unprotected_write();
	block_test_inline_completion_wakeup();
	block_test_software_crypto_wait();
	block_test_unprotected_write();
	block_test_deferred_partition_release();
	block_test_deferred_inflight_release();
	block_test_wait_release_completion_race();
	block_test_fua_work_completion();
	block_test_waited_plug_flush();
	block_test_flush_matrix();
	block_test_mq_deadline_discard();
	block_test_mq_deadline_barrier();
	block_test_release_with_inflight_io();
	block_test_software_completion_order();
	block_test_partition_formats();
	{
		gendisk*range_disk=NULL;
		gendisk*partition=NULL;
		unsigned char token=0;
		unsigned char data[BLOCK_SECTOR_SIZE]={0};
			bool took_lock=false;
		if(!ramdisk_create("range-protect",makedev(241,48),16U*BLOCK_SECTOR_SIZE,&range_disk)){
			check(!blk_claim_range(range_disk,&range_disk,4U,4U),"claim one mount range");
			check(blk_write_protected_range(range_disk,3U,2U),"protect a request overlapping the mount range");
			check(!blk_write_protected_range(range_disk,8U,2U),"allow a disjoint physical range");
			check(blk_write(range_disk,4U,data,sizeof(data))==EBUSY,"reject an overlapping raw write");
			check(!blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk),"allow the claim holder to write its range");
			check(blk_write_owner(range_disk,4U,data,sizeof(data),&token)==EBUSY,"reject a foreign holder write");
			int raw=blk_raw_write_begin(range_disk,&token);
			check(raw==EBUSY,"whole-disk raw access refuses mounted ranges");
			if(!raw)blk_raw_write_end(range_disk,&token);
			check(!blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk),"range holder can still write");
			blk_release_range(range_disk,&range_disk,4U,4U);
			check(!blk_claim(range_disk,&token),"acquire a persistent whole-disk claim");
			check(blk_raw_write_begin_owner(range_disk,&token,&token,&took_lock)==EBUSY,
				"owner-aware raw I/O rejects an existing persistent claim");
			blk_release(range_disk,&token);
			check(!blk_claim_range(range_disk,&range_disk,4U,4U),"restore the mount range claim");
			raw=blk_raw_write_begin(range_disk,&token);
			check(raw==EBUSY,"ordinary raw I/O refuses a partial range claim");
			if(!raw)blk_raw_write_end(range_disk,&token);
			check(!blk_transaction_begin(range_disk,&token,8U,2U),"begin a block transaction");
			check(blk_raw_write_begin_owner(range_disk,&range_disk,&range_disk,&took_lock)==EBUSY,
				"reject ordinary raw I/O while a transaction is active");
			check(blk_raw_write_begin(range_disk,&token)==EBUSY,
				"reject foreign raw I/O while a transaction is active");
			check(blk_raw_write_begin_owner(range_disk,&token,NULL,&took_lock)==EBUSY,
				"reject a null owner while a transaction is active");
			check(blk_raw_write_begin_owner(range_disk,&range_disk,&token,&took_lock)==EBUSY,
				"reject a transaction owner with the wrong raw token");
			if(blk_raw_write_begin_owner(range_disk,&token,&token,&took_lock)==0){
				check(!took_lock,"transaction owner reuses its raw lock");
				blk_raw_write_end_owner(range_disk,&token,&token,took_lock);
			}else check(false,"transaction owner passes its claim token");
			{
				block_transaction_writer writer={.disk=range_disk,.owner=&token};
				task*writer_task;
				completion_init(&writer.entered,"block-transaction-writer-entered");
				completion_init(&writer.release,"block-transaction-writer-release");
				writer_task=task_create_kernel_ex("block-transaction-writer",
					block_transaction_writer_task,&writer,TASK_PRIORITY_DEFAULT,false);
				if(writer_task&&task_start(writer_task)==0){
					check(selftest_wait_completion(&writer.entered)==0,
						"nested writer enters before transaction end");
					check(blk_transaction_end(range_disk,&token)==EBUSY,
						"transaction end rejects a live nested writer");
					complete_all(&writer.release);
					check(task_join(writer_task,NULL)==0&&writer.result==0,
						"nested transaction writer drains");
					check(range_disk->raw_io_lock.held&&!range_disk->raw_owner&&
						range_disk->transaction_owner==&token,
						"draining a writer preserves the active transaction");
				}else check(false,"start a nested transaction writer");
			}
			check(!blk_write_owner(range_disk,8U,data,sizeof(data),&token),"transaction owner can write its range");
			check(blk_write_owner(range_disk,0,data,sizeof(data),&token)==EBUSY,"reject transaction writes outside its range");
			check(!blk_write_owner(range_disk,9U,data,sizeof(data),&token),"allow transaction writes inside its range");
			check(blk_transaction_end(range_disk,&token)==0&&
				!range_disk->raw_io_lock.held&&!range_disk->transaction_owner,
				"transaction end releases ownership after the writer drains");
			check(blk_transaction_end(range_disk,&token)==EBUSY,
				"second transaction end rejects stale ownership");
			{
				file*handle=NULL;
				check(!file_open(NULL,&handle,"/dev/range-protect",FILE_RW),
					"open a block file for close cleanup");
				if(handle){
					check(!blk_transaction_begin(range_disk,handle,8U,2U),
						"start a transaction from a block file");
					file_unref(handle);
					check(!range_disk->raw_io_lock.held&&!range_disk->transaction_owner,
						"closing a block file releases its transaction");
					check(blk_raw_write_begin(range_disk,&range_disk)==EBUSY,
						"whole-disk raw access stays blocked by the mount range");
				}
			}

			check(blk_claim_shared(range_disk)==EBUSY,"exclusive ranges reject whole-disk readers");
			bio_vec vec={.data=data,.len=sizeof(data)};
			bio request={.disk=range_disk,.sector=4U,.op=BIO_WRITE,.vecs=&vec,.vec_count=1};
			check(submit_bio_wait(&request)==EBUSY,"validate vector-derived length before checking claims");
			check(blk_write(range_disk,8U,data,sizeof(data))==0,"allow a disjoint raw write");
			blk_release_range(range_disk,&range_disk,4U,4U);
			check(!blk_claim_range_shared(range_disk,&range_disk,4U,4U),"claim a shared read range");
			check(!blk_claim_range_shared(range_disk,&token,4U,4U),"allow overlapping read claims");
			check(!blk_claim_shared(range_disk),"whole-disk readers share read-only ranges");
			blk_release_shared(range_disk);
			check(blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk)==EBUSY,"read claims forbid holder writes");
			blk_release_range(range_disk,&token,4U,4U);
			check(blk_claim_range(range_disk,&token,4U,4U)==EBUSY,"a remaining reader blocks exclusive claims");
			blk_release_range(range_disk,&range_disk,4U,4U);
			check(!blk_partition_add(range_disk,0,8U,4U,NULL,NULL),"publish an offset partition for range checks");
			partition=range_disk->partitions[0];
			if(partition){
				check(!blk_transaction_begin(range_disk,&token,8U,2U),"scope a transaction to a partition");
					check(blk_raw_write_begin_owner(partition,&token,&token,&took_lock)==EBUSY,
					"reject transaction-owner raw writes on a sibling disk");
				check(blk_write_owner(partition,0,data,sizeof(data),&token)==EBUSY,
					"reject transaction writes on a sibling disk");
				blk_transaction_end(range_disk,&token);

				check(!blk_claim_range(partition,&token,0,4U),"claim partition-relative sectors");
				check(blk_write(range_disk,8U,data,sizeof(data))==EBUSY,"parent writes observe partition claims");
				check(blk_write(partition,0,data,sizeof(data))==EBUSY,"partition writes observe their absolute range");
				check(!blk_write_owner(partition,0,data,sizeof(data),&token),"preserve the holder through partition dispatch");
				check(!blk_write(range_disk,0,data,sizeof(data)),"partition claims leave earlier sectors writable");
				blk_release_range(partition,&token,0,4U);
			}
			check(!blk_raw_write_begin(range_disk,&token),"release range for raw writes");
			check(!blk_write_owner(range_disk,0,data,sizeof(data),&token),"raw requests retain their whole-disk holder");
			check(blk_write(range_disk,0,data,sizeof(data))==EBUSY,"whole-disk claims reject foreign writes");
			blk_raw_write_end(range_disk,&token);
			del_disk(range_disk);
		}
	}
	block_test_nvme_identity();
	block_test_nvme_stop_ownership();
	block_test_nvme_start_failure();
	block_test_nvme_dev_numbers();
	block_test_nvme_event_wait();
	block_test_nvme_quiesce();
	block_test_nvme_concurrent();
	block_test_raw_write_race();
	block_test_whole_disk_claim_guard();
	block_test_sibling_partition_write();
	block_test_probe_lifetime();
	block_test_probe_volume_claim();
	block_test_fat_generation();
	block_test_media_sequence();
	block_test_links();
	block_test_inline_sched_off();
	block_test_release_hold_race();
	block_test_nested_wait_pin();
	block_test_pool_progress();
	block_test_pool_hook_scope();
	block_test_plug_bound();
	block_test_plug_order();
	block_test_queue_wake_ownership();
	block_test_preentry_removal();
	block_test_put_release_race();
	block_test_nested_submit_progress();
	block_test_shared_lower_full();
	log_info("=== block self test: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
}

static int block_selftest_entry(void){
	block_selftest();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(block,"block","block self test",block_selftest_entry,SELFTEST_DEFAULT);

typedef struct block_info_reader{
	uint64_t value[1024];
	uint64_t elapsed_ms;
	bool pending;
	int result;
}block_info_reader;

typedef struct block_info_test{
	block_probe_test probe;
	block_info_reader readers[4];
	bool released;
	uint64_t held_ms;
}block_info_test;

static block_info_test*info_test;

static task*block_info_start(const char*name,runnable_t*entry,void*data){
	task*worker=task_create_kernel_ex(name,entry,data,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

static int block_info_read_worker(void*data){
	block_info_reader*reader=data;
	size_t len=0;
	uint64_t start=timer_read_milliseconds();
	reader->result=ipcbus_kproperty_get("/kernel/block/block-info-probe","Info",
		reader->value,sizeof(reader->value),&len,NULL);
	reader->elapsed_ms=timer_read_milliseconds()-start;
	reader->pending=!__atomic_load_n(&info_test->released,__ATOMIC_ACQUIRE);
	if(!reader->result){
		ipcbus_view value=ipcbus_view_root(reader->value,len,NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(value,"name"),NULL);
		if(!name||strcmp(name,"block-info-probe"))reader->result=EPROTO;
	}
	return 0;
}

static int block_info_release_worker(void*data){
	block_info_test*test=data;
	task_msleep(1200);
	test->held_ms=timer_read_milliseconds()-test->probe.entered_ms;
	__atomic_store_n(&test->released,true,__ATOMIC_RELEASE);
	complete_all(&test->probe.release);
	return 0;
}

static bool block_info_round(unsigned round){
	block_info_test*test=zalloc(sizeof(*test));
	task*readers[4]={0},*release=NULL;
	bool ok=false;
	unsigned early=0;
	uint64_t maximum=0,deadline;
	int code;
	if(!test)return false;
	block_probe_test*probe=&test->probe;
	blk_queue_init(&probe->queue);
	probe->disk.queue=&probe->queue;
	probe->disk.ops=&block_test_probe_ops;
	probe->disk.private=probe;
	probe->disk.capacity=64U;
	probe->disk.no_partition_scan=true;
	probe->disk.dev=makedev(243,32);
	strlcpy(probe->disk.name,"block-info-probe",sizeof(probe->disk.name));
	completion_init(&probe->entered,"info-probe-entered");
	completion_init(&probe->release,"info-probe-release");
	probe->hold=true;
	info_test=test;
	if(add_disk(&probe->disk)||selftest_wait_completion(&probe->entered))goto out;
	release=block_info_start("info-io-release",block_info_release_worker,test);
	if(!release)goto out;
	deadline=timer_read_milliseconds()+1000;
	for(;;){
		size_t len=0;
		uint64_t value[32];
		if(!ipcbus_kproperty_get("/kernel/block/block-info-probe","Name",
			value,sizeof(value),&len,NULL))break;
		if(timer_read_milliseconds()>=deadline)goto out;
		task_msleep(1);
	}
	for(unsigned i=0;i<ARRAY_SIZE(readers);i++){
		readers[i]=block_info_start("block-info-read",block_info_read_worker,&test->readers[i]);
		if(!readers[i])goto out;
	}
	ok=true;
out:
	if(!release)complete_all(&probe->release);
	for(unsigned i=0;i<ARRAY_SIZE(readers);i++)if(readers[i]){
		if(task_join(readers[i],&code)||code)ok=false;
		block_info_reader*reader=&test->readers[i];
		maximum=MAX(maximum,reader->elapsed_ms);
		if(!reader->result&&reader->pending)early++;
		else ok=false;
	}
	if(release)task_join(release,&code);
	complete_all(&probe->release);
	if(ok){
		char link[96];
		snprintf(link,sizeof(link),"/dev/disk/by-diskseq/%llu",
			(unsigned long long)blk_disk_sequence(&probe->disk));
		deadline=timer_read_milliseconds()+1000;
		for(;;){
			size_t len=0;
			block_info_reader*reader=&test->readers[0];
			bool found=false;
			if(!ipcbus_kproperty_get("/kernel/block/block-info-probe","Info",
				reader->value,sizeof(reader->value),&len,NULL)){
				ipcbus_view aliases=ipcbus_view_get(ipcbus_view_root(reader->value,len,NULL),"aliases");
				for(size_t i=0;i<ipcbus_view_count(aliases);i++){
					const char*alias=ipcbus_view_string(ipcbus_view_at(aliases,i),NULL);
					if(alias&&!strcmp(alias,link))found=true;
				}
			}
			if(found)break;
			if(timer_read_milliseconds()>=deadline){ok=false;break;}
			task_msleep(1);
		}
	}
	log_debug("Info round=%u holder=%s/%d held_ms=%llu getter_max_ms=%llu pending=%u/4",
		round,probe->holder_name,probe->holder_pid,(unsigned long long)test->held_ms,
		(unsigned long long)maximum,early);
	if(probe->disk.registry_registered&&del_disk(&probe->disk))return false;
	block_objects_flush();
	info_test=NULL;
	free(test);
	return ok&&early==4;
}

static int block_info_selftest(void){
	unsigned rounds=0;
	for(;rounds<20;rounds++)if(!block_info_round(rounds+1))break;
	log_info("block Info self test done: %u passed, %u failed",rounds,rounds<20?1U:0U);
	return rounds==20?0:EIO;
}

REGISTER_DRIVER_SELFTEST(block_info,"block-info","inventory reads during metadata I/O",block_info_selftest,SELFTEST_DEFAULT);
