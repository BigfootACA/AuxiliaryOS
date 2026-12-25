/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Rockchip RGA hardware command builder.
 * Register layout follows Linux mainline drivers/media/platform/rockchip/rga/.
 */

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<errno.h>
#include<string.h>
#include<kernel/mm/page.h>
#include<kernel/mm/memory.h>
#include<kernel/video/color.h>
#include"rga-hw.h"
#include"rga-private.h"

int rga_hw_format_from_color(color_format format,rga_hw_format*result){
	if(unlikely(!result))RET(EINVAL);
	switch(format){
	case FORMAT_ARGB8888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_ABGR8888,
			.swap=RGA_COLOR_ALPHA_SWAP,
			.bytes=4,
		};
		break;
	case FORMAT_ABGR8888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_ABGR8888,
			.swap=RGA_COLOR_RB_SWAP,
			.bytes=4,
		};
		break;
	case FORMAT_BGRA8888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_ABGR8888,
			.swap=RGA_COLOR_NONE_SWAP,
			.bytes=4,
		};
		break;
	case FORMAT_RGBA8888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_ABGR8888,
			.swap=RGA_COLOR_RB_SWAP|RGA_COLOR_ALPHA_SWAP,
			.bytes=4,
		};
		break;
	case FORMAT_RGB888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_RGB888,
			.swap=RGA_COLOR_NONE_SWAP,
			.bytes=3,
		};
		break;
	case FORMAT_BGR888:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_RGB888,
			.swap=RGA_COLOR_RB_SWAP,
			.bytes=3,
		};
		break;
	case FORMAT_RGB565:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_BGR565,
			.swap=RGA_COLOR_RB_SWAP,
			.bytes=2,
		};
		break;
	case FORMAT_BGR565:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_BGR565,
			.swap=RGA_COLOR_NONE_SWAP,
			.bytes=2,
		};
		break;
	case FORMAT_ARGB1555:
		*result=(rga_hw_format){
			.hw_format=RGA_COLOR_FMT_ABGR1555,
			.swap=RGA_COLOR_RB_SWAP,
			.bytes=2,
		};
		break;
	default:RET(ENOTSUP);
	}
	return 0;
}

/* The engine's addresses, in its tables and its command buffer, are 32 bits. */
bool rga_hw_reachable(uintn_t phys,size_t size){
	return size&&(uint64_t)phys<=UINT32_MAX&&size-1U<=UINT32_MAX-(uint64_t)phys;
}

int rga_hw_map_contiguous(
	const void*buffer,size_t size,rga_dma_desc*desc,size_t desc_max,size_t*desc_count
){
	uintn_t base,start,last,page,expected;
	size_t pages,index;
	if(unlikely(!buffer||!size||!desc||!desc_count))RET(EINVAL);
	base=mm_virt_to_phys((uintn_t)buffer);
	if(unlikely(!base))RET(EFAULT);
	if(unlikely(!rga_hw_reachable(base,size)))RET(ENOTSUP);
	start=round_down(base,PAGE_SIZE);
	last=round_down(base+size-1,PAGE_SIZE);
	if(unlikely(last<start||last-start>UINTN_MAX-PAGE_SIZE))RET(EOVERFLOW);
	pages=(last-start)/PAGE_SIZE+1;
	if(unlikely(!pages||pages>desc_max))RET(ENOTSUP);
	for(index=0;index<pages;index++){
		page=start+index*PAGE_SIZE;
		expected=base+index*PAGE_SIZE;
		if(mm_virt_to_phys((uintn_t)buffer+index*PAGE_SIZE)!=expected)RET(ENOTSUP);
		desc[index].addr=(uint32_t)page;
	}
	*desc_count=pages;
	return 0;
}

static void rga_hw_cmd_write(rockchip_rga*rga,unsigned reg,uint32_t value){
	if(unlikely(!rga||!rga->cmdbuf||reg<RGA_MODE_BASE_REG))return;
	rga->cmdbuf[(reg-RGA_MODE_BASE_REG)>>2]=value;
}

static void rga_hw_cmd_set_mmu(
	rockchip_rga*rga,uintn_t src_desc_phys,uintn_t dst_desc_phys
){
	rga_hw_cmd_write(rga,RGA_MMU_SRC_BASE,(uint32_t)(src_desc_phys>>4));
	rga_hw_cmd_write(rga,RGA_MMU_SRC1_BASE,(uint32_t)(dst_desc_phys>>4));
	rga_hw_cmd_write(rga,RGA_MMU_DST_BASE,(uint32_t)(dst_desc_phys>>4));
	rga_hw_cmd_write(rga,RGA_MMU_CTRL1,0x00000777U);
}

static void rga_hw_cmd_set_alpha_disabled(rockchip_rga*rga){
	rga_hw_cmd_write(rga,RGA_ALPHA_CTRL0,0);
	rga_hw_cmd_write(rga,RGA_ALPHA_CTRL1,0);
}

