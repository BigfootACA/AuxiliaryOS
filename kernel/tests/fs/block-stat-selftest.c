/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "block-stat-selftest"
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/soc/cpu.h>
#include<kernel/fs/sysfs.h>
#include<kernel/mm/writeback.h>
#include<kernel/ipc/ipcbus.h>
#include"../../drivers/storage/block/block-partition-private.h"
#include<stdio.h>
#include<stdlib.h>

static unsigned passed,failed;

enum{STAT_FIELDS=17,DISKSTATS_SIZE=8192};

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static bool parse_values(
	const char*text,unsigned long long*values,unsigned count
){
	char*end;
	for(unsigned index=0;index<count;index++){
		while(*text==' '||*text=='\t')text++;
		if(*text<'0'||*text>'9')return false;
		values[index]=strtoull(text,&end,10);
		if(end==text)return false;
		text=end;
		if(index+1<count&&*text!=' '&&*text!='\t')return false;
	}
	while(*text==' '||*text=='\t')text++;
	return *text=='\n';
}

static bool parse_stat(const char*path,unsigned long long values[17]){
	file*fo=NULL;
	char text[512]={0};
	size_t done=0;
	bool ok=false;
	if(file_open(NULL,&fo,path,FILE_READ))return false;
	if(file_read(fo,text,sizeof(text)-1,&done)||done==sizeof(text)-1)goto out;
	text[done]=0;
	ok=parse_values(text,values,17);
out:
	file_unref(fo);
	return ok;
}

static bool read_small_text(const char*path,char*text,size_t size){
	file*fo=NULL;
	size_t done=0;
	bool ok=!file_open(NULL,&fo,path,FILE_READ)&&
		!file_read(fo,text,size-1,&done);
	if(fo)file_unref(fo);
	if(!ok)return false;
	text[done]=0;
	return true;
}

static bool parse_diskstats_row(
	const char*text,const char*name,unsigned long long values[17]
){
	const char*line=text,*end;
	while(*line){
		char*at=(char*)line,*number_end;
		for(unsigned index=0;index<2;index++){
			while(*at==' '||*at=='\t')at++;
			(void)strtoull(at,&number_end,10);
			if(number_end==at)return false;
			at=number_end;
			if(*at!=' '&&*at!='\t')return false;
		}
		while(*at==' '||*at=='\t')at++;
		end=at;
		while(*end&&*end!='\n'&&*end!=' '&&*end!='\t')end++;
		if((size_t)(end-at)==strlen(name)&&!memcmp(at,name,end-at)){
			if(*end!=' '&&*end!='\t')return false;
			end++;
			while(*end==' '||*end=='\t')end++;
			return parse_values(end,values,STAT_FIELDS);
		}
		line=end;
		while(*line&&*line++!='\n');
	}
	return false;
}

typedef struct timing_fixture{
	gendisk*disk;
	const block_device_operations*backend;
	completion read_started,write_started,flush_started,discard_started,
		release_read,release_write,release_flush,release_discard;
	uint8_t read_buffer[BLOCK_SECTOR_SIZE],write_buffer[BLOCK_SECTOR_SIZE];
}timing_fixture;

static timing_fixture*timing;

