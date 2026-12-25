/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

int gfx2d_validate(const gfx2d_op*op){
	const struct gfx2d_cmd*c;
	uint32_t flags=0;
	if(!op)return EINVAL;
	c=&op->cmd;
	if(c->op>=GFX2D_OP_COUNT||c->reserved)return EINVAL;
	if(!gfx_bo_rect_valid(op->dst,&c->to))return EINVAL;
	if(!op->dst->writable)return EACCES;
	if(c->op>=GFX2D_ROUND_RECT)return gfx2d_paint_validate(op);
	if(op->dst->format==FORMAT_A8||(op->src&&op->src->format==FORMAT_A8))return ENOTSUP;
	if(c->op==GFX2D_SCALE)flags=GFX2D_BILINEAR;
	if(c->op==GFX2D_BLEND)flags=GFX2D_DST_OPAQUE|GFX2D_ZERO_PASSTHROUGH|
		(c->flags&GFX2D_SRC_SOLID?GFX2D_SRC_SOLID:GFX2D_SRC_OPAQUE);
	if(c->op==GFX2D_ROTATE)flags=GFX2D_FLIP_H|GFX2D_FLIP_V;
	if(c->flags&~flags)return EINVAL;
	if(c->op==GFX2D_BLEND&&c->alpha>255)return EINVAL;
	if(c->op==GFX2D_FILL||(flags&GFX2D_SRC_SOLID))return op->src?EINVAL:0;
	if(!gfx_bo_rect_valid(op->src,&c->from))return EINVAL;
	if(c->op!=GFX2D_CONVERT&&c->op!=GFX2D_BLEND&&op->src->format!=op->dst->format)return ENOTSUP;
	if(c->op==GFX2D_SCALE)return 0;
	if(c->op==GFX2D_ROTATE){
		if(c->rotation!=0&&c->rotation!=90&&c->rotation!=180&&c->rotation!=270)return EINVAL;
		if(c->rotation==90||c->rotation==270)
			return c->from.w==c->to.h&&c->from.h==c->to.w?0:EINVAL;
	}
	return c->from.w==c->to.w&&c->from.h==c->to.h?0:EINVAL;
}

static void*gfx2d_pixel(const gfx_bo*bo,uint32_t x,uint32_t y){
	return (uint8_t*)bo->cpu+y*bo->stride+x*color_format_bytes(bo->format);
}

static bool gfx2d_no_alpha(color_format fmt){
	return fmt==FORMAT_RGB565||fmt==FORMAT_BGR565||fmt==FORMAT_RGB888||fmt==FORMAT_BGR888;
}

static color gfx2d_read(const gfx_bo*bo,uint32_t x,uint32_t y){
	color c={0};
	(void)color_convert(1,1,bo->format,gfx2d_pixel(bo,x,y),FORMAT_ARGB8888,&c,NULL);
	if(gfx2d_no_alpha(bo->format))c.alpha=255;
	return c;
}

static color gfx2d_blend(color s,color d,uint32_t alpha,uint32_t flags){
	if(flags&GFX2D_SRC_OPAQUE)s.alpha=255;
	if((flags&GFX2D_ZERO_PASSTHROUGH)&&!((s.alpha*alpha+127)/255))return d;
	if(flags&GFX2D_DST_OPAQUE)d.alpha=255;
	uint32_t a=(s.alpha*alpha+127)/255,b=d.alpha*(255-a),den=a*255+b;
	color c={0};
	if(!den)return c;
	c.alpha=(den+127)/255;
	c.red=(s.red*a*255+d.red*b+den/2)/den;
	c.green=(s.green*a*255+d.green*b+den/2)/den;
	c.blue=(s.blue*a*255+d.blue*b+den/2)/den;
	return c;
}

static uint64_t gfx2d_axis(uint32_t pos,uint32_t from,uint32_t to){
	uint64_t n=(uint64_t)pos*(from-1);
	if(to<=1)return 0;
	return ((n/(to-1))<<16)+((n%(to-1))<<16)/(to-1);
}

