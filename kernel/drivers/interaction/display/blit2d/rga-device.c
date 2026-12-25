/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Rockchip RGA platform driver and blit2d backend glue.
 */

#define TAG "rockchip-rga"
#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/task/task-api.h>
#include<kernel/video/area.h>
#include<kernel/video/screen.h>
#include"rga-private.h"

static rockchip_rga*rga_singleton;

rockchip_rga*rockchip_rga_instance(void){
	return rga_singleton;
}

bool rockchip_rga_hw_ready(void){
	return rga_singleton&&rga_singleton->ready;
}

/* Guards rga_singleton against removal, and every engine's users. */
static spinlock rga_users_lock=spinlock_initiator;

static bool rga_hold_locked(rockchip_rga*rga){
	if(!rga||!rga->ready)return false;
	rga->users++;
	return true;
}

bool rockchip_rga_hold(rockchip_rga*rga){
	uintn_t flags=spinlock_lock_irqsave(&rga_users_lock);
	bool held=rga_hold_locked(rga);
	spinlock_unlock_irqrestore(&rga_users_lock,flags);
	return held;
}

static rockchip_rga*rga_get(void){
	uintn_t flags=spinlock_lock_irqsave(&rga_users_lock);
	rockchip_rga*rga=rga_hold_locked(rga_singleton)?rga_singleton:NULL;
	spinlock_unlock_irqrestore(&rga_users_lock,flags);
	return rga;
}

void rockchip_rga_put(rockchip_rga*rga){
	uintn_t flags=spinlock_lock_irqsave(&rga_users_lock);
	/* Woken under the lock: the engine may be freed once it is let go. */
	if(!--rga->users)wait_queue_wake_all(&rga->idle);
	spinlock_unlock_irqrestore(&rga_users_lock,flags);
}

void rockchip_rga_drain(rockchip_rga*rga){
	uintn_t flags=spinlock_lock_irqsave(&rga_users_lock);
	if(rga_singleton==rga)rga_singleton=NULL;
	rga->ready=false;
	if(rga->users){
		(void)wait_queue_wait_guarded_irqsave_timeout(&rga->idle,&rga_users_lock,&flags,1000);
		if(rga->users){
			spinlock_unlock_irqrestore(&rga_users_lock,flags);
			log_error("removal waits for a job the engine has not finished");
			flags=spinlock_lock_irqsave(&rga_users_lock);
		}
		while(rga->users)(void)wait_queue_wait_guarded_irqsave_uninterruptible(&rga->idle,&rga_users_lock,&flags);
	}
	spinlock_unlock_irqrestore(&rga_users_lock,flags);
}

static int rga_enable_clocks(rockchip_rga*rga){
	int r;
	if(unlikely(!rga))RET(EINVAL);
	if(rga->clocks_on)return 0;
	if((r=clk_prepare_enable(rga->sclk))!=0)return r;
	if((r=clk_prepare_enable(rga->aclk))!=0){
		clk_disable_unprepare(rga->sclk);
		return r;
	}
	if((r=clk_prepare_enable(rga->hclk))!=0){
		clk_disable_unprepare(rga->aclk);
		clk_disable_unprepare(rga->sclk);
		return r;
	}
	rga->clocks_on=true;
	return 0;
}

static void rga_disable_clocks(rockchip_rga*rga){
	if(unlikely(!rga||!rga->clocks_on))return;
	clk_disable_unprepare(rga->hclk);
	clk_disable_unprepare(rga->aclk);
	clk_disable_unprepare(rga->sclk);
	rga->clocks_on=false;
}

static bool rga_irq_handler(unsigned irq,void*arg){
	rockchip_rga*rga=arg;
	uintn_t flags;
	uint32_t intr;
	(void)irq;
	if(unlikely(!rga))return false;
	/* Read under the lock: a late handler then sees the status of no job but the one awaited. */
	flags=spinlock_lock_irqsave(&rga->irq_lock);
	intr=rga_read(rga,RGA_INT)&0xfU;
	rga_mod(rga,RGA_INT,intr<<4,0xfU<<4);
	if(intr&&rga->active){
		rga->active=false;
		rga->job_error=!(intr&0x4U);
		complete(&rga->job_done);
	}
	spinlock_unlock_irqrestore(&rga->irq_lock,flags);
	return true;
}