static task*start_worker(const char*name,runnable_t*entry,void*arg){
	task*worker=task_create_kernel_ex(name,entry,arg,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

static int timed_wait(completion*started,completion*release){
	complete(started);
	if(wait_for_completion_timeout(release,5000))return ETIMEDOUT;
	return 0;
}

static int timed_submit(gendisk*disk,bio*request){
	completion*started;
	completion*release;
	int r;
	switch(request->op){
	case BIO_READ:started=&timing->read_started,release=&timing->release_read;break;
	case BIO_WRITE:started=&timing->write_started,release=&timing->release_write;break;
	case BIO_DISCARD:case BIO_SECURE_ERASE:
		started=&timing->discard_started,release=&timing->release_discard;break;
	default:started=&timing->flush_started,release=&timing->release_flush;break;
	}
	if((r=timed_wait(started,release)))return r;
	return timing->backend->submit(disk,request);
}

static int timed_flush(gendisk*disk){
	int r;
	if((r=timed_wait(&timing->flush_started,&timing->release_flush)))return r;
	return timing->backend->flush?timing->backend->flush(disk):0;
}

static const block_device_operations timed_ops={
	.submit=timed_submit,
	.flush=timed_flush,
};

enum{ASYNC_BIOS=5,ASYNC_DEPTH=4};

typedef struct async_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	completion dispatched,finished;
	bio*requests[ASYNC_BIOS];
	unsigned submitted,finished_count,active,max_active,errors;
}async_fixture;

static int async_submit(gendisk*disk,bio*request){
	async_fixture*fixture=disk?disk->private:NULL;
	uintn_t flags;
	if(!fixture)return EINVAL;
	/* The registry probes a new disk for a filesystem; count only our writes. */
	if(request->op!=BIO_WRITE)return EIO;
	flags=spinlock_lock_irqsave(&fixture->lock);
	if(fixture->submitted>=ASYNC_BIOS){
		spinlock_unlock_irqrestore(&fixture->lock,flags);
		return ENOSPC;
	}
	fixture->requests[fixture->submitted++]=request;
	fixture->active++;
	fixture->max_active=MAX(fixture->max_active,fixture->active);
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	complete(&fixture->dispatched);
	return 0;
}

static void async_end_io(bio*request){
	async_fixture*fixture=request?request->private:NULL;
	uintn_t flags;
	if(!fixture)return;
	flags=spinlock_lock_irqsave(&fixture->lock);
	if(fixture->active)fixture->active--;
	if(request->status)fixture->errors++;
	fixture->finished_count++;
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	complete(&fixture->finished);
}

static const block_device_operations async_ops={.submit=async_submit};

static void test_async_queue(void){
	async_fixture*fixture=zalloc(sizeof(*fixture));
	uint8_t*data=zalloc(ASYNC_BIOS*BLOCK_SECTOR_SIZE);
	bio_vec*vectors=zalloc(sizeof(*vectors)*ASYNC_BIOS);
	bio*bios=zalloc(sizeof(*bios)*ASYNC_BIOS);
	bool published=false;
	int r;
	if(!check(fixture&&data&&vectors&&bios,"allocate asynchronous queue fixture"))goto out;
	spinlock_init(&fixture->lock);
	completion_init(&fixture->dispatched,"block-async-dispatched");
	completion_init(&fixture->finished,"block-async-finished");
	blk_queue_init(&fixture->queue);
	fixture->queue.queue_depth=ASYNC_DEPTH;
	strlcpy(fixture->disk.name,"async-block-stat-selftest",sizeof(fixture->disk.name));
	fixture->disk.dev=makedev(240,145),fixture->disk.capacity=ASYNC_BIOS;
	fixture->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	fixture->disk.queue=&fixture->queue,fixture->disk.ops=&async_ops;
	fixture->disk.private=fixture,fixture->disk.no_partition_scan=true;
	r=add_disk(&fixture->disk);
	if(!check(!r,"publish an asynchronous queue-depth fixture"))goto out;
	published=true;
	for(unsigned i=0;i<ASYNC_BIOS;i++){
		vectors[i]=(bio_vec){.data=data+i*BLOCK_SECTOR_SIZE,.len=BLOCK_SECTOR_SIZE};
		bios[i]=(bio){
			.disk=&fixture->disk,.sector=i,.op=BIO_WRITE,
			.vecs=&vectors[i],.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
			.end_io=async_end_io,.private=fixture,
		};
		check(!submit_bio(&bios[i]),"accept an asynchronous block request");
	}
	for(unsigned i=0;i<ASYNC_DEPTH;i++)
		check(!wait_for_completion_timeout(&fixture->dispatched,5000),
			"dispatch requests up to the queue depth");
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	check(fixture->submitted==ASYNC_DEPTH&&fixture->max_active==ASYNC_DEPTH,
		"the driver holds several requests in flight");
	bio*first=fixture->requests[0];
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	if(first)bio_endio(first,0);
	check(!wait_for_completion_timeout(&fixture->dispatched,5000),
		"dispatch a queued request after one asynchronous completion");
	for(unsigned i=1;i<ASYNC_BIOS;i++){
		flags=spinlock_lock_irqsave(&fixture->lock);
		bio*request=fixture->requests[i];
		spinlock_unlock_irqrestore(&fixture->lock,flags);
		if(request)bio_endio(request,0);
	}
	for(unsigned i=0;i<ASYNC_BIOS;i++)
		check(!wait_for_completion_timeout(&fixture->finished,5000),
			"deliver every asynchronous completion");
	flags=spinlock_lock_irqsave(&fixture->lock);
	check(fixture->finished_count==ASYNC_BIOS&&!fixture->active&&!fixture->errors,
		"completion status and in-flight accounting return to idle");
	spinlock_unlock_irqrestore(&fixture->lock,flags);
out:
	if(published)check(!del_disk(&fixture->disk),"remove the asynchronous queue-depth fixture");
	free(bios),free(vectors),free(data),free(fixture);
}

static void test_page_vectors(gendisk*disk){
	page*p=alloc_page();
	uint8_t*data=p?page_to_virt(p):NULL;
	bio_vec vector={.page=p,.offset=128,.len=BLOCK_SECTOR_SIZE};
	bio request={
		.disk=disk,.sector=disk->capacity-1U,.op=BIO_WRITE,
		.vecs=&vector,.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
	};
	if(!check(p!=NULL,"allocate a page-backed BIO vector"))return;
	for(size_t i=0;i<BLOCK_SECTOR_SIZE;i++)data[vector.offset+i]=(uint8_t)(i^0x5a);
	check(!submit_bio_wait(&request),"write a sector from a page-backed BIO vector");
	memzero(data+vector.offset,vector.len);
	request.op=BIO_READ;
	check(!submit_bio_wait(&request)&&data[vector.offset]==0x5a&&
		data[vector.offset+BLOCK_SECTOR_SIZE-1U]==
		(uint8_t)((BLOCK_SECTOR_SIZE-1U)^0x5a),
		"read into an offset page-backed BIO vector");
	free_page(p);
}

static void test_queue_limits(gendisk*disk){
	queue_limits saved=disk->queue->limits;
	uint8_t data[2*BLOCK_SECTOR_SIZE]={0};
	bio_vec vectors[]={
		{.data=data,.len=BLOCK_SECTOR_SIZE/2U},
		{.data=data+BLOCK_SECTOR_SIZE/2U,.len=BLOCK_SECTOR_SIZE/2U},
	};
	bio request={
		.disk=disk,.sector=0,.op=BIO_READ,.vecs=vectors,.vec_count=2,
		.bytes=BLOCK_SECTOR_SIZE,
	};
	disk->queue->limits.max_segments=1;
	check(submit_bio_wait(&request)==E2BIG,
		"reject a BIO that exceeds the queue segment limit");
	disk->queue->limits=saved;
	vectors[0].len=BLOCK_SECTOR_SIZE;
	request=(bio){
		.disk=disk,.sector=0,.op=BIO_READ,
		.vecs=vectors,.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
	};
	disk->queue->limits.max_segment_size=BLOCK_SECTOR_SIZE/2U;
	check(submit_bio_wait(&request)==E2BIG,
		"reject a BIO vector that exceeds the segment size limit");
	disk->queue->limits=saved;
	request.vecs=vectors,request.vec_count=1,request.bytes=2U*BLOCK_SECTOR_SIZE;
	vectors[0].len=2U*BLOCK_SECTOR_SIZE;
	disk->queue->limits.max_sectors=1;
	check(submit_bio_wait(&request)==E2BIG,
		"reject a BIO that exceeds the queue sector limit");
	disk->queue->limits=saved;
}

static void test_plug_merge(gendisk*disk){
	enum{PLUG_BIOS=256,PLUG_BYTES=4096};
	blk_plug plug;
	blk_stat_summary before,after;
	queue_limits saved=disk->queue->limits;
	uint8_t*front_data,*front_read;
	bio_vec front_vectors[2];
	bio front_bios[2];
	blk_plug front_plug;
	bio_vec*vectors=calloc(PLUG_BIOS,sizeof(*vectors));
	bio*bios=calloc(PLUG_BIOS,sizeof(*bios));
	uint8_t*data=malloc(PLUG_BIOS*PLUG_BYTES);
	char path[FILE_NAME_MAX+32],line[32]={0};
	file*attribute=NULL;
	size_t done=0;
	unsigned submitted=0,front_submitted=0;
	int r;
	if(!check(vectors&&bios&&data,"allocate adjacent-write plug fixture"))goto out;
	front_data=data,front_read=data+2U*PLUG_BYTES;
	snprintf(path,sizeof(path),"/sys/block/%s/queue/scheduler",disk->name);
	if(!check(!file_open(NULL,&attribute,path,FILE_READ),
		"publish the block scheduler attribute"))goto out;
	check(!file_read(attribute,line,sizeof(line)-1,&done)&&
		!strcmp(line,"[none] mq-deadline\n"),
		"the default scheduler is none");
	file_unref(attribute),attribute=NULL;
	if(!check(!file_open(NULL,&attribute,path,FILE_WRITE),
		"open the block scheduler for writing"))goto out;
	done=0;
	check(!file_write(attribute,"mq-deadline\n",12,&done)&&done==12,
		"select mq-deadline through sysfs");
	file_unref(attribute),attribute=NULL;
	if(!check(!file_open(NULL,&attribute,path,FILE_READ),
		"reopen the block scheduler for reading"))goto out;
	memzero(line,sizeof(line)),done=0;
	check(!file_read(attribute,line,sizeof(line)-1,&done)&&
		!strcmp(line,"none [mq-deadline]\n"),
		"sysfs reports the selected scheduler");
	file_unref(attribute),attribute=NULL;
	if(!check(!file_open(NULL,&attribute,path,FILE_WRITE),
		"reopen the scheduler for restoration"))goto out;
	done=0;
	check(!file_write(attribute,"none\n",5,&done)&&done==5,
		"restore the none scheduler through sysfs");
	file_unref(attribute),attribute=NULL;
	disk->queue->limits.max_segments=128;
	blk_disk_stats_get(disk,&before);
	blk_start_plug(&plug);
	for(unsigned i=0;i<PLUG_BIOS;i++){
		vectors[i]=(bio_vec){.data=data+(size_t)i*PLUG_BYTES,.len=PLUG_BYTES};
		bios[i]=(bio){
			.disk=disk,.sector=(sector_t)i*(PLUG_BYTES/BLOCK_SECTOR_SIZE),
			.op=BIO_WRITE,.vecs=&vectors[i],.vec_count=1,.bytes=PLUG_BYTES,
		};
		r=submit_bio(&bios[i]);
		if(r)break;
		submitted++;
	}
	blk_finish_plug(&plug);
	for(unsigned i=0;i<submitted;i++)
		while(wait_for_completion(&bios[i].done)!=0)task_yield();
	disk->queue->limits=saved;
	blk_disk_stats_get(disk,&after);
	check(submitted==PLUG_BIOS,"accept all adjacent writes in one plug");
	check(after.write_merges>before.write_merges,
		"adjacent writes increment the disk merge counter");
	check(after.writes-before.writes<=8,
		"256 adjacent writes dispatch at most eight merged requests");
	before=after;
	memset(front_data,0x3c,PLUG_BYTES);
	memset(front_data+PLUG_BYTES,0xc3,PLUG_BYTES);
	front_vectors[0]=(bio_vec){.data=front_data+PLUG_BYTES,.len=PLUG_BYTES};
	front_vectors[1]=(bio_vec){.data=front_data,.len=PLUG_BYTES};
	front_bios[0]=(bio){
		.disk=disk,.sector=PLUG_BYTES/BLOCK_SECTOR_SIZE,.op=BIO_WRITE,
		.vecs=&front_vectors[0],.vec_count=1,.bytes=PLUG_BYTES,
	};
	front_bios[1]=(bio){
		.disk=disk,.sector=0,.op=BIO_WRITE,
		.vecs=&front_vectors[1],.vec_count=1,.bytes=PLUG_BYTES,
	};
	blk_start_plug(&front_plug);
	r=submit_bio(&front_bios[0]);
	if(!r)front_submitted++;
	if(!r){
		r=submit_bio(&front_bios[1]);
		if(!r)front_submitted++;
	}
	check(front_submitted==2,"accept writes that require a front merge");
	blk_finish_plug(&front_plug);
	for(unsigned i=0;i<front_submitted;i++)
		while(wait_for_completion(&front_bios[i].done)!=0)task_yield();
	if(front_submitted==2){
		blk_disk_stats_get(disk,&after);
		check(after.write_merges==before.write_merges+1,
			"adjacent front writes merge inside a plug");
		check(!blk_read(disk,0,front_read,2U*PLUG_BYTES)&&
			!memcmp(front_read,front_data,2U*PLUG_BYTES),
			"front merge preserves the sector and vector order");
	}
out:
	if(attribute)file_unref(attribute);
	disk->queue->limits=saved;
	free(data),free(bios),free(vectors);
}

enum{BLK_TRACE_EVENTS=8};

typedef struct blk_trace_fixture{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	char events[BLK_TRACE_EVENTS];
	unsigned opfs[BLK_TRACE_EVENTS],count;
	int flush_status;
}blk_trace_fixture;

static void blk_trace_event(blk_trace_fixture*fixture,char event,unsigned opf){
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	if(fixture->count<BLK_TRACE_EVENTS){
		fixture->events[fixture->count]=event;
		fixture->opfs[fixture->count++]=opf;
	}
	spinlock_unlock_irqrestore(&fixture->lock,flags);
}

static void blk_trace_clear(blk_trace_fixture*fixture){
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	fixture->count=0;
	memzero(fixture->events,sizeof(fixture->events));
	memzero(fixture->opfs,sizeof(fixture->opfs));
	spinlock_unlock_irqrestore(&fixture->lock,flags);
}

static bool blk_trace_matches(
	blk_trace_fixture*fixture,const char*events,unsigned write_opf
){
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	size_t length=strlen(events);
	bool matches=fixture->count==length;
	for(size_t i=0;i<length&&matches;i++)
		matches=fixture->events[i]==events[i]&&
			(events[i]!='W'||fixture->opfs[i]==write_opf);
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	return matches;
}

static void blk_trace_set_flush_status(blk_trace_fixture*fixture,int status){
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	fixture->flush_status=status;
	spinlock_unlock_irqrestore(&fixture->lock,flags);
}

static int blk_trace_submit(gendisk*disk,bio*request){
	blk_trace_fixture*fixture=disk?disk->private:NULL;
	if(!fixture)return EINVAL;
	blk_trace_event(fixture,request->op==BIO_WRITE?'W':'R',request->opf);
	bio_endio(request,0);
	return 0;
}

static int blk_trace_flush(gendisk*disk){
	blk_trace_fixture*fixture=disk?disk->private:NULL;
	int status;
	uintn_t flags;
	if(!fixture)return EINVAL;
	blk_trace_event(fixture,'F',0);
	flags=spinlock_lock_irqsave(&fixture->lock);
	status=fixture->flush_status;
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	return status;
}

static const block_device_operations blk_trace_ops={
	.submit=blk_trace_submit,.flush=blk_trace_flush,
};

static void test_request_flags(void){
	blk_trace_fixture*fixture=zalloc(sizeof(*fixture));
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	bool published=false;
	int r;
	if(!check(fixture!=NULL,"allocate flush and FUA fixture"))return;
	spinlock_init(&fixture->lock);
	blk_queue_init(&fixture->queue);
	fixture->disk.dev=makedev(244,0),fixture->disk.capacity=16;
	fixture->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	fixture->disk.queue=&fixture->queue,fixture->disk.ops=&blk_trace_ops;
	fixture->disk.private=fixture,fixture->disk.no_partition_scan=true;
	fixture->disk.write_caching=true;
	strlcpy(fixture->disk.name,"block-flush-selftest",sizeof(fixture->disk.name));
	r=add_disk(&fixture->disk);
	if(!check(!r,"publish a write-cache fixture without hardware FUA"))goto out;
	published=true;
	blk_disk_probe_stop(&fixture->disk);
	blk_trace_clear(fixture);
	r=blk_write(&fixture->disk,0,data,sizeof(data));
	if(!r)r=blk_flush(&fixture->disk);
	check(!r&&blk_trace_matches(fixture,"WF",REQ_SYNC),
		"a synchronous filesystem write precedes its explicit flush");
	blk_trace_clear(fixture);
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),REQ_SYNC|REQ_FUA);
	check(!r&&blk_trace_matches(fixture,"WF",REQ_SYNC),
		"a device without FUA emulates it with a post-write flush");
	blk_trace_clear(fixture);
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),REQ_SYNC|REQ_PREFLUSH);
	check(!r&&blk_trace_matches(fixture,"FW",REQ_SYNC),
		"PREFLUSH runs before the write reaches the driver");
	blk_trace_clear(fixture);
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_PREFLUSH|REQ_FUA);
	check(!r&&blk_trace_matches(fixture,"FWF",REQ_SYNC),
		"PREFLUSH and emulated FUA bracket the write");
	blk_trace_clear(fixture);
	fixture->queue.limits.fua_supported=true;
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),REQ_SYNC|REQ_FUA);
	check(!r&&blk_trace_matches(fixture,"W",REQ_SYNC|REQ_FUA),
		"a device with FUA receives the flag without a synthesized flush");
	fixture->queue.limits.fua_supported=false;
	blk_trace_clear(fixture);
	fixture->disk.write_caching=false;
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),
		REQ_SYNC|REQ_PREFLUSH|REQ_FUA);
	check(!r&&blk_trace_matches(fixture,"W",REQ_SYNC),
		"devices without write caching strip durability flags");
	fixture->disk.write_caching=true;
	{
		bio_vec vectors[2]={
			{.data=data,.len=sizeof(data)},
			{.data=data,.len=sizeof(data)},
		};
		bio bios[3]={
			{.disk=&fixture->disk,.sector=4,.op=BIO_WRITE,.vecs=&vectors[0],
				.vec_count=1,.bytes=sizeof(data),.opf=REQ_SYNC},
			{.disk=&fixture->disk,.op=BIO_FLUSH,.opf=REQ_SYNC},
			{.disk=&fixture->disk,.sector=5,.op=BIO_WRITE,.vecs=&vectors[1],
				.vec_count=1,.bytes=sizeof(data),.opf=REQ_SYNC},
		};
		blk_plug plug;
		unsigned submitted=0;
		blk_trace_clear(fixture);
		blk_start_plug(&plug);
		for(unsigned i=0;i<ARRAY_SIZE(bios);i++){
			r=submit_bio(&bios[i]);
			if(r)break;
			submitted++;
		}
		blk_finish_plug(&plug);
		for(unsigned i=0;i<submitted;i++)
			while(wait_for_completion(&bios[i].done)!=0)task_yield();
		check(submitted==3&&blk_trace_matches(fixture,"WFW",REQ_SYNC),
			"plug merge keeps writes on opposite sides of a flush barrier");
	}
	{
		bio_vec vectors[2]={
			{.data=data,.len=BLOCK_SECTOR_SIZE},
			{.data=data,.len=BLOCK_SECTOR_SIZE},
		};
		bio bios[2]={
			{
				.disk=&fixture->disk,.sector=0,.op=BIO_WRITE,
				.opf=REQ_SYNC|REQ_NOMERGE,.vecs=&vectors[0],
				.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
			},
			{
				.disk=&fixture->disk,.sector=1,.op=BIO_WRITE,
				.opf=REQ_SYNC|REQ_NOMERGE,.vecs=&vectors[1],
				.vec_count=1,.bytes=BLOCK_SECTOR_SIZE,
			},
		};
		blk_plug plug;
		unsigned submitted=0;
		blk_trace_clear(fixture);
		blk_start_plug(&plug);
		r=submit_bio(&bios[0]);
		if(!r)submitted++;
		if(!r){
			r=submit_bio(&bios[1]);
			if(!r)submitted++;
		}
		blk_finish_plug(&plug);
		for(unsigned i=0;i<submitted;i++)
			while(wait_for_completion(&bios[i].done)!=0)task_yield();
		check(submitted==2&&blk_trace_matches(
			fixture,"WW",REQ_SYNC|REQ_NOMERGE
		),"REQ_NOMERGE keeps adjacent writes separate inside a plug");
	}
	check(blk_write_flags(&fixture->disk,0,data,sizeof(data),1U<<31)==EINVAL,
		"reject unknown BIO operation flags");
	check(blk_read_flags(&fixture->disk,0,data,sizeof(data),REQ_FUA)==EINVAL,
		"reject write-only flags on reads");
	blk_trace_set_flush_status(fixture,EIO);
	blk_trace_clear(fixture);
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),REQ_SYNC|REQ_FUA);
	check(r==EIO&&blk_trace_matches(fixture,"WF",REQ_SYNC),
		"return post-write flush errors to the synchronous caller");
	blk_trace_clear(fixture);
	r=blk_write_flags(&fixture->disk,0,data,sizeof(data),REQ_SYNC|REQ_PREFLUSH);
	check(r==EIO&&blk_trace_matches(fixture,"F",0),
		"stop a PREFLUSH request when the preflush fails");
