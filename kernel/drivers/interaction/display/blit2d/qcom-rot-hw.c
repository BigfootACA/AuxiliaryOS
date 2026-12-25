/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Qualcomm SDE rotator memory-to-memory blit programming.
 * Block layout follows SDM845 downstream sde_rotator_r1_* sources.
 */

#define TAG "qcom-sde-rot"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task-api.h>
#include<kernel/video/color.h>
#include"../qcom/format.h"
#include"qcom-rot-hw.h"
#include"qcom-rot-private.h"

static inline void rot_write(qcom_sde_rotator*rot,uint32_t base,unsigned reg,uint32_t value){
	mmio_write32(rot->mdp+base+reg,value);
}

static inline uint32_t rot_read(qcom_sde_rotator*rot,uint32_t base,unsigned reg){
	return mmio_read32(rot->mdp+base+reg);
}

#ifdef CONFIG_SELFTEST
void(*qcom_rot_test_timeout_hook)(qcom_sde_rotator*rot);
void(*qcom_rot_test_abandon_hook)(qcom_sde_rotator*rot);
#endif

/* The job's end, or its failure; one still running leaves ready false and *busy true. */
static int qcom_rot_hw_wait(qcom_sde_rotator*rot,bool*busy){
	uintn_t flags;
	uint32_t status;
	int r;
	*busy=false;
	do{
		r=wait_for_completion_timeout(&rot->job_done,QCOM_ROT_JOB_TIMEOUT_MS);
	}while(r==EINTR);
	if(!r)return rot->job_error?EIO:0;
#ifdef CONFIG_SELFTEST
	if(qcom_rot_test_timeout_hook)qcom_rot_test_timeout_hook(rot);
#endif
	/* From here the interrupt of this job ends nothing. */
	flags=spinlock_lock_irqsave(&rot->irq_lock);
	/* The interrupt may have ended the job since the wait gave up, its status cleared with it. */
	if(!rot->active){
		spinlock_unlock_irqrestore(&rot->irq_lock,flags);
		return rot->job_error?EIO:0;
	}
	rot->active=false;
	status=rot_read(rot,0,QCOM_ROT_REG_INTR_STATUS);
	if(status&QCOM_ROT_INTR_WB0_DONE)rot_write(rot,0,QCOM_ROT_REG_INTR_CLEAR,QCOM_ROT_INTR_WB0_DONE);
	spinlock_unlock_irqrestore(&rot->irq_lock,flags);
	if(status&QCOM_ROT_INTR_WB0_DONE)return 0;
#ifdef CONFIG_SELFTEST
	if(qcom_rot_test_abandon_hook)qcom_rot_test_abandon_hook(rot);
#endif
	/* No reset of this block is documented: the job is left to finish, and the rotator is not used again. */
	rot_write(rot,0,QCOM_ROT_REG_INTR_EN,0);
	rot->ready=false;
	*busy=true;
	log_error("job timed out; the rotator is disabled and its caller held until the job ends");
	return r;
}

static void qcom_rot_program_pipe(
	qcom_sde_rotator*rot,const qcom_mdp_format*fmt,
	uint32_t src_addr,size_t src_stride,
	uint32_t src_x,uint32_t src_y,uint32_t width,uint32_t height,
	uint32_t color,bool solid
){
	uint32_t src_size=(height<<16)|width;
	uint32_t src_xy=(src_y<<16)|src_x;
	uint32_t format=fmt->src_format;
	uint32_t ystride=(uint32_t)src_stride;
	if(solid){
		format|=QCOM_ROT_SSPP_SOLID_FILL;
		rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_CONSTANT,color);
	}
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_SIZE,src_size);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_IMG_SIZE,src_size);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_XY,src_xy);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_OUT_SIZE,src_size);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_OUT_XY,0);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC0_ADDR,src_addr);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_YSTRIDE0,ystride);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_FORMAT,format);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_UNPACK,fmt->unpack);
	rot_write(rot,QCOM_ROT_SDM845_SSPP_DMA0,QCOM_ROT_SSPP_SRC_OP_MODE,QCOM_ROT_SSPP_PE_OVERRIDE);
}

static void qcom_rot_program_wb(
	qcom_sde_rotator*rot,const qcom_mdp_format*fmt,
	uint32_t dst_addr,size_t dst_stride,
	uint32_t dst_x,uint32_t dst_y,uint32_t width,uint32_t height
){
	uint32_t out_size=(height<<16)|width;
	uint32_t ystride=(uint32_t)dst_stride;
	dst_addr+=(uint32_t)((uint64_t)dst_y*dst_stride+(uint64_t)dst_x*fmt->bytes);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST_FORMAT,fmt->src_format);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST_OP_MODE,QCOM_ROT_WB_ROT_EN);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST_PACK,fmt->unpack);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST0_ADDR,dst_addr);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST_YSTRIDE0,ystride);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_OUT_SIZE,out_size);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_ALPHA_X_VALUE,0xffU);
	rot_write(rot,QCOM_ROT_SDM845_WB0,QCOM_ROT_WB_DST_WRITE_CFG,0);
}

