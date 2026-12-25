/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/selftest.h>
#include"video-selftest-private.h"
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/shmem.h>
#include<kernel/soc/dma.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include"../../../video/window/window-private.h"
#include<stdlib.h>

typedef struct gfx2d_test_engine{
	completion entered,release;
	unsigned calls,maps,unmaps,batches,reads,writes;
	bool gate,reject_copy,ownership;
	int error,batch_error;
}gfx2d_test_engine;

typedef struct gfx2d_cancel_wait{
	gfx2d_queue*queue;
	uint64_t sequence;
	completion*started;
	int result;
}gfx2d_cancel_wait;

static int gfx2d_cancel_wait_worker(void*arg){
	gfx2d_cancel_wait*wait=arg;
	complete(wait->started);
	wait->result=gfx2d_wait(wait->queue,wait->sequence,-1);
	return 0;
}

static int gfx2d_test_exec(gfx2d_engine*e,const gfx2d_op*op,void*src,void*dst){
	gfx2d_test_engine*t=e->private_data;
	if(dst!=op->dst->cpu||(op->src&&src!=op->src->cpu))return EFAULT;
	__atomic_add_fetch(&t->calls,1U,__ATOMIC_RELAXED);
	if(__atomic_exchange_n(&t->gate,false,__ATOMIC_ACQ_REL)){
		complete(&t->entered);
		(void)wait_for_completion(&t->release);
	}
	task_msleep(2);
	return t->error?:gfx2d_cpu_exec(op);
}

static int gfx2d_test_map(gfx2d_engine*e,gfx_bo*bo,bool write,void**mapping){
	gfx2d_test_engine*t=e->private_data;
	if(write)t->writes++;else t->reads++;
	__atomic_add_fetch(&t->maps,1U,__ATOMIC_RELAXED);
	*mapping=bo->cpu;
	return 0;
}

static void gfx2d_test_unmap(gfx2d_engine*e,gfx_bo*bo,bool write,void*mapping){
	gfx2d_test_engine*t=e->private_data;
	(void)bo,(void)write,(void)mapping;
	__atomic_add_fetch(&t->unmaps,1U,__ATOMIC_RELAXED);
}

static const gfx2d_ops gfx2d_test_ops={
	.exec=gfx2d_test_exec,.map=gfx2d_test_map,.unmap=gfx2d_test_unmap,
};

static int gfx2d_test_batch_exec(gfx2d_engine*e,const gfx2d_binding*ops,size_t count){
	gfx2d_test_engine*t=e->private_data;
	t->batches++;
	if(t->batch_error)return t->batch_error;
	for(size_t i=0;i<count;i++){
		int r=gfx2d_test_exec(e,ops[i].op,ops[i].src,ops[i].dst);
		if(r)return r;
	}
	if(t->ownership)for(size_t i=0;i<count;i++){
		gfx_bo*bo=ops[i].op->dst;
		if(!bo->cpu_managed)continue;
		cache_wb_inv_data(bo->cpu,bo->size);
		bo->gpu_dirty=true;
	}
	return 0;
}
static int gfx2d_test_check(gfx2d_engine*e,const gfx2d_op*op){
	gfx2d_test_engine*t=e->private_data;
	return t->reject_copy&&op->cmd.op==GFX2D_COPY?ENOTSUP:0;
}

static const gfx2d_ops gfx2d_test_batch_ops={
	.exec=gfx2d_test_exec,.batch=gfx2d_test_batch_exec,
	.map=gfx2d_test_map,.unmap=gfx2d_test_unmap,
	.check_op=gfx2d_test_check,
};

typedef struct gfx2d_batch_buffers{
	gfx2d_op ops[2],mixed[3],aliases[2];
}gfx2d_batch_buffers;

static size_t gfx2d_test_workers(void){
	pid_t*pids=NULL;
	size_t n,total,count=0;
	if(task_pid_snapshot(NULL,0,&n,&total))return SIZE_MAX;
	if(!total)return 0;
	if(!(pids=malloc(total*sizeof(*pids))))return SIZE_MAX;
	if(task_pid_snapshot(pids,total,&n,&total)||n!=total){
		free(pids);
		return SIZE_MAX;
	}
	for(size_t i=0;i<n;i++){
		task_info_snapshot info;
		if(!task_info_get(pids[i],&info)&&!strcmp(info.name,"kworker/gfx2d:0"))count++;
	}
	free(pids);
	return count;
}

static uint32_t gfx2d_checksum(const void*data,size_t size){
	const uint8_t*p=data;
	uint32_t sum=2166136261U;
	for(size_t i=0;i<size;i++)sum=(sum^p[i])*16777619U;
	return sum;
}

static void gfx2d_reference(const struct gfx2d_cmd*c,const uint8_t*src,uint8_t*dst){
	for(unsigned y=0;y<c->to.h;y++)for(unsigned x=0;x<c->to.w;x++){
		uint8_t*d=dst+(y+c->to.y)*40+(x+c->to.x)*4;
		unsigned sx=x,sy=y;
		if(c->op==GFX2D_FILL){
			d[0]=c->argb>>24,d[1]=c->argb>>16,d[2]=c->argb>>8,d[3]=c->argb;
			continue;
		}
		if(c->op==GFX2D_SCALE){
			if(c->flags&GFX2D_BILINEAR){
				uint64_t fx=c->to.w>1?((uint64_t)x*(c->from.w-1)*65536)/(c->to.w-1):0;
				uint64_t fy=c->to.h>1?((uint64_t)y*(c->from.h-1)*65536)/(c->to.h-1):0;
				uint64_t weights[4]={
					(65536-fx%65536)*(65536-fy%65536),
					(fx%65536)*(65536-fy%65536),
					(65536-fx%65536)*(fy%65536),(fx%65536)*(fy%65536),
				};
				for(unsigned ch=0;ch<4;ch++){
					uint64_t sum=1ULL<<31;
					for(unsigned i=0;i<4;i++){
						unsigned px=MIN(fx/65536+(i%2),c->from.w-1)+c->from.x;
						unsigned py=MIN(fy/65536+(i/2),c->from.h-1)+c->from.y;
						sum+=src[py*40+px*4+ch]*weights[i];
					}
					d[ch]=sum>>32;
				}
				continue;
			}
			sx=x*c->from.w/c->to.w,sy=y*c->from.h/c->to.h;
		}
		if(c->op==GFX2D_ROTATE){
			unsigned tx=c->flags&GFX2D_FLIP_H?c->to.w-1-x:x;
			unsigned ty=c->flags&GFX2D_FLIP_V?c->to.h-1-y:y;
			if(c->rotation==90)sx=ty,sy=c->from.h-1-tx;
			else if(c->rotation==180)sx=c->from.w-1-tx,sy=c->from.h-1-ty;
			else if(c->rotation==270)sx=c->from.w-1-ty,sy=tx;
			else sx=tx,sy=ty;
		}
		const uint8_t*s=src+(c->from.y+sy)*40+(c->from.x+sx)*4;
		if(c->op==GFX2D_BLEND){
			unsigned a=(s[0]*c->alpha+127)/255;
			unsigned den=a*255+d[0]*(255-a);
			for(unsigned i=1;i<4;i++)
				d[i]=den?(s[i]*a*255+d[i]*d[0]*(255-a)+den/2)/den:0;
			d[0]=(den+127)/255;
		}else memcpy(d,s,4);
	}
}