out:
	if(published)check(!del_disk(&fixture->disk),"remove flush and FUA fixture");
	free(fixture);
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct registry_growth_fixture{
	gendisk*disk;
	int result;
}registry_growth_fixture;

typedef struct diskstats_replace_fixture{
	gendisk*old;
	gendisk*replacement;
	unsigned calls;
}diskstats_replace_fixture;

static void add_disk_during_snapshot(void*context){
	registry_growth_fixture*fixture=context;
	fixture->result=ramdisk_create("ramdisk-stat-growth",makedev(240,129),
		BLOCK_SECTOR_SIZE,&fixture->disk);
	if(!fixture->result)blk_disk_probe_stop(fixture->disk);
}

static void replace_disk_during_snapshot(void*context){
	diskstats_replace_fixture*fixture=context;
	if(++fixture->calls==1){
		blk_registry_test_set_snapshot_hook(replace_disk_during_snapshot,fixture);
		return;
	}
	if(fixture->calls!=2)return;
	if(fixture->old&&!del_disk(fixture->old)){
		free(fixture->old);
		fixture->old=NULL;
	}
	(void)ramdisk_create(
		"ramdisk-stat-replace",makedev(240,130),BLOCK_SECTOR_SIZE,
		&fixture->replacement
	);
}
#endif