static color gfx2d_sample(const gfx_bo*src,const struct gfx2d_rect*r,
	uint32_t x,uint32_t y,uint32_t w,uint32_t h){
	uint64_t fx=gfx2d_axis(x,r->w,w),fy=gfx2d_axis(y,r->h,h);
	uint32_t sx=fx>>16,sy=fy>>16;
	uint64_t ax=fx&65535,ay=fy&65535;
	color p[4],c;
	uint8_t*out=(uint8_t*)&c;
	p[0]=gfx2d_read(src,r->x+sx,r->y+sy);
	p[1]=gfx2d_read(src,r->x+MIN(sx+1,r->w-1),r->y+sy);
	p[2]=gfx2d_read(src,r->x+sx,r->y+MIN(sy+1,r->h-1));
	p[3]=gfx2d_read(src,r->x+MIN(sx+1,r->w-1),r->y+MIN(sy+1,r->h-1));
	for(unsigned i=0;i<4;i++){
		uint64_t top=((uint8_t*)&p[0])[i]*(65536-ax)+((uint8_t*)&p[1])[i]*ax;
		uint64_t bottom=((uint8_t*)&p[2])[i]*(65536-ax)+((uint8_t*)&p[3])[i]*ax;
		out[i]=(top*(65536-ay)+bottom*ay+(1ULL<<31))>>32;
	}
	return c;
}

static int gfx2d_alpha_byte(color_format fmt){
	switch(fmt){
		case FORMAT_ARGB8888:case FORMAT_ABGR8888:return 0;
		case FORMAT_BGRA8888:case FORMAT_RGBA8888:return 3;
		default:return -1;
	}
}

/*
 * A plain quarter, half or no turn of one pixel size: destination rows are
 * split into strips of whole 8-row blocks, run on every online CPU at once.
 */
#define GFX2D_ROTATE_BLOCK 8U
/* Below this many pixels one CPU finishes before others could start. */
#define GFX2D_ROTATE_PARALLEL_MIN (128U*1024U)

typedef struct gfx2d_rotate_job{
	const gfx_bo*src;
	const gfx_bo*dst;
	struct gfx2d_cmd c;
	size_t bytes;
}gfx2d_rotate_job;

typedef struct gfx2d_rotate_strip{
	work_struct work;
	completion done;
	const gfx2d_rotate_job*job;
	uint32_t y0,y1;
	bool queued;
}gfx2d_rotate_strip;

/* Destination (x,y) of the turned rectangle shows source (sx,sy) of from. */
static inline void gfx2d_rotate_source(const struct gfx2d_cmd*c,uint32_t x,uint32_t y,uint32_t*sx,uint32_t*sy){
	switch(c->rotation){
	case 90:*sx=y,*sy=c->from.h-1U-x;break;
	case 180:*sx=c->from.w-1U-x,*sy=c->from.h-1U-y;break;
	case 270:*sx=c->from.w-1U-y,*sy=x;break;
	default:*sx=x,*sy=y;break;
	}
}

/*
 * Eight source rows of eight 32-bit pixels, written transposed into eight
 * destination rows: both sides move in cache-line runs.
 */
static void gfx2d_rotate_block32(const gfx2d_rotate_job*job,uint32_t bx,uint32_t by){
	const struct gfx2d_cmd*c=&job->c;
	uint32_t block[GFX2D_ROTATE_BLOCK][GFX2D_ROTATE_BLOCK];
	/* The block's source corner: columns sx0.., rows sy0.. */
	uint32_t sx0=c->rotation==90?by:c->from.w-by-GFX2D_ROTATE_BLOCK;
	uint32_t sy0=c->rotation==90?c->from.h-bx-GFX2D_ROTATE_BLOCK:bx;
	for(unsigned k=0;k<GFX2D_ROTATE_BLOCK;k++)
		memcpy(block[k],gfx2d_pixel(job->src,c->from.x+sx0,c->from.y+sy0+k),sizeof(block[k]));
	for(unsigned j=0;j<GFX2D_ROTATE_BLOCK;j++){
		uint32_t row[GFX2D_ROTATE_BLOCK];
		for(unsigned i=0;i<GFX2D_ROTATE_BLOCK;i++)
			row[i]=c->rotation==90?block[GFX2D_ROTATE_BLOCK-1U-i][j]:block[i][GFX2D_ROTATE_BLOCK-1U-j];
		memcpy(gfx2d_pixel(job->dst,c->to.x+bx,c->to.y+by+j),row,sizeof(row));
	}
}