#ifdef CONFIG_SELFTEST
int(*rga_test_reset_hook)(reset_control*reset);

void rga_test_irq(rockchip_rga*rga){
	(void)rga_irq_handler(0,rga);
}
#endif

static int rga_pulse_reset(reset_control*reset){
	int r;
#ifdef CONFIG_SELFTEST
	if(rga_test_reset_hook)return rga_test_reset_hook(reset);
#endif
	if(unlikely(!reset))RET(EINVAL);
	if((r=reset_control_assert(reset))!=0)return r;
	usleep(1);
	return reset_control_deassert(reset);
}

static int rga_parse_resets(rockchip_rga*rga){
	int r;
	if(unlikely(!rga))RET(EINVAL);
	rga->core_reset=reset_control_get(rga->dev,"core");
	rga->axi_reset=reset_control_get(rga->dev,"axi");
	rga->ahb_reset=reset_control_get(rga->dev,"ahb");
	if(!rga->core_reset||!rga->axi_reset||!rga->ahb_reset)return errno?:EPROBE_DEFER;
	if((r=rga_pulse_reset(rga->core_reset))!=0)return r;
	if((r=rga_pulse_reset(rga->axi_reset))!=0)return r;
	return rga_pulse_reset(rga->ahb_reset);
}

static int rga_parse_clocks(rockchip_rga*rga){
	if(unlikely(!rga))RET(EINVAL);
	rga->sclk=clk_get(rga->dev,"sclk");
	rga->aclk=clk_get(rga->dev,"aclk");
	rga->hclk=clk_get(rga->dev,"hclk");
	if(!rga->sclk||!rga->aclk||!rga->hclk)return errno?:EPROBE_DEFER;
	return 0;
}

static void rga_free_tables(rockchip_rga*rga){
	if(!rga)return;
	free(rga->cmdbuf);
	free(rga->src_desc);
	free(rga->dst_desc);
	rga->cmdbuf=NULL;
	rga->src_desc=NULL;
	rga->dst_desc=NULL;
}

static int rga_alloc_tables(rockchip_rga*rga){
	size_t desc_bytes=RGA_MMU_DESC_MAX*sizeof(rga_dma_desc);
	if(unlikely(!rga))RET(EINVAL);
	if(unlikely(!(rga->cmdbuf=memalign(PAGE_SIZE,RGA_CMDBUF_WORDS*sizeof(uint32_t)))))RET(ENOMEM);
	if(unlikely(!(rga->src_desc=memalign(PAGE_SIZE,desc_bytes)))){
		rga_free_tables(rga);
		RET(ENOMEM);
	}
	if(unlikely(!(rga->dst_desc=memalign(PAGE_SIZE,desc_bytes)))){
		rga_free_tables(rga);
		RET(ENOMEM);
	}
	rga->cmdbuf_phys=mm_virt_to_phys((uintn_t)rga->cmdbuf);
	rga->src_desc_phys=mm_virt_to_phys((uintn_t)rga->src_desc);
	rga->dst_desc_phys=mm_virt_to_phys((uintn_t)rga->dst_desc);
	if(!rga_hw_reachable(rga->cmdbuf_phys,RGA_CMDBUF_WORDS*sizeof(uint32_t))||
	   !rga_hw_reachable(rga->src_desc_phys,desc_bytes)||!rga_hw_reachable(rga->dst_desc_phys,desc_bytes)){
		rga_free_tables(rga);
		RET(EFAULT);
	}
	memzero(rga->src_desc,desc_bytes);
	memzero(rga->dst_desc,desc_bytes);
	return 0;
}

#ifdef CONFIG_SELFTEST
int rga_test_tables(rockchip_rga*rga){
	int r=rga_alloc_tables(rga);
	rga_free_tables(rga);
	return r;
}
#endif