static void gfx2d_test_pixels(gfx2d_queue*q,gfx_bo*src,gfx_bo*dst){
	uint8_t expected[320];
	gfx2d_op ops[8];
	uint64_t seq=0;
	memset(dst->cpu,0xa5,dst->size);
	memset(expected,0xa5,sizeof(expected));
	ops[0]=(gfx2d_op){.dst=dst,.cmd={.op=GFX2D_FILL,.to={1,1,6,6},.argb=0x713975b1}};
	ops[1]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={2,1,4,3},.to={3,2,4,3}}};
	ops[2]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_BLEND,.from={0,0,5,3},.to={1,1,5,3},.alpha=139}};
	ops[3]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_SCALE,.from={1,2,5,3},.to={0,5,8,2}}};
	ops[4]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_SCALE,.from={2,1,3,2},.to={2,0,5,3},.flags=GFX2D_BILINEAR}};
	ops[5]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_BLEND,.from={1,1,2,2},.to={0,0,2,2},.alpha=0}};
	ops[6]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_BLEND,.from={1,1,2,2},.to={5,5,2,2},.alpha=255}};
	ops[7]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_SCALE,.from={0,0,1,1},.to={7,0,1,8},.flags=GFX2D_BILINEAR}};
	bool valid=true;
	for(size_t i=0;i<ARRAY_SIZE(ops);i++)valid&=!gfx2d_validate(&ops[i]);
	check(valid,
		"gfx2d accepts valid imported backing extents before queue submission");
	for(size_t i=0;i<ARRAY_SIZE(ops);i++)gfx2d_reference(&ops[i].cmd,src->cpu,expected);
	int r=gfx2d_submit(q,ops,ARRAY_SIZE(ops),NULL,0,&seq);
	if(!r)r=gfx2d_wait(q,seq,2000);
	check(!r,"gfx2d submits validated operations and completes their fence");
	check(!r&&gfx2d_checksum(dst->cpu,dst->size)==gfx2d_checksum(expected,sizeof(expected))&&
		!memcmp(dst->cpu,expected,sizeof(expected)),"gfx2d ordered fill/copy/blend/scale matches reference and padding");
	for(unsigned angle=0;angle<360;angle+=90)for(unsigned flip=0;flip<4;flip++){
		gfx2d_op op={.src=src,.dst=dst,.cmd={.op=GFX2D_ROTATE,.from={1,1,3,2},
			.to={2,2,angle%180?2:3,angle%180?3:2},.rotation=angle,.flags=flip*2}};
		gfx2d_reference(&op.cmd,src->cpu,expected);
		check(!gfx2d_submit(q,&op,1,NULL,0,&seq)&&!gfx2d_wait(q,seq,2000)&&
			!memcmp(dst->cpu,expected,sizeof(expected)),"gfx2d clockwise rotation and destination flips match reference");
	}
}

static void gfx2d_test_convert(gfx2d_queue*q,gfx_bo*src){
	gfx_bo*rgb=NULL,*argb=NULL;
	uint8_t expected[96];
	uint64_t seq;
	int r=gfx_bo_create(8,6,16,FORMAT_RGB565,&rgb);
	if(!r)r=gfx_bo_create(8,6,32,FORMAT_ARGB8888,&argb);
	check(!r,"gfx2d allocates conversion buffers");
	if(r)goto out;
	for(unsigned y=0;y<6;y++)for(unsigned x=0;x<8;x++){
		uint8_t*s=(uint8_t*)src->cpu+y*40+x*4;
		unsigned value=((s[1]*31+127)/255)|(((s[2]*63+127)/255)<<5)|(((s[3]*31+127)/255)<<11);
		expected[y*16+x*2]=value,expected[y*16+x*2+1]=value>>8;
	}
	gfx2d_op ops[2]={
		{.src=src,.dst=rgb,.cmd={.op=GFX2D_CONVERT,.from={0,0,8,6},.to={0,0,8,6}}},
		{.src=rgb,.dst=argb,.cmd={.op=GFX2D_CONVERT,.from={0,0,8,6},.to={0,0,8,6}}},
	};
	r=gfx2d_submit(q,ops,2,NULL,0,&seq);
	if(!r)r=gfx2d_wait(q,seq,2000);
	check(!r&&!memcmp(rgb->cpu,expected,sizeof(expected)),"gfx2d converts ARGB8888 to RGB565 exactly");
	bool same=!r;
	for(unsigned i=0;i<48;i++){
		unsigned value=expected[i*2]|(expected[i*2+1]<<8);
		uint8_t*p=(uint8_t*)argb->cpu+i*4;
		same&=p[0]==255&&p[1]==((value&31)*255+15)/31&&
			p[2]==(((value>>5)&63)*255+31)/63&&p[3]==((value>>11)*255+15)/31;
	}
	check(same,"gfx2d RGB565 conversion restores opaque alpha and rounded channels");
out:
	gfx_bo_put(rgb);
	gfx_bo_put(argb);
}

static void gfx2d_test_validation(gfx2d_queue*q,gfx_bo*src,gfx_bo*dst){
	gfx2d_op ops[2]={
		{.dst=dst,.cmd={.op=GFX2D_FILL,.to={0,0,8,8},.argb=0xffffffff}},
		{.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,8,6},.to={0,0,8,6}}},
	};
	uint64_t seq=123;
	uint32_t sum=gfx2d_checksum(dst->cpu,dst->size);
	int r;
	ops[1].cmd.to.x=UINT32_MAX;
	check(gfx2d_submit(q,ops,2,NULL,0,&seq)==EINVAL&&seq==123&&
		sum==gfx2d_checksum(dst->cpu,dst->size),"gfx2d rejects the whole invalid list before execution");
	ops[1].cmd.to.x=0,ops[1].cmd.from.w=0;
	check(gfx2d_validate(&ops[1])==EINVAL,"gfx2d rejects zero source extent");
	ops[1].cmd.from.w=8,ops[1].cmd.op=GFX2D_OP_COUNT;
	check(gfx2d_validate(&ops[1])==EINVAL,"gfx2d rejects unknown opcodes");
	ops[1].cmd.op=GFX2D_ROTATE,ops[1].cmd.rotation=45;
	check(gfx2d_validate(&ops[1])==EINVAL,"gfx2d rejects unsupported rotations");
	ops[1].cmd.op=GFX2D_BLEND,ops[1].cmd.alpha=256;
	check(gfx2d_validate(&ops[1])==EINVAL,"gfx2d rejects invalid global alpha");
	ops[1].cmd.alpha=255,ops[1].cmd.flags=GFX2D_SRC_SOLID;
	r=gfx2d_validate(&ops[1]),ops[1].src=NULL;
	check(r==EINVAL&&!gfx2d_validate(&ops[1]),"gfx2d blends one colour only without a source");
	ops[1].cmd.flags=0;
	check(gfx2d_validate(&ops[1])==EINVAL,"gfx2d rejects any other blend without one");
	ops[1].src=src;
	ops[0].cmd.flags=GFX2D_BILINEAR;
	check(gfx2d_validate(&ops[0])==EINVAL,"gfx2d rejects flags on the wrong opcode");
	ops[0].cmd.flags=0;
	check(gfx2d_submit(q,ops,1,q,UINT64_MAX,&seq)==EINVAL&&gfx2d_wait(q,UINT64_MAX,0)==EINVAL,
		"gfx2d rejects future acquire and wait points");
	check(gfx2d_submit(q,ops,0,NULL,0,&seq)==EINVAL&&
		gfx2d_submit(q,ops,GFX2D_MAX_OPS+1,NULL,0,&seq)==EINVAL,"gfx2d bounds command lists");
	gfx_bo*bad=NULL;
	check(gfx_bo_create(UINT32_MAX,2,0,FORMAT_ARGB8888,&bad)!=0&&
		gfx_bo_create(2,UINT32_MAX,8,FORMAT_ARGB8888,&bad)!=0&&
		gfx_bo_create(2,2,7,FORMAT_ARGB8888,&bad)!=0&&
		gfx_bo_create(2,2,0,FORMAT_NONE,&bad)!=0,"gfx2d rejects invalid BO size, stride and format");
}

