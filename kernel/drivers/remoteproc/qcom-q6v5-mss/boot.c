/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm MSS QDSP6 boot finite-state machine. */

#define TAG "qcom-q6v5-mss"
#include "qcom-q6v5-mss.h"

static bool mss_v56(qcom_mss_version version){
	switch(version){
		case MSS_MDM9607:
		case MSS_MSM8909:
		case MSS_MSM8917:
		case MSS_MSM8937:
		case MSS_MSM8940:
		case MSS_MSM8953:
		case MSS_MSM8996:
		case MSS_MSM8998:
		case MSS_SDM660:return true;
		default:return false;
	}
}

int mss_boot_fsm(qcom_mss*mss){
	qcom_mss_version version=mss->desc->version;
	uint32_t value;
	int r;
	if(version==MSS_SDM845){
		value=mss_qdsp_read(mss,QDSP6SS_SLEEP)|Q6SS_CBCR_CLKEN;
		mss_qdsp_write(mss,QDSP6SS_SLEEP,value);
		if((r=mss_poll_mmio_clear(mss,QDSP6SS_SLEEP,Q6SS_CBCR_CLKOFF,Q6SS_CBCR_TIMEOUT_US))!=0)return r;
		mss_qdsp_write(mss,QDSP6SS_BOOT_CORE_START,1);
		mem_barrier();
		mss_qdsp_write(mss,QDSP6SS_BOOT_CMD,1);
		if((r=mss_poll_rmb_set(mss,RMB_MBA_MSS_STATUS,BIT(0),QDSP6_BOOT_FSM_TIMEOUT_US))!=0){
			(void)mss_reset_assert(mss);
			return r;
		}
		goto pbl_wait;
	}
	if(version==MSS_SC7180||version==MSS_SC7280){
		value=mss_qdsp_read(mss,QDSP6SS_SLEEP)|Q6SS_CBCR_CLKEN;
		mss_qdsp_write(mss,QDSP6SS_SLEEP,value);
		if((r=mss_poll_mmio_clear(mss,QDSP6SS_SLEEP,Q6SS_CBCR_CLKOFF,Q6SS_CBCR_TIMEOUT_US))!=0)return r;
		value=mss_qdsp_read(mss,QDSP6SS_XO_CBCR)|Q6SS_CBCR_CLKEN;
		mss_qdsp_write(mss,QDSP6SS_XO_CBCR,value);
		if((r=mss_poll_mmio_clear(mss,QDSP6SS_XO_CBCR,Q6SS_CBCR_CLKOFF,Q6SS_CBCR_TIMEOUT_US))!=0)return r;
		value=mss_qdsp_read(mss,QDSP6SS_CORE_CBCR)|Q6SS_CBCR_CLKEN;
		mss_qdsp_write(mss,QDSP6SS_CORE_CBCR,value);
		mss_qdsp_write(mss,QDSP6SS_BOOT_CORE_START,1);
		usleep(10);
		mem_barrier();
		mss_qdsp_write(mss,QDSP6SS_BOOT_CMD,1);
		if((r=mss_poll_rmb_set(mss,RMB_MBA_MSS_STATUS,BIT(0),QDSP6_BOOT_FSM_TIMEOUT_US))!=0){
			(void)mss_reset_assert(mss);
			return r;
		}
		goto pbl_wait;
	}
	if(mss_v56(version)){
		if(version==MSS_MDM9607||version==MSS_MSM8917||version==MSS_MSM8937||version==MSS_MSM8940)
			mss_qdsp_write(mss,QDSP6SS_STRAP_ACC,QDSP6SS_ACC_OVERRIDE_VAL_9607);
		else if(version!=MSS_MSM8909&&version!=MSS_MSM8953)
			mss_qdsp_write(mss,QDSP6SS_STRAP_ACC,QDSP6SS_ACC_OVERRIDE_VAL);
		value=mss_qdsp_read(mss,QDSP6SS_RESET_REG)|Q6SS_CORE_ARES|Q6SS_BUS_ARES_ENABLE|Q6SS_STOP_CORE;
		mss_qdsp_write(mss,QDSP6SS_RESET_REG,value);
		value=mss_qdsp_read(mss,QDSP6SS_XO_CBCR)|Q6SS_CBCR_CLKEN;
		mss_qdsp_write(mss,QDSP6SS_XO_CBCR,value);
		if((r=mss_poll_mmio_clear(mss,QDSP6SS_XO_CBCR,Q6SS_CBCR_CLKOFF,Q6SS_CBCR_TIMEOUT_US))!=0)return r;
		value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|QDSP6V56_BHS_ON;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		(void)mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG);
		usleep(1);
		if(version==MSS_SDM660){
			unsigned retry;
			for(retry=0;retry<QDSP6_BHS_CHECK_LOOPS;retry++){
				if(mss_qdsp_read(mss,QDSP6V62SS_BHS_STATUS)&QDSP6V55_BHS_EN_REST_ACK)break;
				usleep(1);
			}
			if(retry==QDSP6_BHS_CHECK_LOOPS)return ETIMEDOUT;
		}
		value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|QDSP6V56_LDO_BYP;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		if(version!=MSS_MSM8909){
			int register_offset,bit,reverse;
			value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)&~QDSP6V56_CLAMP_QMC_MEM;
			mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
			value|=Q6SS_L2DATA_STBY_N|Q6SS_SLP_RET_N;
			mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
			if(version==MSS_MSM8940||version==MSS_MSM8953||version==MSS_MSM8996)
				register_offset=QDSP6SS_MEM_PWR_CTL,bit=19,reverse=0;
			else if(version==MSS_MDM9607||version==MSS_MSM8917||version==MSS_MSM8937)
				register_offset=QDSP6SS_MEM_PWR_CTL,bit=19,reverse=6;
			else register_offset=QDSP6V6SS_MEM_PWR_CTL,bit=28,reverse=0;
			value=mss_qdsp_read(mss,(uint32_t)register_offset);
			for(;bit>=reverse;bit--){
				value|=(uint32_t)BIT(bit);
				mss_qdsp_write(mss,(uint32_t)register_offset,value);
				(void)mss_qdsp_read(mss,(uint32_t)register_offset);
				usleep(1);
			}
			for(bit=0;bit<reverse;bit++){
				value|=(uint32_t)BIT(bit);
				mss_qdsp_write(mss,(uint32_t)register_offset,value);
				(void)mss_qdsp_read(mss,(uint32_t)register_offset);
				usleep(1);
			}
		}else{
			value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|Q6SS_SLP_RET_N|
				Q6SS_L2DATA_STBY_N|Q6SS_ETB_SLP_NRET_N|QDSP6V55_MEM_BITS;
			mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
			for(unsigned bit=0;bit<=7U;bit++){
				value|=(uint32_t)BIT(bit);
				mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
			}
		}
		value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)&~QDSP6V56_CLAMP_WL;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
	}else{
		value=mss_qdsp_read(mss,QDSP6SS_RESET_REG)|Q6SS_CORE_ARES|Q6SS_BUS_ARES_ENABLE|Q6SS_STOP_CORE;
		mss_qdsp_write(mss,QDSP6SS_RESET_REG,value);
		value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|QDSS_BHS_ON|QDSS_LDO_BYP;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		(void)mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG);
		usleep(1);
		value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|Q6SS_SLP_RET_N|
			Q6SS_L2TAG_SLP_NRET_N|Q6SS_ETB_SLP_NRET_N|Q6SS_L2DATA_STBY_N;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		value|=Q6SS_L2DATA_SLP_NRET_N_2;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		value|=Q6SS_L2DATA_SLP_NRET_N_1;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		value|=Q6SS_L2DATA_SLP_NRET_N_0;
		mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
	}
	value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)&~Q6SS_CLAMP_IO;
	mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
	value=mss_qdsp_read(mss,QDSP6SS_RESET_REG)&~Q6SS_CORE_ARES;
	mss_qdsp_write(mss,QDSP6SS_RESET_REG,value);
	value=mss_qdsp_read(mss,QDSP6SS_GFMUX_CTL_REG)|Q6SS_CLK_ENABLE;
	mss_qdsp_write(mss,QDSP6SS_GFMUX_CTL_REG,value);
	value=mss_qdsp_read(mss,QDSP6SS_RESET_REG)&~Q6SS_STOP_CORE;
	mss_qdsp_write(mss,QDSP6SS_RESET_REG,value);
pbl_wait:
	r=mss_pbl_wait(mss,MSS_PBL_TIMEOUT_MS);
	if(r==-ETIMEDOUT)return ETIMEDOUT;
	return r==RMB_PBL_SUCCESS?0:EIO;
}