/* Every reset is tried, and the engine counts as stopped only when all of them took. */
static bool rga_hw_stop(rockchip_rga*rga){
	int core=rga_pulse_reset(rga->core_reset);
	int axi=rga_pulse_reset(rga->axi_reset);
	int ahb=rga_pulse_reset(rga->ahb_reset);
	return !core&&!axi&&!ahb;
}

typedef struct rga_buffers{
	const void*src;
	size_t src_size;
	void*dst;
	size_t dst_size;
}rga_buffers;

#ifdef CONFIG_SELFTEST
void(*rga_test_cache_hook)(void(*op)(void*,size_t),const void*addr,size_t len);
#endif

static void rga_cache(void(*op)(void*,size_t),const void*addr,size_t len){
#ifdef CONFIG_SELFTEST
	if(rga_test_cache_hook)rga_test_cache_hook(op,addr,len);
#endif
	op((void*)addr,len);
}

/* The engine reads memory, not the CPU's cache, and writes behind it. */
static void rga_sync_for_engine(rockchip_rga*rga,const rga_buffers*buffers){
	rga_cache(cache_wb_data,rga->cmdbuf,RGA_CMDBUF_WORDS*sizeof(uint32_t));
	if(rga->src_desc)rga_cache(cache_wb_data,rga->src_desc,RGA_MMU_DESC_MAX*sizeof(rga_dma_desc));
	if(rga->dst_desc)rga_cache(cache_wb_data,rga->dst_desc,RGA_MMU_DESC_MAX*sizeof(rga_dma_desc));
	if(buffers->src)rga_cache(cache_wb_data,buffers->src,buffers->src_size);
	if(buffers->dst)rga_cache(cache_wb_inv_data,buffers->dst,buffers->dst_size);
}

/* No data cache line is longer. */
#define RGA_CACHE_LINE_MAX 256U

/* Drops the CPU's lines of memory the engine wrote. A line partly outside holds other data: cleaned as well. */
static void rga_sync_for_cpu(void*dst,size_t len){
	uintn_t start=(uintn_t)dst,end=start+len;
	uintn_t first=round_up(start,(uintn_t)RGA_CACHE_LINE_MAX),last=round_down(end,(uintn_t)RGA_CACHE_LINE_MAX);
	if(first>=last){
		rga_cache(cache_wb_inv_data,dst,len);
		return;
	}
	if(first>start)rga_cache(cache_wb_inv_data,dst,first-start);
	rga_cache(cache_inv_data,(void*)first,last-first);
	if(end>last)rga_cache(cache_wb_inv_data,(void*)last,end-last);
}

/*
 * Runs the built job, job_lock held, and drops it. The caller's buffers go back once this returns: a failed job is
 * reset away first, and one that cannot be keeps its caller and disables the engine.
 */
static int rga_finish_job(rockchip_rga*rga,const rga_buffers*buffers){
	bool busy=false,synced=false;
	int r;
	if(unlikely(!rga->ready)){
		mutex_unlock(&rga->job_lock);
		RET(ENODEV);
	}
	if((r=rga_enable_clocks(rga))==0){
		rga_sync_for_engine(rga,buffers);
		synced=true;
		if((r=rga_hw_submit(rga))!=0&&!rga_hw_stop(rga)){
			rga->ready=false;
			busy=true;
			log_error("job did not stop; the engine is disabled and its caller held until it does");
		}
		if(!busy)rga_disable_clocks(rga);
	}
	mutex_unlock(&rga->job_lock);
	if(busy){
		while(!rga_hw_stop(rga))task_msleep(100);
		rga_disable_clocks(rga);
	}
	/* What the CPU fetched of the destination meanwhile is stale; one never written back still holds its data. */
	if(synced&&buffers->dst)rga_sync_for_cpu(buffers->dst,buffers->dst_size);
	return r;
}

#ifdef CONFIG_SELFTEST
int rga_test_run(rockchip_rga*rga,const void*src,size_t src_size,void*dst,size_t dst_size){
	int r;
	if((r=mutex_lock(&rga->job_lock))!=0)return r;
	return rga_finish_job(rga,&(rga_buffers){.src=src,.src_size=src_size,.dst=dst,.dst_size=dst_size});
}
#endif