static void gfx2d_test_import(gfx2d_queue*q,gfx_bo*src){
	ipcbus_kshm shm={.file=src->memfd,.offset=40,.size=src->size-40,.writable=false};
	gfx_bo*bo=NULL,*alias=NULL;
	uint64_t seq;
	int r=gfx_bo_import(&shm,8,5,40,src->format,&bo);
	check(!r&&bo->npages&&bo->pages[0]==src->pages[0]&&
		!memcmp(bo->cpu,(uint8_t*)src->cpu+40,200),"gfx2d imports unaligned shm offsets and shares pinned pages");
	if(r)return;
	gfx2d_op op={.dst=bo,.cmd={.op=GFX2D_FILL,.to={0,0,1,1}}};
	size_t npages=bo->npages;
	bo->npages=0;
	check(gfx2d_validate(&op)==EINVAL,"gfx2d rejects an import with an incomplete page extent");
	bo->npages=npages;
	check(gfx2d_submit(q,&op,1,NULL,0,&seq)==EACCES,"gfx2d cannot write a readonly import");
	shm.writable=true;
	r=gfx_bo_import(&shm,8,5,40,src->format,&alias);
	if(!r){
		int reserve=gfx_bo_write_reserve(src,q,77);
		int claim=reserve?reserve:gfx_bo_present_claim(alias,false);
		check(reserve==0&&claim==EINVAL,
			"imported aliases share the backing writer reservation");
		if(!reserve)gfx_bo_write_complete(src,q,77);
		if(!claim)gfx_bo_present_release(alias);
		uint8_t before[240];
		memcpy(before,src->cpu,src->size);
		op=(gfx2d_op){.src=src,.dst=alias,.cmd={.op=GFX2D_COPY,.from={0,0,8,4},.to={0,0,8,4}}};
		r=gfx2d_submit(q,&op,1,NULL,0,&seq);
		if(!r)r=gfx2d_wait(q,seq,2000);
		bool same=!r;
		for(unsigned y=0;y<4;y++)same&=!memcmp((uint8_t*)alias->cpu+y*40,before+y*40,32);
		check(same,"gfx2d snapshots overlapping imports before copying");
	}else check(false,"gfx2d creates a writable alias");
	gfx_bo_put(alias);
	gfx_bo_put(bo);
	shm.size=1;
	check(gfx_bo_import(&shm,8,5,40,src->format,&bo)==EINVAL,"gfx2d rejects a short shm window");
}

