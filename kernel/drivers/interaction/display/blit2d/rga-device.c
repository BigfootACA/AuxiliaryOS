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
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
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
	uint32_t intr;
	(void)irq;
	if(unlikely(!rga))return false;
	intr=rga_read(rga,RGA_INT)&0xfU;
	rga_mod(rga,RGA_INT,intr<<4,0xfU<<4);
	if(intr&0x4U){
		rga->job_error=false;
		complete(&rga->job_done);
	}else if(intr){
		rga->job_error=true;
		complete(&rga->job_done);
	}
	return true;
}

static int rga_pulse_reset(reset_control*reset){
	int r;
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
	if(rga->cmdbuf)vfree(rga->cmdbuf);
	if(rga->src_desc)vfree(rga->src_desc);
	if(rga->dst_desc)vfree(rga->dst_desc);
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
	if(!rga->cmdbuf_phys||!rga->src_desc_phys||!rga->dst_desc_phys){
		rga_free_tables(rga);
		RET(EFAULT);
	}
	memzero(rga->src_desc,desc_bytes);
	memzero(rga->dst_desc,desc_bytes);
	return 0;
}

static int rga_run_job(rockchip_rga*rga){
	int r;
	if(unlikely(!rga||!rga->ready))RET(ENODEV);
	if((r=mutex_lock(&rga->job_lock))!=0)return r;
	if((r=rga_enable_clocks(rga))!=0)goto unlock;
	r=rga_hw_submit(rga);
	rga_disable_clocks(rga);
unlock:
	mutex_unlock(&rga->job_lock);
	return r;
}

static bool rga_hw_size_supported(uint64_t width,uint64_t height){
	return width>=RGA_MIN_WIDTH&&height>=RGA_MIN_HEIGHT&&
		width<=8192U&&height<=8192U;
}

int rockchip_rga_hw_fill(
	void*buffer,size_t buffer_size,size_t stride,color_format format,
	uint64_t x,uint64_t y,uint64_t width,uint64_t height,color fill
){
	rockchip_rga*rga=rga_singleton;
	rga_hw_format hw;
	size_t desc_count;
	uint32_t dst_base;
	int r;
	if(unlikely(!rga||!rga->ready||!buffer))RET(ENODEV);
	if(!rga_hw_size_supported(width,height))RET(ENOTSUP);
	if((r=rga_hw_format_from_color(format,&hw))!=0)return r;
	if((r=rga_hw_map_contiguous(
		buffer,buffer_size,rga->dst_desc,RGA_MMU_DESC_MAX,&desc_count
	))!=0)return r;
	dst_base=(uint32_t)(y*stride+x*hw.bytes);
	rga_hw_build_fill(rga,&hw,dst_base,(uint32_t)stride,(uint32_t)width,(uint32_t)height,fill);
	return rga_run_job(rga);
}

int rockchip_rga_hw_copy(
	void*dst,size_t dst_size,size_t dst_stride,color_format format,
	uint64_t dst_x,uint64_t dst_y,
	const void*src,size_t src_size,size_t src_stride,
	uint64_t src_x,uint64_t src_y,uint64_t width,uint64_t height
){
	rockchip_rga*rga=rga_singleton;
	rga_hw_format hw;
	size_t src_desc_count,dst_desc_count;
	uint32_t src_base,dst_base;
	int r;
	if(unlikely(!rga||!rga->ready||!dst||!src))RET(ENODEV);
	if(!rga_hw_size_supported(width,height))RET(ENOTSUP);
	if((r=rga_hw_format_from_color(format,&hw))!=0)return r;
	if((r=rga_hw_map_contiguous(
		src,src_size,rga->src_desc,RGA_MMU_DESC_MAX,&src_desc_count
	))!=0)return r;
	if((r=rga_hw_map_contiguous(
		dst,dst_size,rga->dst_desc,RGA_MMU_DESC_MAX,&dst_desc_count
	))!=0)return r;
	src_base=(uint32_t)(src_y*src_stride+src_x*hw.bytes);
	dst_base=(uint32_t)(dst_y*dst_stride+dst_x*hw.bytes);
	rga_hw_build_bitblt(
		rga,&hw,src_base,dst_base,
		(uint32_t)src_stride,(uint32_t)dst_stride,
		(uint32_t)width,(uint32_t)height
	);
	return rga_run_job(rga);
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
	rga->ready=false;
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
	rga_singleton=NULL;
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
