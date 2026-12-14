/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmc-sd-selftest"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/signal.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include<kernel/storage/mmc.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>

typedef struct sd_test{
	mmc_host host;
	device dev;
	bool high_capacity,present,count_chunk_reads;
	uint64_t chunk_start,chunk_end;
	uint32_t last_arg;
	uint32_t bus_modes;
	mmc_timing timing;
	mmc_signal_voltage voltage;
	unsigned int width, block_length, reads, largest, clock, ios_voltage;
	unsigned switch_mode,voltage_switches,tuning_calls;
	unsigned fail_opcode;
	mmc_request*deferred_request;
	completion deferred_entered;
	unsigned defer_opcode,cancel_calls;
	bool spec3,tuning_fail,fail_voltage,defer_request;
}sd_test;

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static int sd_test_request(mmc_host*host,mmc_request*request){
	sd_test*test=container_of(host,sd_test,host);
	mmc_command*command=request->cmd;
	memzero(command->resp,sizeof(command->resp));
	if(test->defer_request||(test->defer_opcode&&command->opcode==test->defer_opcode)){
		if(request->data&&(request->data->flags&MMC_DATA_READ))
			memset(request->data->buf,0x5a,
				request->data->blocks*request->data->blksz);
		uintn_t flags=spinlock_lock_irqsave(&host->lock);
		test->deferred_request=request;
		spinlock_unlock_irqrestore(&host->lock,flags);
		complete(&test->deferred_entered);
		return 0;
	}
	if(test->fail_opcode&&command->opcode==test->fail_opcode){
		command->error=ETIMEDOUT;
		request->done(request);
		return 0;
	}
	switch(command->opcode){
	case 55:command->resp[0]=BIT(5);break;
	case 8:command->resp[0]=0x1aa;break;
	case 41:command->resp[0]=0x80ff8000U|(test->high_capacity?BIT(30):0);break;
	case 3:command->resp[0]=0x12340000;break;
	case 9:
		if(test->high_capacity)command->resp[0]=BIT(30),command->resp[2]=7U<<16;
		else command->resp[1]=(9U<<16)|63U,command->resp[2]=3U<<30;
		break;
	case 16:test->block_length=command->arg;break;
	case 51:
		if(request->data){
			uint8_t*scr=request->data->buf;
			memset(scr,0,request->data->blksz);
			scr[0]=test->spec3?0x02:0x01;
			if(test->spec3)scr[2]=0x80;
		}
		break;
	case 6:
		if(request->data){
			uint8_t*status=request->data->buf;
			memset(status,0,request->data->blksz);
			if(command->arg&BIT(31)){
				test->switch_mode=command->arg&0xfU;
				status[16]=test->switch_mode;
			}else status[13]=test->bus_modes;
		}
		break;
	case 17:case 18:
		test->last_arg=command->arg;
		if(request->data){
			mmc_data*data=request->data;
			uint64_t sector=test->high_capacity?command->arg:command->arg/512U;
			uintn_t flags=spinlock_lock_irqsave(&host->lock);
			if(test->count_chunk_reads&&(data->flags&MMC_DATA_READ)&&
			   sector>=test->chunk_start&&
			   sector<test->chunk_end){
				test->reads++;
				test->largest=MAX(test->largest,data->blocks);
			}
			spinlock_unlock_irqrestore(&host->lock,flags);
			if(host->max_req_size&&data->blocks*data->blksz>host->max_req_size)return E2BIG;
			for(unsigned i=0;i<data->blocks;i++)
				memset((uint8_t*)data->buf+i*512,(test->high_capacity?command->arg:command->arg/512)+i,512);
		}
		break;
	}
	request->done(request);
	return 0;
}