static void gfx2d_test_dma_shm_alias(gfx2d_queue*q){
	device dev={.id="gfx2d-dma-alias"};
	file*file=NULL;
	gfx_bo*dma_bo=NULL,*old_bo=NULL,*shm_bo=NULL;
	void*cpu=NULL;
	dma_addr_t dma=UINT64_MAX;
	page*old_page=NULL;
	page*shared_page=NULL;
	bool dma_page_ref=false;
	ipcbus_kshm shm={0};
	int r;
	cpu=dma_alloc_coherent(&dev,PAGE_SIZE,&dma);
	r=cpu?0:ENOMEM;
	if(!r)r=gfx_bo_import_dma(&dev,cpu,dma,PAGE_SIZE,16,16,64,
		FORMAT_ARGB8888,&dma_bo);
	if(!r)r=shmem_file_create("gfx2d-dma-alias",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&file);
	if(!r){
		shmem_allow_sealing(file);
		r=shmem_add_seals(file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	}
	if(!r){
		shm=(ipcbus_kshm){.file=file,.size=PAGE_SIZE,.writable=true};
		r=gfx_bo_import(&shm,16,16,64,FORMAT_ARGB8888,&old_bo);
		if(!r)old_page=old_bo->pages[0];
	}
	if(!r&&page_ref_inc(dma_bo->pages[0])<=0)r=EFAULT;
	if(!r)dma_page_ref=true,shared_page=dma_bo->pages[0];
	if(!r){
		r=shmem_file_exchange_page(file,old_page,dma_bo->pages[0])==1?0:EFAULT;
		if(!r)dma_page_ref=false;
	}
	if(!r){
		gfx_bo_put(old_bo),old_bo=NULL;
		r=gfx_bo_import(&shm,16,16,64,FORMAT_ARGB8888,&shm_bo);
	}
	check(!r&&shm_bo&&gfx_bo_alias(dma_bo,shm_bo),
		"DMA and later SHM imports recognize an overlapping page alias");
	if(!r){
		r=gfx_bo_write_reserve(dma_bo,q,1);
		check(!r&&gfx_bo_present_claim(shm_bo,false)==EINVAL,
			"a DMA writer reservation blocks a present through its SHM alias");
		gfx_bo_write_complete(dma_bo,q,1);
	}
	if(dma_page_ref&&shared_page&&page_ref_dec(shared_page)==0)free_page(shared_page);
	gfx_bo_put(shm_bo),gfx_bo_put(old_bo),gfx_bo_put(dma_bo);
	if(file)file_unref(file);
	if(cpu)dma_free_coherent(&dev,PAGE_SIZE,cpu,dma);
}

/* Scanout-sized buffers are compared on every present, under a spinlock. */
static void gfx2d_test_alias_scale(void){
	gfx_bo*a=NULL,*b=NULL,*left=NULL,*right=NULL,*middle=NULL;
	file*file=NULL;
	ipcbus_kshm shm={0};
	uint64_t freq=timer_read_freq(),start,took=0;
	bool alias=true;
	int r=gfx_bo_create_cached(1024,2048,4096,FORMAT_ARGB8888,&a);
	if(!r)r=gfx_bo_create_cached(1024,2048,4096,FORMAT_ARGB8888,&b);
	if(!r){
		start=timer_read_tick();
		alias=gfx_bo_alias(a,b);
		took=freq?(timer_read_tick()-start)*1000U/freq:0;
	}
	if(took>=10U)log_error("gfx2d alias check of two 8 MiB buffers took %llu ms",
		(unsigned long long)took);
	check(!r&&!alias&&took<10U,"two 8 MiB buffers are found separate in linear time");
	r=shmem_file_create("gfx2d-alias-span",PAGE_SIZE,FILE_READ|FILE_WRITE,&file);
	if(!r){
		shmem_allow_sealing(file);
		r=shmem_add_seals(file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	}
	shm=(ipcbus_kshm){.file=file,.size=64,.writable=true};
	if(!r)r=gfx_bo_import(&shm,16,1,64,FORMAT_ARGB8888,&left);
	shm.offset=64;
	if(!r)r=gfx_bo_import(&shm,16,1,64,FORMAT_ARGB8888,&right);
	shm.offset=32;
	if(!r)r=gfx_bo_import(&shm,16,1,64,FORMAT_ARGB8888,&middle);
	check(!r&&!gfx_bo_alias(left,right)&&gfx_bo_alias(left,middle)&&
		gfx_bo_alias(middle,right),
		"buffers in one page alias only where their bytes overlap");
	gfx_bo_put(middle),gfx_bo_put(right),gfx_bo_put(left);
	if(file)file_unref(file);
	gfx_bo_put(b),gfx_bo_put(a);
}

static void gfx2d_test_timeline(gfx2d_test_engine*t,gfx_bo*src,gfx_bo*dst){
	gfx2d_queue*a=gfx2d_queue_create(),*b=gfx2d_queue_create();
	gfx2d_op fill={.dst=src,.cmd={.op=GFX2D_FILL,.to={0,0,8,6},.argb=0xff13579b}};
	gfx2d_op copy={.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,8,6},.to={0,0,8,6}}};
	uint64_t first=0,second=0,last=0,queued=0;
	display_fence*producer=NULL,*failed_fence=NULL;
	if(!a||!b){check(false,"gfx2d creates independent queues");goto out;}
	completion_reinit(&t->entered),completion_reinit(&t->release);
	__atomic_store_n(&t->gate,true,__ATOMIC_RELEASE);
	int r=gfx2d_submit(a,&fill,1,NULL,0,&first);
	if(!r)r=selftest_wait_completion(&t->entered);
	check(!r&&gfx_bo_present_claim(src,false)==EINVAL,
		"native present rejects a BO with an unfinished writer when no acquire is supplied");
	if(!r&&gfx_bo_present_claim(src,true)==0)gfx_bo_present_release(src);
	{
		display_fence*old=NULL;
		gfx2d_op rollback_ops[3]={
			{.dst=src,.cmd={.op=GFX2D_FILL,.to={0,0,2,2},.argb=0xff010203}},
			{.dst=src,.cmd={.op=GFX2D_FILL,.to={2,0,2,2},.argb=0xff040506}},
			{.dst=dst,.cmd={.op=GFX2D_FILL,.to={0,0,2,2},.argb=0xff070809}},
		};
		if(!r)r=gfx2d_queue_fence(a,first,&old);
		if(!r)r=gfx_bo_present_claim(dst,false);
		int failed=r? r:gfx2d_submit(a,rollback_ops,ARRAY_SIZE(rollback_ops),
			NULL,0,&queued);
		check(failed==EBUSY&&gfx_bo_present_claim(src,false)==EINVAL,
			"multi-destination rollback preserves the prior writer token");
		if(failed==EBUSY)gfx_bo_present_release(dst);
		display_fence_put(old);
	}
	{
		display_fence*old=NULL;
		if(!r)r=gfx2d_queue_fence(a,first,&old);
		if(!r)r=gfx2d_submit(a,&fill,1,NULL,0,&queued);
		check(!r&&gfx_bo_present_claim_fence(src,old)==EINVAL,
			"present rejects an acquire fence that predates the newest writer");
		display_fence_put(old);
	}
	if(!r)r=gfx2d_submit(b,&copy,1,a,first,&second);
	fill.cmd.argb=0xff2468ac;
	if(!r)r=gfx2d_submit(a,&fill,1,b,second,&last);
	check(!r&&first==1&&second==1&&last==3&&
		gfx2d_wait(a,first,0)==ETIMEDOUT&&gfx2d_wait(b,second,1)==ETIMEDOUT,
		"gfx2d asynchronous submit and cross-queue waits do not signal early");
	check(!r&&!gfx2d_queue_fence(a,first,&producer)&&
		display_fence_wait(producer,0)==EAGAIN,
		"exported producer fences wait for actual execution");
	check(gfx2d_queue_fence(a,last+1,&failed_fence)==EINVAL&&!failed_fence,
		"producer fence export rejects an unsubmitted timeline point");
	complete_all(&t->release);
	check(!r&&!gfx2d_wait(a,last,2000)&&!gfx2d_wait(b,second,0)&&
		((uint8_t*)dst->cpu)[1]==0x13&&((uint8_t*)src->cpu)[1]==0x24,
		"gfx2d preserves A1 to B1 to A2 ordering and copies submitted commands");
	/* A dependent submission retains its BOs and its acquire queue. */
	gfx2d_queue_destroy(a),a=NULL;
	check(!display_fence_wait(producer,1000),"producer fence survives its queue destruction");
	check(!gfx2d_wait(b,second,0),"gfx2d completed points survive acquire queue destruction");
	t->error=EIO;
	r=gfx2d_submit(b,&copy,1,NULL,0,&last);
	check(!r&&gfx2d_wait(b,last,2000)==EIO&&gfx2d_wait(b,second,0)==0&&
		gfx2d_submit(b,&copy,1,NULL,0,&first)==EIO,"gfx2d signals execution errors without changing earlier results");
	check(!r&&!gfx2d_queue_fence(b,last,&failed_fence)&&display_fence_wait(failed_fence,0)==EIO,
		"exporting an already failed producer preserves its error");
	t->error=0;
	memset(dst->cpu,0,dst->size);
	r=gfx2d_submit(b,&copy,1,NULL,0,&first);
	check(!r&&!gfx2d_wait(b,first,2000)&&((uint8_t*)dst->cpu)[1]==0x24&&gfx2d_wait(b,last,0)==EIO,
		"gfx2d goes on once the submitter was told of a failure, which stays failed");
	/* A client revoke must release a real infinite Wait while work is in flight. */
	gfx2d_queue*cancelled=gfx2d_queue_create();
	completion wait_started;
	task*waiter=NULL;
	bool waiter_joined=false;
	gfx2d_cancel_wait wait={0};
	if(cancelled){
		completion_reinit(&t->entered);
		completion_reinit(&t->release);
		completion_init(&wait_started,"gfx2d-cancel-wait-started");
		wait=(struct gfx2d_cancel_wait){.queue=cancelled,.started=&wait_started};
		/* The worker pauses in the engine, making the cancellation race repeatable. */
		__atomic_store_n(&t->gate,true,__ATOMIC_RELEASE);
		r=gfx2d_submit(cancelled,&fill,1,NULL,0,&wait.sequence);
		if(!r)r=selftest_wait_completion(&t->entered);
		if(!r){
			waiter=task_create_kernel_ex("gfx2d-cancel-wait",gfx2d_cancel_wait_worker,
				&wait,TASK_PRIORITY_DEFAULT,false);
		}
		if(waiter){
			int start_error=task_start(waiter);
			if(start_error){
				task_free(waiter);
				waiter=NULL;
				r=start_error;
			}else r=selftest_wait_completion(&wait_started);
		}
		if(!r)gfx2d_queue_cancel(cancelled);
		if(waiter){
			int joined=task_join(waiter,NULL);
			waiter_joined=true;
			check(!r&&!joined&&wait.result==ESHUTDOWN,
				"Gfx2D queue cancellation wakes a concurrent infinite Wait");
		}else if(!r){
			check(false,"Gfx2D starts the concurrent infinite Wait worker");
			r=ENOMEM;
		}
		complete_all(&t->release);
		if(waiter&&!waiter_joined)(void)task_join(waiter,NULL);
		gfx2d_queue_destroy(cancelled);
	}else check(false,"Gfx2D allocates a cancellation queue");
out:
	display_fence_put(producer),display_fence_put(failed_fence);
	gfx2d_queue_destroy(a);
	gfx2d_queue_destroy(b);
}