static bool rga_hw_size_supported(uint64_t width,uint64_t height){
	return width>=RGA_MIN_WIDTH&&height>=RGA_MIN_HEIGHT&&
		width<=8192U&&height<=8192U;
}

static int rga_fill_held(
	rockchip_rga*rga,void*buffer,size_t buffer_size,size_t stride,color_format format,
	uint64_t x,uint64_t y,uint64_t width,uint64_t height,color fill
){
	rga_hw_format hw;
	size_t desc_count;
	uint32_t dst_base;
	int r;
	if(unlikely(!buffer))RET(ENODEV);
	if(!rga_hw_size_supported(width,height))RET(ENOTSUP);
	if((r=rga_hw_format_from_color(format,&hw))!=0)return r;
	/* The page tables and the command buffer are the running job's until it ends. */
	if((r=mutex_lock(&rga->job_lock))!=0)return r;
	if((r=rga_hw_map_contiguous(
		buffer,buffer_size,rga->dst_desc,RGA_MMU_DESC_MAX,&desc_count
	))!=0){
		mutex_unlock(&rga->job_lock);
		return r;
	}
	dst_base=(uint32_t)(y*stride+x*hw.bytes);
	rga_hw_build_fill(rga,&hw,dst_base,(uint32_t)stride,(uint32_t)width,(uint32_t)height,fill);
	return rga_finish_job(rga,&(rga_buffers){.dst=buffer,.dst_size=buffer_size});
}

int rockchip_rga_hw_fill(
	void*buffer,size_t buffer_size,size_t stride,color_format format,
	uint64_t x,uint64_t y,uint64_t width,uint64_t height,color fill
){
	rockchip_rga*rga=rga_get();
	if(unlikely(!rga))RET(ENODEV);
	int r=rga_fill_held(rga,buffer,buffer_size,stride,format,x,y,width,height,fill);
	rockchip_rga_put(rga);
	return r;
}

static int rga_copy_held(
	rockchip_rga*rga,void*dst,size_t dst_size,size_t dst_stride,color_format format,
	uint64_t dst_x,uint64_t dst_y,
	const void*src,size_t src_size,size_t src_stride,
	uint64_t src_x,uint64_t src_y,uint64_t width,uint64_t height
){
	rga_hw_format hw;
	size_t src_desc_count,dst_desc_count;
	uint32_t src_base,dst_base;
	int r;
	if(unlikely(!dst||!src))RET(ENODEV);
	if(!rga_hw_size_supported(width,height))RET(ENOTSUP);
	if((r=rga_hw_format_from_color(format,&hw))!=0)return r;
	if((r=mutex_lock(&rga->job_lock))!=0)return r;
	if((r=rga_hw_map_contiguous(
		src,src_size,rga->src_desc,RGA_MMU_DESC_MAX,&src_desc_count
	))!=0||(r=rga_hw_map_contiguous(
		dst,dst_size,rga->dst_desc,RGA_MMU_DESC_MAX,&dst_desc_count
	))!=0){
		mutex_unlock(&rga->job_lock);
		return r;
	}
	src_base=(uint32_t)(src_y*src_stride+src_x*hw.bytes);
	dst_base=(uint32_t)(dst_y*dst_stride+dst_x*hw.bytes);
	rga_hw_build_bitblt(
		rga,&hw,src_base,dst_base,
		(uint32_t)src_stride,(uint32_t)dst_stride,
		(uint32_t)width,(uint32_t)height
	);
	return rga_finish_job(rga,&(rga_buffers){.src=src,.src_size=src_size,.dst=dst,.dst_size=dst_size});
}

int rockchip_rga_hw_copy(
	void*dst,size_t dst_size,size_t dst_stride,color_format format,
	uint64_t dst_x,uint64_t dst_y,
	const void*src,size_t src_size,size_t src_stride,
	uint64_t src_x,uint64_t src_y,uint64_t width,uint64_t height
){
	rockchip_rga*rga=rga_get();
	if(unlikely(!rga))RET(ENODEV);
	int r=rga_copy_held(rga,dst,dst_size,dst_stride,format,dst_x,dst_y,
		src,src_size,src_stride,src_x,src_y,width,height);
	rockchip_rga_put(rga);
	return r;
}