static int read_worker(void*arg){
	timing_fixture*fixture=arg;
	return blk_read(fixture->disk,0,fixture->read_buffer,BLOCK_SECTOR_SIZE);
}

static int write_worker(void*arg){
	timing_fixture*fixture=arg;
	file*handle=NULL;
	char path[FILE_NAME_MAX+6];
	size_t done=0;
	int r;
	snprintf(path,sizeof(path),"/dev/%s",fixture->disk->name);
	if((r=file_open(NULL,&handle,path,FILE_WRITE)))return r;
	r=file_write(handle,fixture->write_buffer,BLOCK_SECTOR_SIZE,&done);
	file_unref(handle);
	return r?:done==BLOCK_SECTOR_SIZE?0:EIO;
}

static int flush_worker(void*arg){
	timing_fixture*fixture=arg;
	return blk_flush(fixture->disk);
}

static int discard_worker(void*arg){
	timing_fixture*fixture=arg;
	bio request={
		.disk=fixture->disk,.op=BIO_DISCARD,.sector=0,
		.bytes=BLOCK_SECTOR_SIZE,
	};
	return submit_bio_wait(&request);
}

#ifdef CONFIG_FULL_SELFTEST
static void test_tick_conversion(void){
	uint64_t frequency=1000000000ULL;
	uint64_t ticks=frequency*(UINT64_MAX/frequency)+1ULL;
	uint128_t exact=(uint128_t)ticks*1000ULL/frequency;
	uint64_t expected=(uint64_t)MIN(exact,UINT64_MAX);

	check(blk_stat_test_ticks_to_milliseconds(ticks,frequency)==expected,
		"large cumulative statistics avoid multiplication overflow");
	check(blk_stat_test_ticks_to_milliseconds(ticks,0)==0,
		"statistics conversion tolerates an unavailable timer");
}
#endif