static void gfx2d_test_batch(gfx_bo*src,gfx_bo*dst){
	gfx2d_batch_buffers*buffers=zalloc(sizeof(*buffers));
	gfx2d_queue*q=NULL;
	if(!buffers){
		check(false,"gfx2d allocates batch test buffers");
		return;
	}
	gfx2d_op*ops=buffers->ops,*mixed=buffers->mixed,*aliases=buffers->aliases;
	gfx2d_test_engine state={0};
	gfx2d_engine engine={.name="batch-cpu",.ops=&gfx2d_test_batch_ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&state};
	q=gfx2d_queue_create();
	ops[0]=(gfx2d_op){.dst=src,.cmd={.op=GFX2D_FILL,.to={0,0,8,6},.argb=0xff123456}};
	ops[1]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,8,6},.to={0,0,8,6}}};
	uint64_t seq=0,hw=0,sw=0;
	if(q){
		check(!engine.registered&&gfx2d_check_batch(ops,2)==ENOTSUP,
			"unpublished validation engine cannot be selected by normal rendering");
		state.batch_error=EIO;
		check(gfx2d_engine_test_batch(&engine,ops,2)==EIO&&!engine.registered&&
			!state.calls&&state.maps==state.unmaps,
			"failed private batch validation keeps software fallback and releases mappings");
		state=(gfx2d_test_engine){0};
		check(!gfx2d_engine_test_batch(&engine,ops,2)&&!engine.registered&&state.batches==1&&
			state.calls==2&&state.maps==state.unmaps,
			"pixel and batch validation runs before publishing the engine");
		state=(gfx2d_test_engine){0};
		state.reject_copy=true;
		check(gfx2d_engine_test_batch(&engine,ops,2)==ENOTSUP&&!state.maps&&!state.calls,
			"unsupported private operations fail before any mapping or pixel writes");
		state=(gfx2d_test_engine){0};
	}
	int r=q?gfx2d_engine_register(&engine):ENOMEM;
	check(!r,"gfx2d registers a batch engine");
	if(r)goto out;
	check(gfx2d_check_batch(ops,2)==ENOTSUP&&!state.calls&&!state.maps,
		"preflight excludes an engine without hardware validation");
	engine.validated=true;
	check(!gfx2d_check_batch(ops,2)&&!state.calls&&!state.maps&&!state.batches,
		"preflight accepts a complete frame without mapping or executing");
	state.reject_copy=true;
	check(gfx2d_check_batch(ops,2)==ENOTSUP&&!state.calls&&!state.maps,
		"preflight requires exact support for every command on one engine");
	state.reject_copy=false;
	r=gfx2d_submit(q,ops,ARRAY_SIZE(buffers->ops),NULL,0,&seq);
	if(!r)r=gfx2d_wait(q,seq,2000);
	gfx2d_queue_stats(q,&hw,&sw);
	check(!r&&state.batches==1&&state.calls==2&&state.maps==2&&state.unmaps==2&&
		hw==2&&!sw&&((uint8_t*)dst->cpu)[1]==0x12,
		"gfx2d batches ordered writes and reads with one mapping per BO");
	state.batch_error=ENOTSUP;
	check(!gfx2d_execute_batch(ops,2,&hw,&sw)&&hw==2&&!sw&&state.batches==2&&state.calls==4,
		"gfx2d replays an unsupported batch through individual engines");
	state.batch_error=EIO;
	memset(dst->cpu,0x5a,dst->size);
	check(gfx2d_execute_batch(ops,2,&hw,&sw)==EIO&&!hw&&!sw&&state.calls==4&&
		((uint8_t*)dst->cpu)[1]==0x5a&&state.maps==state.unmaps,
		"gfx2d does not replay a failed batch and releases every mapping");
	state.batch_error=0;
	engine.caps=GFX2D_CAP(GFX2D_FILL);
	check(!gfx2d_execute_batch(ops,2,&hw,&sw)&&hw==1&&sw==1&&state.batches==3&&
		((uint8_t*)dst->cpu)[1]==0x12,
		"gfx2d preserves ordering and counts a batch with mixed engine support");
	engine.caps=GFX2D_CAP_ALL;
	ops[1].dst=src;
	check(!gfx2d_execute_batch(ops,2,&hw,&sw)&&hw==1&&sw==1&&state.batches==3,
		"gfx2d keeps aliased operations on the overlap-safe reference path");
	mixed[0]=(gfx2d_op){.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,4,4},.to={0,0,4,4}}};
	mixed[1]=(gfx2d_op){.dst=src,.cmd={.op=GFX2D_FILL,.to={0,0,4,4},.argb=0xff123456}};
	mixed[2]=(gfx2d_op){.dst=dst,.cmd={.op=GFX2D_FILL,.to={0,0,4,4},.argb=0xff654321}};
	unsigned maps=state.maps,writes=state.writes,reads=state.reads;
	check(!gfx2d_accelerate_batch(mixed,ARRAY_SIZE(buffers->mixed))&&state.maps==maps+2&&
		state.writes==writes+2&&state.reads==reads,
		"a BO read before its write and repeated destinations map writable exactly once");
	maps=state.maps,writes=state.writes,reads=state.reads;
	bool writable=src->writable;
	src->writable=false;
	check(!gfx2d_accelerate_batch(mixed,1)&&state.maps==maps+2&&
		state.writes==writes+1&&state.reads==reads+1,"readonly source BOs map without write access");
	src->writable=writable;
	gfx_bo*alias=NULL;
	ipcbus_kshm shm={.file=src->memfd,.offset=src->offset+4,.size=src->size-4};
	int imported=gfx_bo_import(&shm,src->width,4,src->stride,src->format,&alias);
	aliases[0]=mixed[0];
	aliases[1]=mixed[0];
	aliases[1].src=alias;
	maps=state.maps;
	check(!imported&&gfx2d_accelerate_batch(aliases,2)==ENOTSUP&&state.maps==maps,
		"partially overlapping imported aliases are rejected before mapping or cache maintenance");
	gfx_bo_put(alias);
	gfx2d_engine_unregister(&engine);
out:
	gfx2d_queue_destroy(q);
	free(buffers);
}

typedef struct gfx2d_compositor_buffers{
	uint8_t source[3][216],actual[216],expected[216];
	display_layer_view layers[3];
}gfx2d_compositor_buffers;