/* Destination rows [y0, y1); y0 is a multiple of the block height. */
static void gfx2d_rotate_rows(const gfx2d_rotate_job*job,uint32_t y0,uint32_t y1){
	const struct gfx2d_cmd*c=&job->c;
	const size_t bytes=job->bytes;
	uint32_t full_w=0,full_y=y0;
	if(c->rotation==0||c->rotation==180){
		for(uint32_t y=y0;y<y1;y++){
			uint8_t*to=gfx2d_pixel(job->dst,c->to.x,c->to.y+y);
			if(!c->rotation){
				memcpy(to,gfx2d_pixel(job->src,c->from.x,c->from.y+y),c->to.w*bytes);
				continue;
			}
			const uint8_t*from=gfx2d_pixel(job->src,c->from.x+c->from.w-1U,c->from.y+c->from.h-1U-y);
			if(bytes==4)for(uint32_t x=0;x<c->to.w;x++,from-=4,to+=4){
				uint32_t pixel;
				memcpy(&pixel,from,4),memcpy(to,&pixel,4);
			}else for(uint32_t x=0;x<c->to.w;x++,from-=bytes,to+=bytes)memcpy(to,from,bytes);
		}
		return;
	}
	if(bytes==4){
		full_w=c->to.w-c->to.w%GFX2D_ROTATE_BLOCK;
		for(;full_y+GFX2D_ROTATE_BLOCK<=y1;full_y+=GFX2D_ROTATE_BLOCK)
			for(uint32_t bx=0;bx<full_w;bx+=GFX2D_ROTATE_BLOCK)
				gfx2d_rotate_block32(job,bx,full_y);
	}
	/* What the blocks left: the right columns of their rows, then any rows below. */
	for(uint32_t y=y0;y<y1;y++){
		uint8_t*row=gfx2d_pixel(job->dst,c->to.x,c->to.y+y);
		for(uint32_t x=y<full_y?full_w:0;x<c->to.w;x++){
			uint32_t sx,sy;
			gfx2d_rotate_source(c,x,y,&sx,&sy);
			memcpy(row+x*bytes,gfx2d_pixel(job->src,c->from.x+sx,c->from.y+sy),bytes);
		}
	}
}

static void gfx2d_rotate_strip_work(work_struct*work){
	gfx2d_rotate_strip*strip=container_of(work,gfx2d_rotate_strip,work);
	gfx2d_rotate_rows(strip->job,strip->y0,strip->y1);
	complete(&strip->done);
}

/*
 * A plan only: workers are not bound to CPUs, so a CPU going offline after
 * this count only changes how the rows are shared, never which get turned.
 */
static unsigned gfx2d_rotate_test_cpus;

/* Selftests only: plan turns for this many CPUs instead of those online, 0 to stop. */
void gfx2d_rotate_set_test_cpus(unsigned cpus){
	__atomic_store_n(&gfx2d_rotate_test_cpus,cpus,__ATOMIC_RELAXED);
}

static unsigned gfx2d_online_cpus(void){
	unsigned count=__atomic_load_n(&gfx2d_rotate_test_cpus,__ATOMIC_RELAXED);
	if(count)return count;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=__atomic_load_n(&cpus_virt_map[i],__ATOMIC_ACQUIRE);
		if(c&&__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)==CPU_STATUS_RUNNING)count++;
	}
	return count?:1U;
}