static void test_busy_time(gendisk*disk){
	timing_fixture*fixture=zalloc(sizeof(*fixture));
	blk_stat_summary before,overlap,active,completed,idle;
	task*reader=NULL,*writer=NULL,*flusher=NULL;
	file*handle=NULL;
	char path[FILE_NAME_MAX+32],line[32]={0};
	size_t done;
	int code;
	uint64_t deadline,started;
	if(!check(fixture!=NULL,"allocate real queued-I/O fixture"))return;
	fixture->disk=disk,fixture->backend=disk->ops;
	completion_init(&fixture->read_started,"stat-read-start");
	completion_init(&fixture->write_started,"stat-write-start");
	completion_init(&fixture->flush_started,"stat-flush-start");
	completion_init(&fixture->discard_started,"stat-discard-start");
	completion_init(&fixture->release_read,"stat-read-release");
	completion_init(&fixture->release_write,"stat-write-release");
	completion_init(&fixture->release_flush,"stat-flush-release");
	completion_init(&fixture->release_discard,"stat-discard-release");
	blk_disk_stats_get(disk,&before);
	check(!blk_disk_set_read_only(disk,true)&&!blk_disk_set_read_only(disk,false),
		"change raw write policy without submitting I/O");
	blk_disk_stats_get(disk,&active);
	check(!memcmp(&before,&active,sizeof(before)),"policy lifetime guards do not change I/O statistics");
	timing=fixture,disk->ops=&timed_ops;
	started=timer_read_milliseconds();
	reader=start_worker("stat-reader",read_worker,fixture);
	if(!check(reader&&!wait_for_completion_timeout(&fixture->read_started,1000),
		"hold the first real read in its backend"))goto out;
	writer=start_worker("stat-raw-writer",write_worker,fixture);
	if(!check(writer!=NULL,"start the queued raw write"))goto out;
	deadline=timer_read_milliseconds()+1000;
	do{
		blk_disk_stats_get(disk,&overlap);
		if(overlap.in_flight==2&&overlap.writes_in_flight==1)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	deadline=timer_read_milliseconds()+1000;
	do{
		blk_disk_stats_get(disk,&overlap);
		if(overlap.in_flight==2&&overlap.writes_in_flight==1)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	check(overlap.in_flight==2&&overlap.reads_in_flight==1&&
		overlap.writes_in_flight==1,
		"raw write and read each count as one outstanding request");
	snprintf(path,sizeof(path),"/sys/block/%s/inflight",disk->name);
	check(!file_open(NULL,&handle,path,FILE_READ)&&
		!file_read(handle,line,sizeof(line)-1,&done)&&
		!strcmp(line,"       1        1\n"),
		"Linux inflight reports separate active read and write fields");
	file_unref(handle),handle=NULL;
	flusher=start_worker("stat-flusher",flush_worker,fixture);
	if(!check(flusher!=NULL,"start the queued flush"))goto out;
	deadline=timer_read_milliseconds()+1000;
	do{
		blk_disk_stats_get(disk,&overlap);
		if(overlap.in_flight==3&&overlap.reads_in_flight==1&&
			overlap.writes_in_flight==1)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	check(overlap.in_flight==3&&overlap.reads_in_flight==1&&
		overlap.writes_in_flight==1,
		"held flush does not inflate write-inflight statistics");
	snprintf(path,sizeof(path),"/sys/block/%s/inflight",disk->name);
	check(!file_open(NULL,&handle,path,FILE_READ)&&
		!file_read(handle,line,sizeof(line)-1,&done)&&
		!strcmp(line,"       1        1\n"),
		"Linux inflight excludes a held flush");
	file_unref(handle),handle=NULL;
	task_msleep(20);
	blk_disk_stats_get(disk,&active);
	check(active.time_in_queue-overlap.time_in_queue+2>=
		2*(active.io_ticks-overlap.io_ticks),"weighted time includes both queued requests");
	check(active.total_ticks==before.total_ticks,
		"Linux aggregate time includes completed requests only");
	complete(&fixture->release_read);
	if(!check(!wait_for_completion_timeout(&fixture->write_started,1000),
		"the second backend begins after first completion"))goto out;
	blk_disk_stats_get(disk,&completed);
	check(completed.reads==before.reads+1&&completed.in_flight==2&&
		!completed.reads_in_flight&&completed.writes_in_flight==1,
		"completion accounting ends before the submitter drains the next request");
	task_msleep(20);
	blk_disk_stats_get(disk,&active);
	check(active.read_ticks==completed.read_ticks,
		"completed read time excludes the unrelated slow write");
out:
	complete_all(&fixture->release_read),complete_all(&fixture->release_write);
	complete_all(&fixture->release_flush);
	if(reader)check(!task_join(reader,&code)&&!code,"read submitter exits cleanly");
	if(writer)check(!task_join(writer,&code)&&!code,"raw write submitter exits cleanly");
	if(flusher)check(!task_join(flusher,&code)&&!code,"flush submitter exits cleanly");
	disk->ops=fixture->backend,timing=NULL;
	/* Deferred writeback keeps the raw writer's description, and so the disk, open. */
	check(!writeback_global_sync(),"write back the raw write");
	blk_disk_stats_get(disk,&completed);
	check(completed.io_ticks-before.io_ticks<=timer_read_milliseconds()-started+1,
		"repeated snapshots do not double-count busy intervals");
	task_msleep(2);
	blk_disk_stats_get(disk,&idle);
	check(!idle.in_flight&&idle.io_ticks==completed.io_ticks&&
		idle.time_in_queue==completed.time_in_queue,"idle timing remains stable");
	file_unref(handle);
	free(fixture);
}

static void test_discard_inflight(gendisk*disk){
	timing_fixture fixture={.disk=disk,.backend=disk->ops};
	const block_device_operations*backend=disk->ops;
	task*worker=NULL;
	char path[FILE_NAME_MAX+32],line[32]={0};
	file*handle=NULL;
	size_t done=0;
	int code;
	sector_t maximum=disk->max_discard_sectors;
	unsigned granularity=disk->discard_granularity;
	completion_init(&fixture.discard_started,"stat-discard-start");
	completion_init(&fixture.release_discard,"stat-discard-release");
	disk->max_discard_sectors=4;
	disk->discard_granularity=BLOCK_SECTOR_SIZE;
	timing=&fixture,disk->ops=&timed_ops;
	worker=start_worker("stat-discard",discard_worker,&fixture);
	check(worker&&!wait_for_completion_timeout(&fixture.discard_started,1000),
		"hold a discard request in its backend");
	snprintf(path,sizeof(path),"/sys/block/%s/inflight",disk->name);
	check(worker&&!file_open(NULL,&handle,path,FILE_READ)&&
		!file_read(handle,line,sizeof(line)-1,&done)&&
		!strcmp(line,"       0        1\n"),
		"Linux inflight counts a held discard as a write");
	if(handle)file_unref(handle);
	complete_all(&fixture.release_discard);
	if(worker)check(!task_join(worker,&code)&&!code,"discard submitter exits cleanly");
	disk->ops=backend,timing=NULL;
	disk->max_discard_sectors=maximum;
	disk->discard_granularity=granularity;
}

static void test_linux_fields(gendisk*disk){
	blk_cpu_stats*saved=malloc(sizeof(*saved)*CPU_MAX_COUNT);
	unsigned long long values[STAT_FIELDS],proc_values[STAT_FIELDS];
	char*text=calloc(DISKSTATS_SIZE,1);
	char stat_text[512]={0};
	file*proc=NULL;
	size_t done=0;
	uint64_t frequency=timer_read_freq(),busy;
	uintn_t flags;
	bool stat_width;
	if(!check(saved&&text&&frequency&&frequency%8==0,
		"prepare exact Linux stat field units"))goto out;
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	memcpy(saved,disk->cpu_stats,sizeof(*saved)*CPU_MAX_COUNT);
	memzero(disk->cpu_stats,sizeof(*saved)*CPU_MAX_COUNT);
	busy=disk->stat_io_ticks;
	disk->stat_io_ticks=8*frequency;
	disk->cpu_stats[0]=(blk_cpu_stats){.reads=2,.read_sectors=5,
		.read_ticks=2*frequency+frequency/4,.writes=3,.write_sectors=7,
		.write_ticks=3*frequency+frequency/2,.flushes=11,
		.flush_ticks=9*frequency+3*frequency/8};
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	bool sysfs=parse_stat("/sys/block/ramdisk-stat-selftest/stat",values);
	bool procfs=!file_open(NULL,&proc,"/proc/diskstats",FILE_READ)&&
		!file_read(proc,text,DISKSTATS_SIZE-1,&done)&&
		parse_diskstats_row(text,disk->name,proc_values);
	stat_width=read_small_text("/sys/block/ramdisk-stat-selftest/stat",
		stat_text,sizeof(stat_text));
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	memcpy(disk->cpu_stats,saved,sizeof(*saved)*CPU_MAX_COUNT);
	disk->stat_io_ticks=busy;
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	check(sysfs&&procfs,"read both Linux stat views with controlled counters");
	check(stat_width&&strncmp(stat_text,"       2",8)==0,
		"sysfs stat uses Linux minimum field widths");
	check(procfs&&strstr(text," 240     128 ramdisk-stat-selftest "),
		"proc diskstats pads major and minor like Linux");
	const unsigned long long expected[STAT_FIELDS]={
		2,0,5,2250,3,0,7,3500,0,8000,15125,0,0,0,0,11,9375};
	for(unsigned field=0;field<STAT_FIELDS;field++){
		char label[80];
		snprintf(label,sizeof(label),"Linux stat column %u has its documented value",field+1);
		check(sysfs&&procfs&&values[field]==expected[field]&&
			proc_values[field]==expected[field],label);
	}
out:
	if(proc)file_unref(proc);
	free(text),free(saved);
}

static void test_partition(gendisk*disk,uint8_t*buffer){
	blk_stat_summary parent_before,parent_after,part_before,part_after;
	unsigned long long values[STAT_FIELDS];
	gendisk*part;
	if(!check(!blk_partition_add(disk,0,0,2048,NULL,NULL),"register a real partition"))return;
	part=disk->partitions[0];
	blk_disk_probe_stop(part);
	blk_disk_stats_get(disk,&parent_before);
	blk_disk_stats_get(part,&part_before);
	check(!blk_read(part,0,buffer,1024U*1024U),"read one MiB through a partition");
	blk_disk_stats_get(disk,&parent_after);
	blk_disk_stats_get(part,&part_after);
	check(parent_after.reads==parent_before.reads+1&&
		parent_after.read_sectors==parent_before.read_sectors+2048,
		"partition read increments containing disk counters");
	check(part_after.reads==part_before.reads+1&&
		part_after.read_sectors==part_before.read_sectors+2048,
		"partition read increments its own counters");
	check(parse_stat("/sys/block/ramdisk-stat-selftest/ramdisk-stat-selftest1/stat",values)&&
		values[2]==part_after.read_sectors,"partition publishes Linux stat view");
	check(!blk_flush(part),"flush through a partition");
	blk_disk_stats_get(disk,&parent_after);
	blk_disk_stats_get(part,&part_after);
	check(parent_after.flushes==parent_before.flushes+1&&
		part_after.flushes==part_before.flushes,"flush counts only on the whole disk");
}

static void test_empty_partition_diskstats(gendisk*disk){
	gendisk*part=NULL;
	file*proc=NULL;
	unsigned char claim_owner=0;
	char*text=calloc(DISKSTATS_SIZE,1);
	char name[FILE_NAME_MAX];
	size_t done=0;
	int removal;
	if(!check(text!=NULL,"allocate empty partition diskstats fixture"))return;
	if(!check(!blk_partition_add(disk,1,0,1,NULL,NULL),
		"register an empty partition diskstats fixture"))goto out;
	part=disk->partitions[1];
	strlcpy(name,part->name,sizeof(name));
	spinlock_lock(&part->lifetime_lock);
	part->capacity=0;
	spinlock_unlock(&part->lifetime_lock);
	gendisk*lookup=blk_disk_get_by_name(name);
	check(lookup==part,"empty partition remains available through name lookup");
	if(lookup)blk_disk_put(lookup);
	if(!check(!file_open(NULL,&proc,"/proc/diskstats",FILE_READ),
		"open diskstats before removing an empty partition"))goto out;
	check(!file_read(proc,text,DISKSTATS_SIZE-1,&done)&&
		!parse_diskstats_row(text,name,(unsigned long long[STAT_FIELDS]){0}),
		"diskstats omits an empty partition row");
	file_unref(proc),proc=NULL;
	check(!blk_claim(disk,&claim_owner),
		"claim the whole disk before empty partition removal");
	removal=del_disk(part);
	check(removal==EBUSY,
		"whole-disk claims block empty partition removal");
	blk_release(disk,&claim_owner);
	removal=del_disk(part);
	check(!removal,"diskstats read releases an empty partition pin");
	if(removal){
		blk_disk_put(part);
		check(!del_disk(part),"retry empty partition removal after the read");
	}
	if(!part->registered){
		disk->partitions[1]=NULL;
		free(part);
		part=NULL;
	}
out:
	if(proc)file_unref(proc);
	free(text);
}

#ifdef CONFIG_FULL_SELFTEST
static void test_diskstats_identity(diskstats_replace_fixture*fixture){
	file*proc=NULL;
	char*text=calloc(DISKSTATS_SIZE,1);
	unsigned long long values[STAT_FIELDS]={0};
	size_t done=0;
	if(!check(text!=NULL,"allocate diskstats identity fixture"))return;
	if(!check(!ramdisk_create("ramdisk-stat-replace",makedev(240,130),
		BLOCK_SECTOR_SIZE,&fixture->old),"register diskstats identity fixture"))goto out;
	blk_registry_test_set_snapshot_hook(replace_disk_during_snapshot,fixture);
	check(!file_open(NULL,&proc,"/proc/diskstats",FILE_READ),
		"open diskstats for identity replacement");
	if(proc){
		check(!file_read(proc,text,DISKSTATS_SIZE-1,&done)&&
			!parse_diskstats_row(text,"ramdisk-stat-replace",values),
			"diskstats does not mix a replacement disk into an old row");
		file_unref(proc);
	}
	blk_registry_test_set_snapshot_hook(NULL,NULL);
	if(fixture->replacement){
		check(!del_disk(fixture->replacement),"remove replacement disk");
		free(fixture->replacement),fixture->replacement=NULL;
	}
	free(text);
	return;
out:
	blk_registry_test_set_snapshot_hook(NULL,NULL);
	if(fixture->old){
		check(!del_disk(fixture->old),"remove old identity fixture");
		free(fixture->old),fixture->old=NULL;
	}
	if(fixture->replacement){
		check(!del_disk(fixture->replacement),"remove replacement identity fixture");
		free(fixture->replacement),fixture->replacement=NULL;
	}
	free(text);
}
#endif

static void test_secure_erase_stats(gendisk*disk){
	blk_stat_summary before,after;
	sector_t maximum=disk->max_secure_erase_sectors;
	unsigned granularity=disk->secure_erase_granularity;
	disk->max_secure_erase_sectors=4;
	disk->secure_erase_granularity=BLOCK_SECTOR_SIZE;
	blk_disk_stats_get(disk,&before);
	check(!blk_discard(disk,0,BLOCK_SECTOR_SIZE,true),
		"submit a secure erase request");
	blk_disk_stats_get(disk,&after);
	check(after.writes==before.writes+1&&
		after.write_sectors==before.write_sectors+1&&
		after.discards==before.discards,
		"secure erase uses Linux write statistics");
	disk->max_secure_erase_sectors=maximum;
	disk->secure_erase_granularity=granularity;
}

typedef struct rollback_fixture{
	gendisk*disk;
	unsigned snapshots;
	bool stop;
}rollback_fixture;

static int snapshot_worker(void*arg){
	rollback_fixture*fixture=arg;
	blk_stat_summary stats;
	while(!__atomic_load_n(&fixture->stop,__ATOMIC_ACQUIRE)){
		blk_disk_stats_get(fixture->disk,&stats);
		__atomic_add_fetch(&fixture->snapshots,1,__ATOMIC_RELAXED);
		task_yield();
	}
	return 0;
}

static int collision_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	(void)context;(void)offset;(void)buffer;(void)size;
	*done=0;
	return 0;
}

static void test_publication_rollback(gendisk*disk){
	gendisk*unpublished=zalloc(sizeof(*unpublished));
	rollback_fixture fixture={.disk=unpublished};
	sysfs_attribute collision={.path="/block/stat-rollback/inflight",.mode=0444,.read=collision_read};
	task*reader=NULL;
	bool registered=false,ok=true;
	if(!check(unpublished!=NULL,"allocate stats rollback fixture"))return;
	strlcpy(unpublished->name,"stat-rollback",sizeof(unpublished->name));
	unpublished->dev=makedev(240,144),unpublished->capacity=disk->capacity;
	unpublished->queue=disk->queue,unpublished->ops=disk->ops;
	unpublished->no_partition_scan=true;
	spinlock_init(&unpublished->stat_lock);
	if(!check(!sysfs_register_attribute(&collision),"inject second-attribute publication failure"))goto out;
	registered=true;
	reader=start_worker("stat-rollback-reader",snapshot_worker,&fixture);
	if(!check(reader!=NULL,"read snapshots concurrently with publication rollback"))goto out;
	for(unsigned i=0;i<64;i++){
		if(blk_disk_stats_publish(unpublished)!=EEXIST||unpublished->registered||
			unpublished->cpu_stats||unpublished->stats_attr||unpublished->inflight_attr)ok=false;
		task_yield();
	}
	check(ok,"failed publication detaches statistics and never discovers the disk");
out:
	__atomic_store_n(&fixture.stop,true,__ATOMIC_RELEASE);
	if(reader){task_join(reader,NULL);check(fixture.snapshots>0,"rollback raced live statistics snapshots");}
	if(registered)check(add_disk(unpublished)==EEXIST&&!unpublished->registered,
		"add_disk refuses discovery when statistics publication fails");
	if(registered)sysfs_unregister_attribute(&collision);
	free(unpublished);
}

static void test_stats_bus(gendisk*disk){
	ipcbus_writer writer;
	const void*data;
	size_t length,reply_length=0;
	char*reply=malloc(2048);
	int status=-1,r;
	int64_t sectors=0;
	blk_stat_summary stats;
	if(!check(reply!=NULL,"allocate block statistics bus reply"))return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,disk->name);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/block","GetStats",data,length,
		reply,2048,&reply_length,&status,0);
	blk_disk_stats_get(disk,&stats);
	check(!r&&!status&&ipcbus_view_int(ipcbus_view_get(
		ipcbus_view_root(reply,reply_length,NULL),"read_sectors"),&sectors)&&
		(uint64_t)sectors==stats.read_sectors,"ipcbus and Linux views share authoritative counters");
	ipcbus_writer_fini(&writer);
	free(reply);
}