static int rockchip_rga_probe(device*dev){
	rockchip_rga*rga;
	irq_type type;
	unsigned irq;
	uint32_t version;
	int r;
	if(unlikely(!dev||!dev->res||!dev->of.match))RET(ENODEV);
	if(rga_singleton)RET(EBUSY);
	rga=dev->data;
	if(unlikely(!rga))RET(EINVAL);
	rga->dev=dev;
	rga->regs=(uint8_t*)(uintptr_t)dev->res->base;
	if((r=rga_parse_clocks(rga))!=0)return r;
	if((r=rga_parse_resets(rga))!=0)goto put_clocks;
	if((r=rga_alloc_tables(rga))!=0)goto put_clocks;
	mutex_init(&rga->job_lock,"rockchip-rga");
	completion_init(&rga->job_done,"rockchip-rga");
	spinlock_init(&rga->irq_lock);
	rga->idle=(wait_queue)wait_queue_initiator("rockchip-rga-idle");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto free_tables;
	if((r=irq_register(irq,rga_irq_handler,rga,"rockchip-rga"))!=0)goto free_tables;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	irq_enable(irq);
	rga->irq=irq;
	rga->irq_registered=true;
	if((r=rga_enable_clocks(rga))!=0)goto unregister_irq;
	version=rga_read(rga,RGA_VERSION_INFO);
	rga_disable_clocks(rga);
	dev_info(
		dev,"Rockchip RGA hardware %u.%u",
		(version>>24)&0xffU,(version>>20)&0xfU
	);
	rga_singleton=rga;
	rga->ready=true;
	return 0;

unregister_irq:
	if(rga->irq_registered){
		irq_disable(rga->irq);
		(void)irq_unregister_handler(rga->irq,rga_irq_handler,rga);
		rga->irq_registered=false;
	}
free_tables:
	rga_free_tables(rga);
put_clocks:
	clk_put(rga->hclk);
	clk_put(rga->aclk);
	clk_put(rga->sclk);
	reset_control_put(rga->ahb_reset);
	reset_control_put(rga->axi_reset);
	reset_control_put(rga->core_reset);
	rga->hclk=NULL;
	rga->aclk=NULL;
	rga->sclk=NULL;
	rga->ahb_reset=NULL;
	rga->axi_reset=NULL;
	rga->core_reset=NULL;
	return r;
}

static int rockchip_rga_remove(device*dev){
	rockchip_rga*rga=dev?dev->data:NULL;
	if(unlikely(!rga||rga_singleton!=rga))RET(EINVAL);
	/* The job's interrupt and tables are needed until its caller is gone. */
	rockchip_rga_drain(rga);
	if(rga->irq_registered){
		irq_disable(rga->irq);
		(void)irq_unregister_handler(rga->irq,rga_irq_handler,rga);
		rga->irq_registered=false;
	}
	rga_disable_clocks(rga);
	rga_free_tables(rga);
	clk_put(rga->hclk);
	clk_put(rga->aclk);
	clk_put(rga->sclk);
	reset_control_put(rga->ahb_reset);
	reset_control_put(rga->axi_reset);
	reset_control_put(rga->core_reset);
	return 0;
}

static const of_match rockchip_rga_of_match[]={
	{.compatible="rockchip,rk3288-rga"},
	{.compatible="rockchip,rk3399-rga"},
	{.compatible="rockchip,rk3228-rga"},
	{.compatible="rockchip,rk3568-rga"},
	{.compatible="rockchip,rk3588-rga"},
	{},
};

static driver rockchip_rga_driver={
	.id="rockchip-rga",
	.name="Rockchip RGA 2D accelerator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_rga),
	.probe=rockchip_rga_probe,
	.remove=rockchip_rga_remove,
	.of=(of_match*)rockchip_rga_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rockchip_rga_driver);