static int sd_test_cancel_request(mmc_host*host,mmc_request*request){
	sd_test*test=container_of(host,sd_test,host);
	mmc_request*deferred;
	uintn_t flags=spinlock_lock_irqsave(&host->lock);
	test->cancel_calls++;
	deferred=test->deferred_request;
	if(deferred==request)test->deferred_request=NULL;
	spinlock_unlock_irqrestore(&host->lock,flags);
	if(deferred!=request)return ENOENT;
	if(request->cmd)request->cmd->error=ETIMEDOUT;
	if(request->data)request->data->error=ETIMEDOUT;
	if(request->stop)request->stop->error=ETIMEDOUT;
	if(request->done)request->done(request);
	return 0;
}

static mmc_request*sd_test_take_deferred(sd_test*test){
	mmc_request*request;
	uintn_t flags=spinlock_lock_irqsave(&test->host.lock);
	request=test->deferred_request;
	test->deferred_request=NULL;
	spinlock_unlock_irqrestore(&test->host.lock,flags);
	return request;
}

static int sd_test_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	sd_test*test=container_of(host,sd_test,host);
	(void)clock,(void)power;
	test->width = width;
	test->clock = clock;
	test->ios_voltage = host->signal_voltage;
	return 0;
}

static int sd_test_timing(mmc_host*host,mmc_timing timing){
	container_of(host,sd_test,host)->timing=timing;
	return 0;
}

static int sd_test_tuning(mmc_host*host,uint32_t opcode){
	sd_test*test=container_of(host,sd_test,host);
	(void)opcode;
	test->tuning_calls++;
	return test->tuning_fail?EIO:0;
}

static int sd_test_voltage(mmc_host*host,mmc_signal_voltage voltage){
	sd_test*test=container_of(host,sd_test,host);
	test->voltage_switches++;
	if(voltage==MMC_SIGNAL_VOLTAGE_180&&test->fail_voltage)return EINVAL;
	test->voltage=voltage;
	return 0;
}

static int sd_test_cd(mmc_host*host){
	return container_of(host,sd_test,host)->present;
}

static gendisk*sd_test_find_disk(sd_test*test){
	char name[32];
	for(unsigned i=0;i<256;i++){
		gendisk*disk;
		snprintf(name,sizeof(name),"mmcblk%u",i);
		disk=blk_disk_get_by_name(name);
		if(disk&&disk->private==test->host.card->priv)return disk;
		if(disk)blk_disk_put(disk);
	}
	return NULL;
}

static int sd_test_detach(sd_test*test){
	gendisk*disk=test->host.card?sd_test_find_disk(test):NULL;
	unsigned active=0,openers=0,in_flight=0,queue_in_flight=0,queued=0,completed=0;
	bool registered,removing;
	int r;
	if(disk){
		blk_disk_probe_stop(disk);
		spinlock_lock(&disk->lifetime_lock);
		openers=disk->openers,in_flight=disk->in_flight;
		spinlock_unlock(&disk->lifetime_lock);
		spinlock_lock(&disk->queue->lock);
		queue_in_flight=disk->queue->in_flight;
		queued=disk->queue->head!=NULL;
		completed=disk->queue->completed_head!=NULL;
		spinlock_unlock(&disk->queue->lock);
		blk_disk_put(disk);
	}
	r=mmc_sd_detach(&test->host);
	if(!r||!disk)return r;
	spinlock_lock(&test->host.lock);
	registered=test->host.registered,removing=test->host.removing;
	active=test->host.active_requests;
	spinlock_unlock(&test->host.lock);
	log_debug("SD detach failed=%d registered=%u removing=%u host_active=%u openers=%u disk_in_flight=%u queue_in_flight=%u queued=%u completed=%u",
		r,registered,removing,active,openers,in_flight,queue_in_flight,
		queued,completed);
	return r;
}

static bool sd_test_remove_card(sd_test*test,const char*description){
	int r=sd_test_detach(test);
	bool removed=!r&&!test->host.card;
	check(removed,description);
	return removed;
}