#ifdef CONFIG_FULL_SELFTEST
static void test_diskstats_registry_growth(void){
	registry_growth_fixture fixture={0};
	file*proc=NULL;
	char*text=calloc(DISKSTATS_SIZE,1);
	size_t done=0;
	int r=ENOMEM;
	if(!check(text!=NULL,"allocate registry growth diskstats buffer"))goto out;
	blk_registry_test_set_snapshot_hook(add_disk_during_snapshot,&fixture);
	if(!check(!file_open(NULL,&proc,"/proc/diskstats",FILE_READ),
		"open diskstats for a controlled registry growth"))goto out;
	r=file_read(proc,text,DISKSTATS_SIZE-1,&done);
	check(!fixture.result&&fixture.disk&&r==0&&done>0&&
		parse_diskstats_row(text,"ramdisk-stat-growth",(unsigned long long[STAT_FIELDS]){0}),
		"diskstats retries when the registry grows after its capacity query");
out:
	blk_registry_test_set_snapshot_hook(NULL,NULL);
	if(proc)file_unref(proc);
	free(text);
	if(fixture.disk){
		check(!del_disk(fixture.disk),"remove the registry growth fixture");
		free(fixture.disk);
	}
}
#endif

/* A partition already being removed makes the removal of its disk fail part way. */
static void test_failed_removal(void){
	gendisk*disk=NULL,*part,*probe;
	uint64_t generation;
	uintn_t flags;
	if(!check(!ramdisk_create("ramdisk-stat-removal",makedev(240,160),2048U*BLOCK_SECTOR_SIZE,&disk),
		"create a disk whose removal fails"))return;
	if(!check(!blk_partition_add(disk,0,0,2048,NULL,NULL),"give it a partition"))goto out;
	part=disk->partitions[0];
	flags=spinlock_lock_irqsave(&part->lifetime_lock);
	part->remove_active=true;
	spinlock_unlock_irqrestore(&part->lifetime_lock,flags);
	generation=blk_registry_generation();
	check(del_disk(disk)==EBUSY,"removal stops at the busy partition");
	probe=blk_disk_probe_get_by_id(disk->registry_id);
	check(probe==disk,"the disk that stayed published takes probes again");
	if(probe)blk_disk_probe_put(probe);
	check(blk_registry_generation()>generation,"the failed removal is announced");
	/* A disk that is waiting to be removed stays closed. */
	flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	disk->removal_pending=true;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	generation=blk_registry_generation();
	check(del_disk(disk)==EBUSY,"a pending removal stops at the busy partition");
	probe=blk_disk_probe_get_by_id(disk->registry_id);
	check(!probe,"a disk awaiting removal takes no probes");
	if(probe)blk_disk_probe_put(probe);
	check(blk_registry_generation()==generation,"a removal still pending is not announced");
	flags=spinlock_lock_irqsave(&part->lifetime_lock);
	part->remove_active=false;
	spinlock_unlock_irqrestore(&part->lifetime_lock,flags);
out:
	check(!del_disk(disk),"remove the disk once nothing holds it");
}