/*
 * Each queue is made with this many workers, within the workqueue limit, and
 * as many queues as the most CPUs need, so every strip has a worker of its own.
 */
#define GFX2D_ROTATE_QUEUE_WORKERS 16U
#define GFX2D_ROTATE_QUEUES ((CPU_MAX_COUNT+GFX2D_ROTATE_QUEUE_WORKERS-1U)/GFX2D_ROTATE_QUEUE_WORKERS)

int gfx2d_rotate_strips(uint32_t width,uint32_t height,unsigned cpus){
	uint32_t blocks=(height+GFX2D_ROTATE_BLOCK-1U)/GFX2D_ROTATE_BLOCK;
	if((uint64_t)width*height<GFX2D_ROTATE_PARALLEL_MIN||!cpus)return 1;
	return (int)MIN(MIN((uint32_t)cpus,blocks),(uint32_t)CPU_MAX_COUNT);
}

/* Strip 0 is the caller's; strip i > 0 goes to the queue this returns. */
unsigned gfx2d_rotate_queue_for_strip(unsigned strip){
	return strip?(strip-1U)/GFX2D_ROTATE_QUEUE_WORKERS:0;
}

int gfx2d_rotate_strip_count(uint32_t width,uint32_t height){
	return gfx2d_rotate_strips(width,height,gfx2d_online_cpus());
}