static void gfx2d_test_compositor(void){
	gfx2d_compositor_buffers*buffers=zalloc(sizeof(*buffers));
	if(!buffers){
		check(false,"gfx2d allocates compositor test buffers");
		return;
	}
	uint8_t (*source)[216]=buffers->source,*actual=buffers->actual,*expected=buffers->expected;
	display_layer_view*layers=buffers->layers;
	screen output,reference;
	area dirty={{0,0},{8,6}};
	layers[0]=(display_layer_view){.info={.state={.visible=true,.opaque=true,.opacity=255},
		.width=7,.height=6,.stride=36,.buffer_size=216,.format=FORMAT_BGRA8888},.buffer=source[0]};
	layers[1]=(display_layer_view){.info={.state={.visible=true,.opaque=true,.opacity=255,.x=-1,.y=2,.corner_radius=2},
		.width=5,.height=4,.stride=24,.buffer_size=216,.format=FORMAT_BGRA8888},.buffer=source[1]};
	layers[2]=(display_layer_view){.info={.state={.visible=true,.opacity=139,.x=3,.y=-1},
		.width=4,.height=4,.stride=20,.buffer_size=216,.format=FORMAT_RGBA8888},.buffer=source[2]};
	gfx2d_test_engine state={0};
	gfx2d_engine engine={.name="compositor-test",.ops=&gfx2d_test_batch_ops,
		.caps=GFX2D_CAP_ALL,.formats=GFX2D_FORMATS,.private_data=&state};
	for(unsigned i=0;i<sizeof(buffers->source);i++)((uint8_t*)source)[i]=(i*73+19)%256;
	for(unsigned i=3;i<sizeof(buffers->source);i+=4)((uint8_t*)source)[i]=((i/4)%4)*85;
	screen_init(&output,actual,sizeof(buffers->actual),8,6,36,FORMAT_BGRA8888);
	screen_init(&reference,expected,sizeof(buffers->expected),8,6,36,FORMAT_BGRA8888);
	bool same=true;
	int r;
	for(unsigned variant=0;variant<4;variant++){
		layers[2].info.state.opaque=variant&1;
		layers[2].info.format=variant&2?FORMAT_BGRA8888:FORMAT_RGBA8888;
		memset(actual,0xa5,sizeof(buffers->actual));
		memset(expected,0xa5,sizeof(buffers->expected));
		r=display_software_compose(&reference,layers,ARRAY_SIZE(buffers->layers),&dirty);
		if(!r)r=gfx2d_engine_register(&engine);
		if(r){same=false;break;}
		r=display_software_compose(&output,layers,ARRAY_SIZE(buffers->layers),&dirty);
		gfx2d_engine_unregister(&engine);
		same&=!r&&!memcmp(actual,expected,sizeof(buffers->actual));
	}
	check(same&&state.batches==4&&state.maps==state.unmaps,
		"gfx2d compositor preserves clips, padding, opacity, corners and format conversion in one batch");
	static const struct{uint32_t argb;uint8_t opacity;bool opaque;}solid[]={
		{0x9c123456,255,false},{0x9c123456,139,false},{0xff123456,139,false},
		{0xff123456,255,false},{0x00123456,255,false},{0x9c123456,0,false},
		/* an opaque layer hides what is below, whatever alpha its pixels have */
		{0xff123456,255,true},{0x9c123456,255,true},{0x9c123456,139,true},
	};
	layers[2].info.format=FORMAT_BGRA8888;
	same=true;
	for(unsigned variant=0;variant<ARRAY_SIZE(solid)&&same;variant++){
		layers[2].info.state.opaque=solid[variant].opaque;
		layers[2].info.state.opacity=solid[variant].opacity;
		layers[2].info.state.solid_argb=solid[variant].argb;
		for(size_t i=0;i<sizeof(buffers->source[2]);i+=4)memcpy(source[2]+i,&solid[variant].argb,4);
		memset(actual,0xa5,sizeof(buffers->actual));
		memset(expected,0xa5,sizeof(buffers->expected));
		layers[2].info.state.solid=false;
		r=display_software_compose(&reference,layers,ARRAY_SIZE(buffers->layers),&dirty);
		if(!r)r=gfx2d_engine_register(&engine);
		if(r){same=false;break;}
		/* What the declaration says is drawn, not what the buffer holds. */
		layers[2].info.state.solid=true;
		memset(source[2],0x77,sizeof(buffers->source[2]));
		r=display_software_compose(&output,layers,ARRAY_SIZE(buffers->layers),&dirty);
		gfx2d_engine_unregister(&engine);
		/* a copy leaves the ignored alpha in the output, which shows none */
		if(solid[variant].opaque)for(size_t i=3;i<sizeof(buffers->actual);i+=4)actual[i]=expected[i]=255;
		same=!r&&!memcmp(actual,expected,sizeof(buffers->actual));
	}
	layers[2].info.state.solid=layers[2].info.state.opaque=false;
	check(same&&state.batches==4+ARRAY_SIZE(solid),
		"gfx2d compositor draws a layer of one colour as if it had read it, without reading it");
	memset(source[0],0xa5,sizeof(buffers->source[0]));
	for(unsigned y=0;y<4;y++)for(unsigned x=0;x<5;x++){
		uint32_t pixel=y<2?0xff0000ffU:0xff00ff00U;
		memcpy(source[0]+y*20+x*4,&pixel,sizeof(pixel));
	}
	uint32_t transparent=0x000000ffU;
	memcpy(source[0]+1*20+0*4,&transparent,sizeof(transparent));
	memcpy(source[0]+1*20+4*4,&transparent,sizeof(transparent));
	layers[0]=(display_layer_view){.info={.state={
			.visible=true,.opaque=true,.opacity=255,.x=1,.y=1,.corner_radius=1},
		.width=5,.height=4,.stride=20,.buffer_size=80,.format=FORMAT_BGRA8888,
		.geometry={.source_width=5,.source_height=2,
			.destination_width=5,.destination_height=2}},
		.buffer=source[0]};
	memset(actual,0xa5,sizeof(buffers->actual));
	memset(expected,0xa5,sizeof(buffers->expected));
	state.calls=state.maps=state.unmaps=state.batches=0;
	r=display_software_compose(&reference,layers,1,&dirty);
	if(!r)r=gfx2d_engine_register(&engine);
	if(!r){
		r=display_software_compose(&output,layers,1,&dirty);
		gfx2d_engine_unregister(&engine);
	}
	uint32_t corner,outside;
	memcpy(&corner,actual+2*36+1*4,sizeof(corner));
	memcpy(&outside,actual+3*36+1*4,sizeof(outside));
	check(!r&&!memcmp(actual,expected,sizeof(buffers->actual))&&state.batches==1&&
		corner==0xff000000U&&outside==0xff000000U,
		"gfx2d compositor confines rounded corners to a cropped destination height");
	memset(actual,0xa5,sizeof(buffers->actual));
	state.batch_error=EIO;
	r=gfx2d_engine_register(&engine);
	if(!r){
		r=display_software_compose(&output,layers,ARRAY_SIZE(buffers->layers),&dirty);
		gfx2d_engine_unregister(&engine);
	}
	check(r==EIO&&actual[0]==0xa5,"gfx2d compositor does not replay a failed GPU batch");
	free(buffers);
}

typedef struct upload_job{
	window*win;
	gfx_bo*source;
	area dirty;
}upload_job;

static int upload_worker(void*argument){
	upload_job*job=argument;
	return window_upload_bo(job->win,job->source,&job->dirty);
}