static int qcom_rot_hw_run(
	qcom_sde_rotator*rot,const qcom_mdp_format*fmt,
	uint32_t src_addr,size_t src_stride,
	uint32_t dst_addr,size_t dst_stride,
	uint32_t src_x,uint32_t src_y,
	uint32_t dst_x,uint32_t dst_y,
	uint32_t width,uint32_t height,
	uint32_t color,bool solid
){
	uint32_t flush;
	uintn_t flags;
	bool busy;
	int r;
	if(unlikely(!rot||!rot->ready||!fmt||!width||!height))RET(EINVAL);
	if((r=mutex_lock(&rot->job_lock))!=0)return r;
	/* The job ahead may have given up on the path meanwhile. */
	if(!rot->ready){
		mutex_unlock(&rot->job_lock);
		RET(ENODEV);
	}
	flags=spinlock_lock_irqsave(&rot->irq_lock);
	completion_reinit(&rot->job_done);
	rot->job_error=false;
	rot_write(rot,0,QCOM_ROT_REG_INTR_CLEAR,QCOM_ROT_INTR_WB0_DONE);
	rot->active=true;
	rot->ended=false;
	spinlock_unlock_irqrestore(&rot->irq_lock,flags);
	qcom_rot_program_pipe(
		rot,fmt,src_addr,src_stride,src_x,src_y,width,height,color,solid
	);
	qcom_rot_program_wb(rot,fmt,dst_addr,dst_stride,dst_x,dst_y,width,height);
	rot_write(rot,QCOM_ROT_SDM845_CTL0,QCOM_ROT_CTL_TOP,QCOM_ROT_CTL_OP_ROT0);
	flush=QCOM_ROT_DMA0_FLUSH|QCOM_ROT_CTL_FLUSH_WB|QCOM_ROT_CTL_FLUSH_CTL;
	rot_write(rot,QCOM_ROT_SDM845_CTL0,QCOM_ROT_CTL_FLUSH,flush);
	rot_write(rot,QCOM_ROT_SDM845_CTL0,QCOM_ROT_CTL_START,1);
	r=qcom_rot_hw_wait(rot,&busy);
	mutex_unlock(&rot->job_lock);
	/* The caller unmaps and reuses the buffers once this returns: not while the rotator may still write them. */
	if(busy){
		while(!__atomic_load_n(&rot->ended,__ATOMIC_ACQUIRE)&&
			!(rot_read(rot,0,QCOM_ROT_REG_INTR_STATUS)&QCOM_ROT_INTR_WB0_DONE))task_msleep(100);
		rot_write(rot,0,QCOM_ROT_REG_INTR_CLEAR,QCOM_ROT_INTR_WB0_DONE);
	}
	return r;
}

#ifdef CONFIG_SELFTEST
int qcom_rot_test_run(qcom_sde_rotator*rot){
	static const qcom_mdp_format fmt={.bytes=4};
	return qcom_rot_hw_run(rot,&fmt,0,0,0,0,0,0,0,0,16,16,0,true);
}
#endif

int qcom_rot_hw_copy(
	uint32_t src_addr,size_t src_stride,
	uint32_t dst_addr,size_t dst_stride,
	color_format format,
	uint32_t src_x,uint32_t src_y,
	uint32_t dst_x,uint32_t dst_y,
	uint32_t width,uint32_t height
){
	qcom_sde_rotator*rot=qcom_sde_rotator_instance();
	qcom_mdp_format fmt;
	if(unlikely(!rot||!rot->ready))RET(ENODEV);
	if((qcom_mdp_format_from_color(format,&fmt))!=0)RET(ENOTSUP);
	return qcom_rot_hw_run(
		rot,&fmt,src_addr,src_stride,dst_addr,dst_stride,
		src_x,src_y,dst_x,dst_y,width,height,0,false
	);
}

int qcom_rot_hw_fill(
	uint32_t dst_addr,size_t dst_stride,color_format format,
	uint32_t x,uint32_t y,uint32_t width,uint32_t height,color fill
){
	qcom_sde_rotator*rot=qcom_sde_rotator_instance();
	qcom_mdp_format fmt;
	uint8_t pixel[4];
	if(unlikely(!rot||!rot->ready))RET(ENODEV);
	if((qcom_mdp_format_from_color(format,&fmt))!=0)RET(ENOTSUP);
	if(color_gen_pixel(format,fill,pixel)!=0)RET(ENOTSUP);
	return qcom_rot_hw_run(
		rot,&fmt,0,0,dst_addr,dst_stride,0,0,x,y,width,height,
		((uint32_t)pixel[3]<<24)|((uint32_t)pixel[2]<<16)|
			((uint32_t)pixel[1]<<8)|pixel[0],
		true
	);
}