static uint64_t holder_disk_id;
static unsigned holder_removing_events;

static void holder_block_changed(uint64_t generation,uint64_t id,blk_registry_event event){
	(void)generation;
	if(event==BLK_DISK_REMOVING&&id==holder_disk_id)holder_removing_events++;
}
REGISTER_BLOCK_OBSERVER(block_stat_holder,holder_block_changed);

static void holder_release(gendisk*disk){
	(void)del_disk(disk);
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	disk->retry_active=false;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
}

static void test_pending_removal_holder(void){
	static block_device_operations ops;
	gendisk*disk=NULL,*probe;
	file*holder=NULL;
	uintn_t flags;
	if(!check(!ramdisk_create("ramdisk-stat-holder",makedev(240,176),2048U*BLOCK_SECTOR_SIZE,&disk),
		"create a disk with a holder"))return;
	ops=*disk->ops;
	ops.release=holder_release;
	disk->ops=&ops;
	if(!check(!file_open(NULL,&holder,"/dev/ramdisk-stat-holder",FILE_READ),"hold the disk open"))goto out;
	flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	disk->removal_pending=true;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	holder_disk_id=disk->registry_id;
	holder_removing_events=0;
	check(del_disk(disk)==EBUSY,"a pending removal waits for the holder");
	probe=blk_disk_probe_get_by_id(disk->registry_id);
	check(!probe,"a busy disk awaiting removal takes no probes");
	if(probe)blk_disk_probe_put(probe);
	check(holder_removing_events,"the holder is told to let go");
out:
	if(holder)file_unref(holder);
	check(!blk_disk_is_registered(disk),"the removal completes once the holder closes");
	holder_disk_id=0;
	if(blk_disk_is_registered(disk))(void)del_disk(disk);
}