static bool sd_test_stop_probe(sd_test*test){
	gendisk*disk=sd_test_find_disk(test);
	if(!disk)return false;
	blk_disk_probe_stop(disk);
	blk_disk_put(disk);
	return true;
}

static const mmc_host_ops sd_test_ops={
	.request=sd_test_request,.set_ios=sd_test_ios,.get_cd=sd_test_cd,
	.set_timing=sd_test_timing,.execute_tuning=sd_test_tuning,
	.set_signal_voltage=sd_test_voltage,.cancel_request=sd_test_cancel_request,
};

static void sd_test_chunks(sd_test*test,unsigned limit,unsigned expected){
	uint8_t*buffer=malloc(20*512);
	gendisk*disk;
	unsigned reads,largest;
	uintn_t flags;
	if(!buffer){check(false,"allocate split SD read buffer");return;}
	disk=sd_test_find_disk(test);
	check(disk!=NULL,"find the test card's published disk");
	if(disk){
		blk_disk_probe_stop(disk);
		bio_vec vecs[]={
			{.data=buffer,.len=700},
			{.data=buffer+700,.len=3900},
			{.data=buffer+4600,.len=5640},
		};
		bio request={.disk=disk,.op=BIO_READ,.sector=20,.bytes=20*512,.vecs=vecs,.vec_count=3};
		test->host.max_req_size=limit;
		flags=spinlock_lock_irqsave(&test->host.lock);
		test->reads=test->largest=0;
		test->chunk_start=20,test->chunk_end=40;
		test->count_chunk_reads=true;
		spinlock_unlock_irqrestore(&test->host.lock,flags);
		memset(buffer,0xff,20*512);
		int r=submit_bio_wait(&request);
		flags=spinlock_lock_irqsave(&test->host.lock);
		test->count_chunk_reads=false;
		reads=test->reads,largest=test->largest;
		spinlock_unlock_irqrestore(&test->host.lock,flags);
		log_debug("split read limit=%u requests=%u largest=%u",
			limit,reads,largest);
		if(r||request.status||reads!=expected||largest>(limit?limit/512:64))
			log_error("split read fixture status=%d bio=%d reads=%u expected=%u largest=%u limit=%u",
				r,request.status,reads,expected,largest,limit);
		check(!r&&!request.status&&reads==expected&&largest<=(limit?limit/512:64),
			"split reads at the host request-size limit");
		bool correct=true;
		for(unsigned i=0;i<20*512;i++)if(buffer[i]!=(uint8_t)(20+i/512)){correct=false;break;}
		check(correct,"copy multiple SD chunks across unaligned bio vectors");
		blk_disk_put(disk);
	}
	free(buffer);
}

typedef struct sd_queue_teardown{
	sd_test*test;
	gendisk*disk;
	completion endio_entered,endio_release;
	completion detach_started,detach_done;
	int detach_result;
}sd_queue_teardown;

static void sd_test_hold_endio(bio*request){
	sd_queue_teardown*state=request->private;
	complete(&state->endio_entered);
	while(wait_for_completion(&state->endio_release))task_yield();
}

static int sd_test_detach_worker(void*context){
	sd_queue_teardown*state=context;
	complete(&state->detach_started);
	state->detach_result=sd_test_detach(state->test);
	complete(&state->detach_done);
	return 0;
}

typedef struct sd_wait_fixture{
	sd_test*test;
	completion done;
	bool block_io;
	uint8_t data[512];
	int result;
}sd_wait_fixture;

static int sd_test_blocking_command(void*context){
	sd_wait_fixture*fixture=context;
	if(fixture->block_io)
		fixture->result=mmc_read_blocks(fixture->test->host.card,0,1,fixture->data);
	else{
		mmc_command command={.opcode=13,.flags=MMC_RSP_PRESENT};
		fixture->result=mmc_send_cmd(&fixture->test->host,&command,NULL);
	}
	complete(&fixture->done);
	return 0;
}