/* Made on first use; a caller that loses the race to publish its queue drops it. */
static workqueue*gfx2d_rotate_queue(unsigned index){
	static workqueue*queues[GFX2D_ROTATE_QUEUES];
	workqueue*wq,*expected=NULL;
	if(index>=GFX2D_ROTATE_QUEUES)return NULL;
	if((wq=__atomic_load_n(&queues[index],__ATOMIC_ACQUIRE)))return wq;
	if(!(wq=alloc_workqueue("gfx2d-rotate",WQ_HIGHPRI,GFX2D_ROTATE_QUEUE_WORKERS)))return NULL;
	if(!__atomic_compare_exchange_n(&queues[index],&expected,wq,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
		destroy_workqueue(wq);
		return expected;
	}
	return wq;
}

/*
 * Rows [*y0, *y1) of strip index out of strips over height rows: the 8-row
 * blocks are shared out evenly, so with at least as many blocks as strips
 * every strip gets one or more and none is left idle.
 */
void gfx2d_rotate_strip_rows(uint32_t height,uint32_t strips,uint32_t index,uint32_t*y0,uint32_t*y1){
	uint32_t blocks=(height+GFX2D_ROTATE_BLOCK-1U)/GFX2D_ROTATE_BLOCK;
	if(!strips)strips=1;
	*y0=MIN((uint32_t)((uint64_t)blocks*index/strips)*GFX2D_ROTATE_BLOCK,height);
	*y1=MIN((uint32_t)((uint64_t)blocks*(index+1U)/strips)*GFX2D_ROTATE_BLOCK,height);
}

static gfx2d_rotate_stats gfx2d_rotate_last;
static spinlock gfx2d_rotate_last_lock=spinlock_initiator;

/* How the last parallel turn really ran: strips with rows, those queued, queues used. */
void gfx2d_rotate_last_stats(gfx2d_rotate_stats*stats){
	uintn_t flags=spinlock_lock_irqsave(&gfx2d_rotate_last_lock);
	*stats=gfx2d_rotate_last;
	spinlock_unlock_irqrestore(&gfx2d_rotate_last_lock,flags);
}

/* Strips the caller and every other online CPU run at once; the caller waits for all. */
static void gfx2d_rotate_parallel(const gfx2d_rotate_job*job){
	const uint32_t rows=job->c.to.h;
	uint32_t strips=(uint32_t)gfx2d_rotate_strip_count(job->c.to.w,rows),y0,y1;
	gfx2d_rotate_stats stats={.strips=1};
	uint64_t queues_used=0;
	uintn_t flags;
	gfx2d_rotate_strip*work=NULL;
	if(strips>1&&!(work=calloc(strips-1U,sizeof(*work))))strips=1;
	for(uint32_t i=1;i<strips;i++){
		gfx2d_rotate_strip*strip=&work[i-1U];
		workqueue*wq=gfx2d_rotate_queue(gfx2d_rotate_queue_for_strip(i));
		gfx2d_rotate_strip_rows(rows,strips,i,&strip->y0,&strip->y1);
		strip->job=job;
		completion_init(&strip->done,"gfx2d-rotate-strip");
		INIT_WORK(&strip->work,gfx2d_rotate_strip_work);
		/* Without its queue a strip is the caller's too, after its own. */
		strip->queued=strip->y0<strip->y1&&wq&&queue_work(wq,&strip->work);
		if(strip->y0<strip->y1)stats.strips++;
		if(strip->queued){
			stats.queued++;
			queues_used|=UINT64_C(1)<<gfx2d_rotate_queue_for_strip(i);
		}
	}
	gfx2d_rotate_strip_rows(rows,strips,0,&y0,&y1);
	gfx2d_rotate_rows(job,y0,y1);
	for(uint32_t i=1;i<strips;i++){
		gfx2d_rotate_strip*strip=&work[i-1U];
		if(strip->queued)(void)wait_for_completion_uninterruptible(&strip->done);
		else if(strip->y0<strip->y1)gfx2d_rotate_rows(job,strip->y0,strip->y1);
	}
	for(;queues_used;queues_used&=queues_used-1U)stats.queues++;
	flags=spinlock_lock_irqsave(&gfx2d_rotate_last_lock);
	gfx2d_rotate_last=stats;
	spinlock_unlock_irqrestore(&gfx2d_rotate_last_lock,flags);
	free(work);
}

static int gfx2d_cpu_run(const gfx2d_op*op,bool fast){
	struct gfx2d_cmd c;
	gfx_bo view,*src,*dst;
	void*snapshot=NULL;
	size_t bytes;
	int r=0;
	CHKRET(gfx2d_validate(op));
	CHKRET(gfx_bo_cpu_acquire(op->src));
	CHKRET(gfx_bo_cpu_acquire(op->dst));
	if(op->cmd.op>=GFX2D_ROUND_RECT)return gfx2d_paint_exec(op);
	c=op->cmd,src=op->src,dst=op->dst;
	bytes=color_format_bytes(dst->format);
	/* A plain turn between buffers of one format: blocks, in parallel. */
	if(fast&&c.op==GFX2D_ROTATE&&!c.flags&&bytes>=1&&bytes<=4&&src->format==dst->format&&
		!gfx_bo_alias(src,dst)){
		gfx2d_rotate_job job={.src=src,.dst=dst,.c=c,.bytes=bytes};
		gfx2d_rotate_parallel(&job);
		return 0;
	}
	if(src&&gfx_bo_alias(src,dst)){
		size_t row=c.from.w*color_format_bytes(src->format);
		if(!(snapshot=malloc(row*c.from.h)))return ENOMEM;
		for(uint32_t y=0;y<c.from.h;y++)
			memcpy((uint8_t*)snapshot+y*row,gfx2d_pixel(src,c.from.x,c.from.y+y),row);
		view=*src,view.cpu=snapshot,view.stride=row;
		src=&view,c.from.x=0,c.from.y=0;
	}
	for(uint32_t y=0;y<c.to.h&&!r;y++){
		uint8_t*row=gfx2d_pixel(dst,c.to.x,c.to.y+y);
		if(fast&&c.op==GFX2D_COPY){
			pixel_copy(row,gfx2d_pixel(src,c.from.x,c.from.y+y),c.to.w*bytes);
			continue;
		}
		if(fast&&c.op==GFX2D_SCALE&&!(c.flags&GFX2D_BILINEAR)&&bytes==4&&
			(c.to.w==c.from.w*2||c.from.w==c.to.w*2)){
			uint32_t sy=(uint64_t)y*c.from.h/c.to.h;
			pixel_scale32(row,gfx2d_pixel(src,c.from.x,c.from.y+sy),c.to.w,c.from.w);
			continue;
		}
		if(fast&&c.op==GFX2D_FILL&&bytes==4){
			uint32_t pixel;
			color fill=color_gen_argb(c.argb>>24,c.argb>>16,c.argb>>8,c.argb);
			r=color_gen_pixel(dst->format,fill,&pixel);
			if(r)break;
			pixel_fill32(row,pixel,c.to.w);
			continue;
		}
		if(fast&&c.op==GFX2D_BLEND&&!c.flags&&src->format==dst->format){
			int alpha=gfx2d_alpha_byte(dst->format);
			bool opaque=alpha>=0;
			for(uint32_t x=0;opaque&&x<c.to.w;x++)opaque=row[x*4+alpha]==255;
			if(opaque){
				pixel_blend32(row,gfx2d_pixel(src,c.from.x,c.from.y+y),c.to.w,alpha,true,c.alpha);
				continue;
			}
		}
		for(uint32_t x=0;x<c.to.w;x++){
			uint32_t sx=x,sy=y;
			void*to=gfx2d_pixel(dst,c.to.x+x,c.to.y+y);
			color pixel;
			if(c.op==GFX2D_FILL){
				pixel=color_gen_argb(c.argb>>24,c.argb>>16,c.argb>>8,c.argb);
			}else if(c.op==GFX2D_SCALE&&(c.flags&GFX2D_BILINEAR)){
				pixel=gfx2d_sample(src,&c.from,x,y,c.to.w,c.to.h);
			}else{
				if(c.op==GFX2D_SCALE){
					sx=(uint64_t)x*c.from.w/c.to.w;
					sy=(uint64_t)y*c.from.h/c.to.h;
				}else if(c.op==GFX2D_ROTATE){
					/* Flips apply in destination space after clockwise rotation. */
					uint32_t tx=c.flags&GFX2D_FLIP_H?c.to.w-1-x:x;
					uint32_t ty=c.flags&GFX2D_FLIP_V?c.to.h-1-y:y;
					switch(c.rotation){
					case 90:sx=ty,sy=c.from.h-1-tx;break;
					case 180:sx=c.from.w-1-tx,sy=c.from.h-1-ty;break;
					case 270:sx=c.from.w-1-ty,sy=tx;break;
					default:sx=tx,sy=ty;break;
					}
				}
				if(c.op!=GFX2D_BLEND&&c.op!=GFX2D_CONVERT){
					memcpy(to,gfx2d_pixel(src,c.from.x+sx,c.from.y+sy),bytes);
					continue;
				}
				if(c.op==GFX2D_CONVERT){
					color_convertor_arg arg={.add_alpha=gfx2d_no_alpha(src->format),.alpha=255};
					r=color_convert(1,1,src->format,gfx2d_pixel(src,c.from.x+sx,c.from.y+sy),
						dst->format,to,&arg);
					if(r)break;
					continue;
				}
				pixel=c.flags&GFX2D_SRC_SOLID?color_gen_argb(c.argb>>24,c.argb>>16,c.argb>>8,c.argb):
					gfx2d_read(src,c.from.x+sx,c.from.y+sy);
				pixel=gfx2d_blend(pixel,gfx2d_read(dst,c.to.x+x,c.to.y+y),c.alpha,c.flags);
			}
			r=color_gen_pixel(dst->format,pixel,to);
			if(r)break;
		}
	}
	free(snapshot);
	return r;
}

int gfx2d_cpu_exec(const gfx2d_op*op){
	return gfx2d_cpu_run(op,true);
}

int gfx2d_cpu_exec_c(const gfx2d_op*op){
	return gfx2d_cpu_run(op,false);
}