static __attribute__((noinline)) int selftest(void){
	const char*stat_path="/sys/block/ramdisk-stat-selftest/stat";
	const char*inflight_path="/sys/block/ramdisk-stat-selftest/inflight";
	unsigned long long*before=NULL,*after=NULL,*proc_values=NULL;
	uint8_t*buffer=NULL;
	gendisk*disk=NULL;
	char*diskstats=NULL;
	char inflight[32]={0};
	file*proc=NULL,*inflight_file=NULL;
	size_t done=0;
	int r=0;
	passed=failed=0;
	before=calloc(STAT_FIELDS,sizeof(*before));
	after=calloc(STAT_FIELDS,sizeof(*after));
	proc_values=calloc(STAT_FIELDS,sizeof(*proc_values));
	diskstats=calloc(DISKSTATS_SIZE,1);
	if(!before||!after||!proc_values||!diskstats){r=ENOMEM;goto out;}
	r=ramdisk_create("ramdisk-stat-selftest",makedev(240,128),
		2048U*BLOCK_SECTOR_SIZE,&disk);
	if(r)goto out;
	blk_disk_probe_stop(disk);
	check(parse_stat(stat_path,before),"publish whole-disk stat in sysfs");
	buffer=malloc(1024U*1024U);
	check(
		buffer&&!blk_read(disk,0,buffer,1024U*1024U),
		"read one MiB from the block device"
	);
	check(parse_stat(stat_path,after),"read the updated whole-disk stat");
	check(after[0]==before[0]+1,"reads completed increases once");
	check(after[2]==before[2]+2048,"sectors read increases by 2048");
	if(!check(!file_open(NULL,&proc,"/proc/diskstats",FILE_READ),
		"publish Linux diskstats"))goto out;
	if(!check(!file_read(proc,diskstats,DISKSTATS_SIZE-1,&done)&&
		done>0&&done<DISKSTATS_SIZE-1,"read the complete Linux diskstats"))goto out;
	check(parse_diskstats_row(diskstats,"ramdisk-stat-selftest",proc_values),
		"diskstats has an exact whole-disk row");
	check(!memcmp(proc_values,after,STAT_FIELDS*sizeof(*after)),
		"diskstats and sysfs report the same 17 statistics");
	check(!file_open(NULL,&inflight_file,inflight_path,FILE_READ),
		"publish whole-disk inflight");
	check(!file_read(inflight_file,inflight,sizeof(inflight)-1,&done)&&
		!strcmp(inflight,"       0        0\n"),
		"inflight has Linux-width fields after the synchronous read");
#ifdef CONFIG_FULL_SELFTEST
	test_tick_conversion();
#endif
	test_busy_time(disk);
	test_discard_inflight(disk);
	test_async_queue();
	test_page_vectors(disk);
	test_queue_limits(disk);
	test_plug_merge(disk);
	test_request_flags();
	test_linux_fields(disk);
	test_secure_erase_stats(disk);
	if(buffer)test_partition(disk,buffer);
	test_empty_partition_diskstats(disk);
	test_publication_rollback(disk);
	test_stats_bus(disk);
	test_failed_removal();
	test_pending_removal_holder();
#ifdef CONFIG_FULL_SELFTEST
	test_diskstats_registry_growth();
	{
		diskstats_replace_fixture fixture={0};
		test_diskstats_identity(&fixture);
	}
#endif
out:
	if(inflight_file)file_unref(inflight_file);
	if(proc)file_unref(proc);
	free(buffer);
	free(diskstats);
	free(proc_values);
	free(after);
	free(before);
	if(disk)check(!del_disk(disk),"remove the statistics ramdisk");
	log_info("block stat self test done: %u passed, %u failed",passed,failed);
	return failed||r?EIO:0;
}

REGISTER_DRIVER_SELFTEST(block_stat,"block-stat","per-CPU block counters and Linux stat views",selftest,SELFTEST_DEFAULT);