static void sd_test_uninterruptible_request_wait(sd_test*test,bool block_io){
	sd_wait_fixture fixture={.test=test,.result=EINPROGRESS};
	task*worker=NULL;
	bool started=false;
	int code;
	fixture.block_io=block_io;
	completion_init(&fixture.done,"sd-request-wait-done");
	completion_init(&test->deferred_entered,"sd-request-deferred-entered");
	test->deferred_request=NULL,test->defer_request=true;
	worker=task_create_kernel_ex("sd-request-wait",sd_test_blocking_command,
		&fixture,TASK_PRIORITY_DEFAULT,false);
	check(worker!=NULL,"create a signal-interrupted MMC request waiter");
	if(!worker)goto out;
	worker->signals=signal_state_new();
	if(!worker->signals){
		check(false,"start the MMC request waiter");
		task_free(worker),worker=NULL;
		goto out;
	}
	if(task_start(worker)){
		check(false,"start the MMC request waiter");
		task_free(worker),worker=NULL;
		goto out;
	}
	started=true;
	while(wait_for_completion(&test->deferred_entered)!=0)task_yield();
	check(!signal_send(worker,SIGUSR1,SI_KERNEL,0),
		"signal the caller while its request remains owned by the host");
	check(wait_for_completion_timeout(&fixture.done,50)==ETIMEDOUT,
		"an accepted MMC request cannot return on signal before completion");
	if(test->deferred_request){
		mmc_request*request=sd_test_take_deferred(test);
		if(request&&request->done)
		request->done(request);
	}
	while(wait_for_completion(&fixture.done)!=0)task_yield();
	check(!task_join(worker,&code)&&!code&&!fixture.result&&
		(!block_io||fixture.data[0]==0x5a),
		"MMC request storage remains live through the host callback");
	worker=NULL,started=false;
out:
	if(test->deferred_request){
		mmc_request*request=sd_test_take_deferred(test);
		if(request&&request->done)
		request->done(request);
	}
	if(worker&&started)task_join(worker,&code);
	else if(worker)task_free(worker);
	test->defer_request=false;
}

typedef struct sd_lost_completion{
	sd_test*test;
	mmc_card*card;
	completion worker_done,watchdog_done;
	int result;
	bool released_by_watchdog;
}sd_lost_completion;

static int sd_lost_completion_worker(void*data){
	sd_lost_completion*fixture=data;
	fixture->result=mmc_sd_identify(fixture->card);
	complete(&fixture->worker_done);
	return 0;
}

static int sd_lost_completion_watchdog(void*data){
	sd_lost_completion*fixture=data;
	sd_test*test=fixture->test;
	mmc_request*request=NULL;
	uintn_t flags;
	task_msleep(100);
	flags=spinlock_lock_irqsave(&test->host.lock);
	if(test->deferred_request){
		request=test->deferred_request;
		test->deferred_request=NULL;
		fixture->released_by_watchdog=true;
	}
	spinlock_unlock_irqrestore(&test->host.lock,flags);
	if(request){
		if(request->cmd)request->cmd->error=EIO;
		if(request->data)request->data->error=EIO;
		if(request->stop)request->stop->error=EIO;
		if(request->done)request->done(request);
	}
	complete(&fixture->watchdog_done);
	return 0;
}