static void gfx2d_test_window_upload(void){
	uint8_t output[8*8*4];
	display_test_state display={.modes={{.width=8,.height=8,.stride=32,.format=FORMAT_RGBA8888}}};
	device dev={.driver=&display_test_driver.driver,.data=&display};
	window_config config={.width=5,.height=3,.border_width=1,.format=FORMAT_RGBA8888,
		.border_color={.value=UINT32_MAX},.opacity=255,.visible=true};
	window_compositor*compositor=NULL;
	window*win=NULL;
	gfx_bo*source=NULL;
	gfx2d_test_engine state={0};
	gfx2d_engine engine={.name="upload-model",.ops=&gfx2d_test_batch_ops,
		.caps=GFX2D_CAP_ALL,.formats=GFX2D_FORMATS,.private_data=&state};
	task*worker=NULL;
	bool registered=false;
	int result=0,r=display_device_init(&display.display,&dev,output,sizeof(output),display.modes,1,0);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_create(compositor,&config,&win);
	if(!r)r=gfx_bo_create(5,3,24,FORMAT_RGBA8888,&source);
	check(!r,"window upload creates a padded producer BO and framed cached surface");
	if(r)goto out;
	state.ownership=true;
	screen*content=window_surface_screen(win);
	memset(source->cpu,0x27,source->size);
	upload_job job={.win=win,.source=source,.dirty={{1,1},{4,2}}};
	r=upload_worker(&job);
	check((source->uncached?r==ENOTSUP:r==0),
		"unsupported NC upload returns before any CPU read fallback");
	if(!source->uncached)goto cached;
	memset(content->buffer,0,content->buffer_size);
	completion_init(&state.entered,"upload-entered");
	completion_init(&state.release,"upload-release");
	r=gfx2d_engine_register(&engine);
	if(r)goto out;
	registered=true;
	state.batch_error=EIO;
	check(upload_worker(&job)==EIO&&((uint8_t*)content->buffer)[content->stride+4]==0,
		"failed upload does not CPU-replay the damage");
	state.batch_error=0,state.gate=true;
	worker=task_create_kernel_ex("window-upload",upload_worker,&job,TASK_PRIORITY_DEFAULT,false);
	if(!worker)goto out;
	if(task_start(worker)){task_free(worker);worker=NULL;goto out;}
	r=selftest_wait_completion(&state.entered);
	check(!r&&content->changing&&window_destroy(win)==EBUSY,
		"window destruction cannot release storage while its upload fence is delayed");
	check(window_get_screen(win)==NULL,"raw CPU access cannot acquire a window during GPU upload");
	complete_all(&state.release);
	r=task_join(worker,&result);
	worker=NULL;
	check(!r&&!result&&win->bo->gpu_dirty&&win->bo->cpu_managed&&
		window_surface_screen(win)==content&&win->bo->gpu_dirty,
		"private upload and corner writes retain GPU ownership across metadata access");
	uint8_t snapshot[5*3*4];
	check(!window_surface_snapshot(win,snapshot,sizeof(snapshot),5,3,20,FORMAT_RGBA8888,NULL)&&
		!win->bo->gpu_dirty&&snapshot[24]==0x27,
		"snapshot acquires GPU pixels before CPU reads");
	check(!r&&!result&&!content->changing&&content->dirty_valid&&
		((uint8_t*)content->buffer)[content->stride+4]==0x27&&
		((uint8_t*)content->buffer)[content->stride]==0&&
		((uint8_t*)content->buffer)[content->stride+16]==0,
		"fenced upload respects producer padding, frame offset and damaged rectangle");
	check(!upload_worker(&job)&&win->bo->gpu_dirty&&window_resize(win,4,3)==0&&
		window_surface_screen(win)->width==4,
		"resize replaces retained BO storage after upload completion");
	win->bo->cpu_error=EIO;
	check(window_surface_snapshot(win,snapshot,sizeof(snapshot),4,3,16,FORMAT_RGBA8888,NULL)==EIO&&
		screen_fill_screen(content,color_red)==EIO&&window_resize(win,3,3)==EIO&&
		!content->changing&&!content->flushing,
		"unsafe DMA retirement blocks snapshots, drawing and resize without leaking state");
	win->bo->cpu_error=0;
	check(window_get_screen(win)==content&&!win->bo->cpu_managed,
		"raw screen exposure keeps conservative cache transitions for retained pointers");
cached:
	if(registered)gfx2d_engine_unregister(&engine);
	registered=false;
	gfx_bo_put(source);
	source=NULL;
	r=gfx_bo_create_cached(4,3,20,FORMAT_RGBA8888,&source);
	if(!r){
		memset(source->cpu,0x71,source->size);
		r=window_upload_bo(win,source,&(area){{0,0},{4,3}});
	}
	check(!r&&((uint8_t*)window_get_screen(win)->buffer)[0]==0x71,
		"cached producer BOs retain software upload when hardware is absent");
	completion_init(&state.entered,"cached-upload-entered");
	completion_init(&state.release,"cached-upload-release");
	if(!r)r=gfx2d_engine_register(&engine);
	if(r)goto out;
	registered=true;
	state.batch_error=EIO;
	memset(source->cpu,0x35,source->size);
	job.source=source,job.dirty=(area){{1,1},{3,2}};
	check(upload_worker(&job)==EIO&&((uint8_t*)content->buffer)[content->stride+4]==0x71,
		"cached upload does not CPU-replay a failed GPU batch");
	state.batch_error=0,state.gate=true;
	worker=task_create_kernel_ex("cached-upload",upload_worker,&job,TASK_PRIORITY_DEFAULT,false);
	if(!worker)goto out;
	if(task_start(worker)){task_free(worker);worker=NULL;goto out;}
	r=selftest_wait_completion(&state.entered);
	check(!r&&content->changing&&window_resize(win,3,2)==EBUSY,
		"cached upload pins its surface until the GPU fence completes");
	complete_all(&state.release);
	r=task_join(worker,&result);
	worker=NULL;
	check(!r&&!result&&state.batches>=2&&
		((uint8_t*)content->buffer)[content->stride+4]==0x35&&
		((uint8_t*)content->buffer)[content->stride]==0x71&&
		((uint8_t*)content->buffer)[content->stride+12]==0x71,
		"cached GPU upload preserves damage bounds and producer padding");
	state.reject_copy=true;
	unsigned batches=state.batches;
	memset(source->cpu,0x53,source->size);
	check(!upload_worker(&job)&&state.batches==batches&&
		((uint8_t*)content->buffer)[content->stride+4]==0x53,
		"cached upload retains CPU fallback when the engine rejects the copy");
	check(!window_resize(win,3,2)&&!win->bo->cpu_managed,
		"raw CPU exposure survives surface replacement");
out:
	if(worker){complete_all(&state.release);(void)task_join(worker,NULL);}
	if(registered)gfx2d_engine_unregister(&engine);
	gfx_bo_put(source);
	if(win)check(window_destroy(win)==0,"uploaded window destroys after its fence");
	if(compositor)(void)window_compositor_destroy(compositor);
	display_test_release(&display.display);
}

static void gfx2d_test_persistent_maps(void){
	gfx2d_test_engine state={0};
	gfx2d_ops ops=gfx2d_test_batch_ops;
	gfx2d_engine engine={.name="persistent-cpu",.ops=&ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&state,.validated=true};
	gfx_bo*src=NULL,*dst=NULL;
	uint64_t hw,sw;
	int r;
	ops.persistent_maps=true;
	r=gfx_bo_create(8,6,0,FORMAT_ARGB8888,&src);
	if(!r)r=gfx_bo_create(8,6,0,FORMAT_ARGB8888,&dst);
	if(!r)r=gfx2d_engine_register(&engine);
	check(!r,"gfx2d creates a persistent mapping engine and BOs");
	if(r)goto out;
	gfx2d_op commands[]={
		{.dst=src,.cmd={.op=GFX2D_FILL,.to={0,0,8,6},.argb=0xff123456}},
		{.src=src,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,8,6},.to={0,0,8,6}}},
	};
	r=gfx2d_execute_batch(commands,2,&hw,&sw);
	if(!r)r=gfx2d_execute_batch(commands,2,&hw,&sw);
	check(!r&&hw==2&&!sw&&state.maps==2&&!state.unmaps&&state.batches==2&&
		((uint8_t*)dst->cpu)[1]==0x12,"gfx2d reuses BO mappings across completed frames");
	bool hardware=false;
	check(!gfx2d_execute_counted(commands,&hardware)&&hardware&&state.maps==2&&!state.unmaps,
		"gfx2d individual operations reuse the same lifetime mapping");
	gfx_bo_put(dst);dst=NULL;
	check(state.unmaps==1,"gfx2d final BO put releases its mapping before its pages");
	gfx2d_engine_unregister(&engine);
	check(state.unmaps==2&&!src->mappings&&!engine.mappings,
		"gfx2d unregister releases surviving BO mappings after callbacks drain");
	r=gfx2d_engine_register(&engine);
	if(!r)r=gfx2d_execute_batch(commands,1,&hw,&sw);
	check(!r&&state.maps==3&&state.unmaps==2,
		"gfx2d engine registration creates a fresh mapping for a surviving BO");