void rga_hw_build_bitblt(
	rockchip_rga*rga,const rga_hw_format*format,
	uint32_t src_base,uint32_t dst_base,
	uint32_t src_stride,uint32_t dst_stride,
	uint32_t width,uint32_t height
){
	uint32_t mode,dst_info,src_vir,dst_vir,src_act,dst_act,src_info;
	if(unlikely(!rga||!format||!width||!height))return;
	memzero(rga->cmdbuf,RGA_CMDBUF_WORDS*sizeof(uint32_t));
	mode=(1U<<6)|RGA_MODE_RENDER_BITBLT;
	src_info=(uint32_t)format->hw_format|
		((uint32_t)format->swap<<4)|
		((uint32_t)RGA_SRC_ROT_MODE_0_DEGREE<<10);
	dst_info=(uint32_t)format->hw_format|
		((uint32_t)format->swap<<4)|
		((uint32_t)RGA_DST_CSC_MODE_BYPASS<<16);
	src_vir=(src_stride>>2)&0x3ffU;
	src_vir|=(src_vir<<16);
	src_act=(width-1U)|((height-1U)<<16);
	dst_vir=(dst_stride>>2)&0x7fffU;
	dst_act=(width-1U)|((height-1U)<<16);
	rga_hw_cmd_set_mmu(rga,rga->src_desc_phys,rga->dst_desc_phys);
	rga_hw_cmd_set_alpha_disabled(rga);
	rga_hw_cmd_write(rga,RGA_MODE_CTRL,mode);
	rga_hw_cmd_write(rga,RGA_SRC_INFO,src_info);
	rga_hw_cmd_write(rga,RGA_SRC_Y_RGB_BASE_ADDR,src_base);
	rga_hw_cmd_write(rga,RGA_SRC_CB_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_SRC_CR_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_SRC_VIR_INFO,src_vir);
	rga_hw_cmd_write(rga,RGA_SRC_ACT_INFO,src_act);
	rga_hw_cmd_write(rga,RGA_SRC_X_FACTOR,0);
	rga_hw_cmd_write(rga,RGA_SRC_Y_FACTOR,0);
	rga_hw_cmd_write(rga,RGA_DST_INFO,dst_info);
	rga_hw_cmd_write(rga,RGA_DST_Y_RGB_BASE_ADDR,dst_base);
	rga_hw_cmd_write(rga,RGA_DST_CB_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_DST_CR_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_DST_VIR_INFO,dst_vir);
	rga_hw_cmd_write(rga,RGA_DST_ACT_INFO,dst_act);
}

void rga_hw_build_fill(
	rockchip_rga*rga,const rga_hw_format*format,
	uint32_t dst_base,uint32_t dst_stride,
	uint32_t width,uint32_t height,color fill
){
	uint32_t mode,dst_info,dst_vir,dst_act,color_value;
	if(unlikely(!rga||!format||!width||!height))return;
	memzero(rga->cmdbuf,RGA_CMDBUF_WORDS*sizeof(uint32_t));
	mode=(1U<<6)|RGA_MODE_RENDER_RECTANGLE_FILL;
	dst_info=(uint32_t)format->hw_format|
		((uint32_t)format->swap<<4)|
		((uint32_t)RGA_DST_CSC_MODE_BYPASS<<16);
	dst_vir=(dst_stride>>2)&0x7fffU;
	dst_act=(width-1U)|((height-1U)<<16);
	color_value=((uint32_t)fill.alpha<<24)|((uint32_t)fill.red<<16)|
		((uint32_t)fill.green<<8)|fill.blue;
	rga_hw_cmd_set_mmu(rga,rga->dst_desc_phys,rga->dst_desc_phys);
	rga_hw_cmd_set_alpha_disabled(rga);
	rga_hw_cmd_write(rga,RGA_MODE_CTRL,mode);
	rga_hw_cmd_write(rga,RGA_SRC_BG_COLOR,color_value);
	rga_hw_cmd_write(rga,RGA_DST_INFO,dst_info);
	rga_hw_cmd_write(rga,RGA_DST_Y_RGB_BASE_ADDR,dst_base);
	rga_hw_cmd_write(rga,RGA_DST_CB_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_DST_CR_BASE_ADDR,0);
	rga_hw_cmd_write(rga,RGA_DST_VIR_INFO,dst_vir);
	rga_hw_cmd_write(rga,RGA_DST_ACT_INFO,dst_act);
}

#ifdef CONFIG_SELFTEST
void(*rga_test_timeout_hook)(rockchip_rga*rga);
#endif

int rga_hw_submit(rockchip_rga*rga){
	uintn_t flags;
	int r;
	if(unlikely(!rga||!rga->ready||!rga->cmdbuf))RET(EINVAL);
	rga_write(rga,RGA_CMD_BASE,(uint32_t)rga->cmdbuf_phys);
	rga_write(rga,RGA_SYS_CTRL,0);
	rga_write(rga,RGA_SYS_CTRL,0x22);
	flags=spinlock_lock_irqsave(&rga->irq_lock);
	completion_reinit(&rga->job_done);
	rga->job_error=false;
	/* Enable the interrupts, and clear the status a job before may have left. */
	rga_write(rga,RGA_INT,0x6f0);
	rga->active=true;
	spinlock_unlock_irqrestore(&rga->irq_lock,flags);
	rga_write(rga,RGA_CMD_CTRL,1);
	r=wait_for_completion_timeout(&rga->job_done,RGA_TIMEOUT_MS);
	if(!r)return rga->job_error?EIO:0;
#ifdef CONFIG_SELFTEST
	if(rga_test_timeout_hook)rga_test_timeout_hook(rga);
#endif
	/* From here the interrupt of this job ends nothing. */
	flags=spinlock_lock_irqsave(&rga->irq_lock);
	/* The interrupt may have ended the job since the wait gave up. */
	if(!rga->active)r=rga->job_error?EIO:0;
	rga->active=false;
	spinlock_unlock_irqrestore(&rga->irq_lock,flags);
	return r;
}