static void sd_test_lost_completion(sd_test*test){
	sd_lost_completion fixture={.test=test};
	task*worker=NULL,*watchdog=NULL;
	bool worker_started=false,watchdog_started=false;
	int worker_code=0,watchdog_code=0;
	fixture.card=mmc_alloc_card(&test->host);
	if(!fixture.card){
		check(false,"allocate the lost-completion SD card");
		return;
	}
	completion_init(&fixture.worker_done,"sd-lost-worker-done");
	completion_init(&fixture.watchdog_done,"sd-lost-watchdog-done");
	test->deferred_request=NULL,test->defer_opcode=2,test->cancel_calls=0;
	mmc_test_set_request_timeout_ms(20);
	worker=task_create_kernel_ex("sd-lost-worker",sd_lost_completion_worker,
		&fixture,TASK_PRIORITY_DEFAULT,false);
	watchdog=task_create_kernel_ex("sd-lost-watchdog",sd_lost_completion_watchdog,
		&fixture,TASK_PRIORITY_DEFAULT,false);
	if(watchdog)watchdog_started=!task_start(watchdog);
	if(watchdog_started&&worker)worker_started=!task_start(worker);
	if(!watchdog_started||!worker_started){
		check(false,"start the lost-completion SD fixture");
		goto out;
	}
	check(!wait_for_completion_timeout(&fixture.worker_done,1000)&&
		fixture.result==ETIMEDOUT&&test->cancel_calls==1&&
		!test->deferred_request&&!fixture.released_by_watchdog,
		"a lost SD command wait times out through cancel_request");
	check(!wait_for_completion_timeout(&fixture.watchdog_done,1000),
		"finish the lost-completion watchdog after the cancelled command");
out:
	if(test->deferred_request){
		mmc_request*request=sd_test_take_deferred(test);
		if(request&&request->done)request->done(request);
	}
	if(worker_started)check(!task_join(worker,&worker_code)&&!worker_code,
		"join the lost-completion SD worker");
	else if(worker)task_free(worker);
	if(watchdog_started)check(!task_join(watchdog,&watchdog_code)&&!watchdog_code,
		"join the lost-completion SD watchdog");
	else if(watchdog)task_free(watchdog);
	test->defer_opcode=0;
	mmc_test_set_request_timeout_ms(0);
	mmc_free_card(fixture.card);
}