out:
	gfx2d_engine_unregister(&engine);
	gfx_bo_put(src),gfx_bo_put(dst);
}

typedef struct gfx2d_retire_test{
	gfx2d_engine*engine;
	gfx2d_op op;
}gfx2d_retire_test;

static int gfx2d_retire_execute(void*arg){
	return gfx2d_execute(&((gfx2d_retire_test*)arg)->op);
}

static int gfx2d_retire_unregister(void*arg){
	gfx2d_engine_unregister(((gfx2d_retire_test*)arg)->engine);
	return 0;
}

static void gfx2d_test_delayed_retirement(void){
	gfx2d_test_engine state={.gate=true,.error=EIO};
	gfx2d_ops ops=gfx2d_test_ops;
	gfx2d_engine engine={.name="retire-cpu",.ops=&ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&state};
	gfx2d_retire_test test={.engine=&engine};
	gfx_bo*bo=NULL;
	page*p=NULL;
	task*executor=NULL,*remover=NULL;
	int result=0;
	ops.persistent_maps=true;
	completion_init(&state.entered,"retire-entered");
	completion_init(&state.release,"retire-release");
	int error=gfx_bo_create(8,6,0,FORMAT_ARGB8888,&bo);
	if(!error)error=gfx2d_engine_register(&engine);
	if(error){check(false,"create delayed retirement engine and BO");goto out;}
	test.op=(gfx2d_op){.dst=bo,.cmd={.op=GFX2D_FILL,.to={0,0,8,6}}};
	p=bo->pages[0];
	if(page_ref_inc(p)<=0){p=NULL;goto out;}
	executor=task_create_kernel_ex("gfx2d-retire-exec",gfx2d_retire_execute,&test,TASK_PRIORITY_DEFAULT,false);
	if(!executor||task_start(executor)){
		if(executor)task_free(executor);
		executor=NULL;check(false,"start delayed retirement operation");goto out;
	}
	error=selftest_wait_completion(&state.entered);
	check(!error&&!state.unmaps,"a delayed operation holds its persistent mapping");
	if(error)goto out;
	remover=task_create_kernel_ex("gfx2d-retire-remove",gfx2d_retire_unregister,&test,TASK_PRIORITY_DEFAULT,false);
	if(!remover||task_start(remover)){
		if(remover)task_free(remover);
		remover=NULL;check(false,"start concurrent engine unregister");goto out;
	}
	selftest_wait_while(__atomic_load_n(&engine.registered,__ATOMIC_ACQUIRE))task_msleep(1);
	gfx_bo_put(bo);bo=NULL;
	check(!engine.registered&&!state.unmaps&&page_ref_read(p)==3,
		"final client BO put and engine removal retain pages until the callback drains");
	complete_all(&state.release);
	(void)task_join(executor,&result);executor=NULL;
	(void)task_join(remover,NULL);remover=NULL;
	check(result==EIO&&state.unmaps==1&&page_ref_read(p)==1&&!engine.mappings,
		"a delayed error drains callbacks and releases each mapping and BO reference once");
out:
	complete_all(&state.release);
	if(executor)(void)task_join(executor,NULL);
	if(remover)(void)task_join(remover,NULL);
	gfx2d_engine_unregister(&engine);
	gfx_bo_put(bo);
	if(p&&page_ref_dec(p)==0)free_page(p);
}

static void gfx2d_test_mapping_access(void){
	gfx2d_test_engine state={0};
	gfx2d_ops ops=gfx2d_test_ops;
	gfx2d_engine engine={.name="mapping-access",.ops=&ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&state};
	gfx_bo*bo=NULL,*readonly=NULL;
	void*read=NULL,*write=NULL;
	ops.persistent_maps=true;
	int error=gfx_bo_create(8,6,0,FORMAT_ARGB8888,&bo);
	if(!error)error=gfx2d_engine_register(&engine);
	if(!error)error=gfx2d_map_bo(&engine,bo,false,&read);
	if(!error)error=gfx2d_map_bo(&engine,bo,true,&write);
	if(!error)error=gfx2d_map_bo(&engine,bo,false,&read);
	check(!error&&state.maps==2&&state.reads==1&&state.writes==1,
		"persistent BO mappings preserve read and write access separately");
	if(!error){
		ipcbus_kshm shm={.file=bo->memfd,.size=bo->size};
		error=gfx_bo_import(&shm,bo->width,bo->height,bo->stride,bo->format,&readonly);
		check(!error&&gfx2d_map_bo(&engine,readonly,true,&write)==EACCES,
			"a read-only BO import cannot acquire a device write mapping");
	}
	gfx2d_engine_unregister(&engine);
	check(!error&&state.unmaps==2,"engine teardown releases both access mappings once");
	gfx_bo_put(readonly),gfx_bo_put(bo);
}

void test_gfx2d(void){
	gfx_bo*src=NULL,*dst=NULL;
	gfx2d_queue*q=NULL;
	gfx2d_test_engine state={0};
	gfx2d_engine engine={.name="async-cpu",.ops=&gfx2d_test_ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&state};
	size_t workers=gfx2d_test_workers();
	int r=gfx_bo_create(8,6,40,FORMAT_ARGB8888,&src);
	if(!r)r=gfx_bo_create(8,8,40,FORMAT_ARGB8888,&dst);
	if(!r&&!(q=gfx2d_queue_create()))r=ENOMEM;
	check(!r,"gfx2d creates BOs and a queue");
	if(r)goto out;
	bool lazy=workers!=SIZE_MAX&&gfx2d_test_workers()==workers;
	for(unsigned i=0;i<src->size;i++)((uint8_t*)src->cpu)[i]=(i*73+19)%256;
	gfx2d_test_validation(q,src,dst);
	lazy&=gfx2d_test_workers()==workers;
	gfx2d_test_pixels(q,src,dst);
	check(lazy&&gfx2d_test_workers()==workers+1,"gfx2d creates one worker only after its first valid submit");
	gfx2d_test_convert(q,src);
	gfx2d_test_import(q,src);
	gfx2d_test_dma_shm_alias(q);
	gfx2d_test_alias_scale();
	completion_init(&state.entered,"gfx2d-entered");
	completion_init(&state.release,"gfx2d-release");
	r=gfx2d_engine_register(&engine);
	check(!r,"gfx2d registers the async-CPU test engine");
	if(!r){
		gfx2d_test_pixels(q,src,dst);
		gfx2d_test_convert(q,src);
		gfx2d_test_timeline(&state,src,dst);
		gfx2d_engine_unregister(&engine);
		check(state.calls>=24&&state.maps==state.unmaps,"gfx2d balances per-engine maps across delayed execution and errors");
	}
	gfx2d_test_batch(src,dst);
	gfx2d_test_compositor();
	gfx2d_test_window_upload();
	gfx2d_test_persistent_maps();
	gfx2d_test_delayed_retirement();
	gfx2d_test_mapping_access();
out:
	gfx2d_queue_destroy(q);
	gfx_bo_put(src);
	gfx_bo_put(dst);
}