static void sd_test_queue_teardown(sd_test*test){
	uint8_t buffer[512];
	bio_vec vec={.data=buffer,.len=sizeof(buffer)};
	sd_queue_teardown state={.test=test};
	bio*request=zalloc(sizeof(*request));
	task*worker=NULL;
	int code=0,r;
	bool submitted=false;
	if(!request){
		check(false,"allocate the SD queue teardown fixture");
		return;
	}
	state.disk=sd_test_find_disk(test);
	check(state.disk!=NULL,"find the SD disk for queue teardown race");
	if(!state.disk)goto out;
	completion_init(&state.endio_entered,"sd-queue-endio-entered");
	completion_init(&state.endio_release,"sd-queue-endio-release");
	completion_init(&state.detach_started,"sd-queue-detach-started");
	completion_init(&state.detach_done,"sd-queue-detach-done");
	*request=(bio){
		.disk=state.disk,.op=BIO_READ,.sector=40,.bytes=sizeof(buffer),
		.vecs=&vec,.vec_count=1,.end_io=sd_test_hold_endio,.private=&state,
	};
	blk_disk_put(state.disk);
	r=submit_bio(request);
	check(!r,"queue an SD read before releasing its queue worker");
	if(r)goto detach;
	submitted=true;
	check(!selftest_wait_completion(&state.endio_entered),
		"hold the request-queue worker after bio lifetime drains");
	worker=task_create_kernel_ex("sd-queue-detach",sd_test_detach_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	check(worker!=NULL,"create a concurrent SD detach caller");
	if(!worker)goto release;
	if(task_start(worker)){
		check(false,"start the concurrent SD detach caller");
		task_free(worker),worker=NULL;
		goto release;
	}
	(void)wait_for_completion(&state.detach_started);
	int detached=wait_for_completion_timeout(&state.detach_done,100)==0;
	check(detached&&state.detach_result==EBUSY,
		"detach reports EBUSY while the request callback is active");
release:
	complete_all(&state.endio_release);
	if(worker){
		check(!task_join(worker,&code)&&!code,
			"join the SD detach caller with an active request");
		worker=NULL;
	}
	if(submitted)while(wait_for_completion(&request->done)!=0)task_yield();
	if (state.disk->queue && state.disk->queue->work.wq)
		flush_work(&state.disk->queue->work);
	state.detach_result=sd_test_detach(test);
	check(!state.detach_result&&!test->host.card,
		"detach succeeds after the request callback drains");
	free(request);
	return;
detach:
	(void)sd_test_detach(test);
out:
	free(request);
}

static int mmc_sd_selftest(void){
	static sd_test test;
	static char blob[256];
	static fdt tree;
	uint8_t buffer[512];
	int r;
	passed=failed=0;
	if(test.host.registered||test.host.card){
		check(false,"previous SD fixture teardown completed");
		goto done;
	}
	memzero(&test,sizeof(test));
	test.host=(mmc_host){
		.name="mmc-sd-selftest",.ops=&sd_test_ops,
		.f_min=400000,.f_max=50000000,.max_req_size=32768,
		.max_blk_size=512,.max_blk_count=64,.bus_width=4,
	};
	strlcpy(test.dev.id,"mmc-sd-selftest",sizeof(test.dev.id));
	tree=blob;
	if(fdt_create_empty_tree(blob,sizeof(blob))){check(false,"create native SD firmware bindings");goto done;}
	test.dev.of=(of_node){.fdt=&tree,.node=0};
	test.host.dev=&test.dev;
	check(!(r=mmc_add_host(&test.host)),"register a native SD host");
	if(r)goto done;
	sd_test_uninterruptible_request_wait(&test,false);
	sd_test_lost_completion(&test);
	check(mmc_sd_attach(&test.host)==ENOMEDIUM&&!test.host.card,
		"an empty removable slot does not publish storage");
	test.present=true,test.high_capacity=true;
	test.host.max_req_size=511;
	check(mmc_sd_attach(&test.host)==EINVAL&&!test.host.card,"reject a request-size limit smaller than one sector");
	test.host.max_req_size=4096,test.host.max_blk_count=0;
	check(mmc_sd_attach(&test.host)==EINVAL&&!test.host.card,"reject a zero block-count limit");
	test.host.max_blk_count=64;
	test.fail_opcode=55;
	check(mmc_sd_attach(&test.host)==ENOMEDIUM&&test.host.registered&&!test.host.card,
		"an empty slot that never answers identification is not an error");
	test.fail_opcode=2;
	check(mmc_sd_attach(&test.host)==ETIMEDOUT&&test.host.registered&&!test.host.card,
		"a card failing after identification leaves the host available and reports the error");
	test.fail_opcode=0;
	check(!(r=mmc_sd_attach(&test.host)),"discover SDHC storage through the MMC host API");
	if(!r){
		check(sd_test_stop_probe(&test),
			"stop the SDHC block probe before direct command checks");
		sd_test_uninterruptible_request_wait(&test, true);
		check(test.host.card->capacity==8192&&!test.host.card->byte_addressed&&test.width==4,
			"decode SDHC capacity and select the supported bus width");
		check(!mmc_read_blocks(test.host.card,2,1,buffer)&&test.last_arg==2,
			"SDHC reads use block addresses");
		check(mmc_write_blocks(test.host.card,2,1,buffer)==EROFS,
			"native SD firmware storage rejects writes");
		sd_test_chunks(&test,4096,3);
		sd_test_chunks(&test,0,1);
		sd_test_queue_teardown(&test);
		if(!sd_test_remove_card(&test,"remove native SD storage"))goto cleanup;
	}
	test.high_capacity=false;
	check(!(r=mmc_sd_attach(&test.host)),"discover a card using the original CSD layout");
	if(!r){
		check(sd_test_stop_probe(&test),
			"stop the SDSC block probe before direct command checks");
		check(test.host.card->capacity==1024&&test.host.card->byte_addressed&&test.block_length==512,
			"decode SDSC geometry and set its block length");
		check(!mmc_read_blocks(test.host.card,2,1,buffer)&&test.last_arg==1024,
			"SDSC reads convert sectors to byte addresses");
		if(!sd_test_remove_card(&test,"remove SDSC storage"))goto cleanup;
	}
	test.host.f_max=208000000;
	test.host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_SD_HIGHSPEED|
		MMC_CAP_UHS_SDR104|MMC_CAP_UHS_SDR50|
		MMC_CAP_UHS_SDR12|MMC_CAP_UHS_SDR25;
	test.bus_modes=BIT(1);
	test.switch_mode=0xff,test.timing=MMC_TIMING_LEGACY;
	test.voltage=MMC_SIGNAL_VOLTAGE_330,test.clock=0;
	check(!(r=mmc_sd_attach(&test.host)),"attach a high-speed capable card");
	if(!r){
		check(test.switch_mode==1&&test.timing==MMC_TIMING_SD_HS&&
			test.clock==50000000&&test.voltage==MMC_SIGNAL_VOLTAGE_330,
			"CMD6 selects 50 MHz high-speed timing without a voltage switch");
		if(!sd_test_remove_card(&test,"remove the high-speed card"))goto cleanup;
	}
	test.bus_modes=BIT(1)|BIT(3),test.spec3=true;
	test.switch_mode=0xff,test.timing=MMC_TIMING_LEGACY;
	test.voltage=MMC_SIGNAL_VOLTAGE_330,test.tuning_calls=0;
	check(!(r=mmc_sd_attach(&test.host)),"attach a UHS SDR104 card");
	if(!r){
		check(test.switch_mode==3&&test.timing==MMC_TIMING_UHS_SDR104&&
			test.clock==208000000&&test.voltage==MMC_SIGNAL_VOLTAGE_180&&
			test.tuning_calls==1,
			"UHS negotiation switches to 1.8 V, SDR104 and tunes once");
		if(!sd_test_remove_card(&test,"remove the SDR104 card"))goto cleanup;
	}
	test.tuning_fail=true,test.switch_mode=0xff;
	test.timing=MMC_TIMING_UHS_SDR104,test.tuning_calls=0;
	check(!(r=mmc_sd_attach(&test.host)),"attach when tuning will fail");
	if(!r){
		check(test.timing == MMC_TIMING_LEGACY &&
		      test.clock == 25000000 && test.width == 4 &&
		      test.voltage == MMC_SIGNAL_VOLTAGE_330 &&
		      test.ios_voltage == MMC_SIGNAL_VOLTAGE_330,
			"tuning failure returns the card to 25 MHz, 4-bit, 3.3 V");
		check(!mmc_read_blocks(test.host.card,2,1,buffer),
			"the fallback card remains readable");
		if(!sd_test_remove_card(&test,"remove the fallback card"))goto cleanup;
	}
	test.tuning_fail=false,test.fail_voltage=true,test.switch_mode=0xff;
	test.timing=MMC_TIMING_UHS_SDR104,test.tuning_calls=0;
	check(!(r=mmc_sd_attach(&test.host)),"attach when the 1.8 V switch fails");
	if(!r){
		check(test.timing == MMC_TIMING_LEGACY &&
		      test.clock == 25000000 && test.width == 4 &&
		      test.voltage == MMC_SIGNAL_VOLTAGE_330 &&
		      test.ios_voltage == MMC_SIGNAL_VOLTAGE_330 &&
			test.tuning_calls==0,
			"a failed voltage switch keeps 25 MHz, 4-bit, 3.3 V");
		if(!sd_test_remove_card(&test,"remove the voltage-fallback card"))goto cleanup;
	}
	test.fail_voltage=false;
cleanup:
	if(test.host.card)
		(void)sd_test_remove_card(&test,"retry SD card teardown after a failure");
	check(!mmc_remove_host(&test.host),"release the native SD host");
done:
	log_info("=== mmc SD self test done: %zu passed, %zu failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mmc_sd,"mmc-sd","native SD storage",mmc_sd_selftest,SELFTEST_DEFAULT);
