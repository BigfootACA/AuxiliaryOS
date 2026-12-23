/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm UFS controller generation quirks, gear and rate policy. */
#include "ufs-qcom.h"

#define QCOM_UFS_HS_G2 2U
#define QCOM_UFS_HS_G3 3U
#define QCOM_UFS_HS_G5 5U

static unsigned qcom_ufs_hw_major(const qcom_ufs*q){
	return q->hw_version>>28;
}

/*
 * Read the controller generation once and derive the policy that the rest
 * of the driver must follow. Controllers older than v4 only expose the
 * HS-G3 PARAM0 field as a hard-wired value.
 */
int qcom_ufs_detect_hardware(qcom_ufs*q){
	unsigned major;
	if(unlikely(!q||!q->base))return EINVAL;
	q->capabilities=qcom_ufs_read(q,UFS_REG_CAPABILITIES);
	q->hci_version=qcom_ufs_read(q,UFS_REG_VERSION);
	q->quirks=0;
	if(q->cfg&&q->cfg->generic){
		q->hw_version=0;
		return 0;
	}
	q->hw_version=qcom_ufs_read(q,QCOM_UFS_HW_VERSION);
	major=qcom_ufs_hw_major(q);
	if(major<2U||major>7U)return ENODEV;
	/* Only the match data for SM8550/SM8650 opts into the legacy doorbell quirk. */
	if(q->cfg&&q->cfg->broken_legacy_doorbell)q->quirks|=QCOM_UFS_QUIRK_BROKEN_LSDBS_CAP;
	if((q->quirks&QCOM_UFS_QUIRK_BROKEN_LSDBS_CAP)&&(q->capabilities&UFS_CAP_LEGACY_REMOVED))
		dev_debug(q->dev,"using legacy UFS doorbells despite capability %#x (controller %#x)",
			q->capabilities,q->hw_version);
	/* v2 controllers report an unusable UFSHCI version register. */
	if(major==2U){
		q->quirks|=QCOM_UFS_QUIRK_BROKEN_HCI_VERSION;
		q->hci_version=UFS_HCI_VERSION_20;
	}
	if(major>3U)q->quirks|=QCOM_UFS_QUIRK_REINIT_MAX_GEAR;
	if(major==7U&&(q->hw_version&0xffU)==0x1U)
		q->quirks|=QCOM_UFS_QUIRK_TX_EQ_EXTENDED;
	if(major>=5U){
		/*
		 * ABL leaves the UFS device version in the debug spare
		 * register. A known version means the negotiated gear is
		 * fixed for this boot, so no reinit is needed.
		 */
		q->boot_spare=qcom_ufs_read(q,QCOM_UFS_DEBUG_SPARE_CFG);
		if((q->boot_spare&QCOM_UFS_DEV_VER_MAJOR_MASK)>>
		   QCOM_UFS_DEV_VER_MAJOR_SHIFT)
			q->quirks&=~QCOM_UFS_QUIRK_REINIT_MAX_GEAR;
	}
	return 0;
}

unsigned qcom_ufs_hs_gear(qcom_ufs*q){
	unsigned major,gear;
	if(unlikely(!q||!q->base))return 0;
	major=qcom_ufs_hw_major(q);
	if(major<4U)return QCOM_UFS_HS_G3;
	gear=(qcom_ufs_read(q,QCOM_UFS_PARAM0)>>4)&7U;
	if(gear<2U||gear>5U)gear=QCOM_UFS_HS_G3;
	return gear;
}

/*
 * A DT limit may only lower the hardware capability. An invalid or empty
 * limit keeps the controller maximum instead of silently disabling HS.
 */
int qcom_ufs_set_gear_limits(qcom_ufs*q){
	uint32_t limit;
	char*rate;
	if(unlikely(!q||!q->dev))return EINVAL;
	q->gear=qcom_ufs_hs_gear(q);
	if(!q->gear)return ENODEV;
	if(of_read_u32(&q->dev->of,"limit-hs-gear",&limit)==0&&limit&&
	   limit<q->gear)q->gear=limit;
	if(q->gear<2U)q->gear=QCOM_UFS_HS_G2;
	/* v5 controllers cannot run HS-G5 at Rate-B in hardware. */
	q->rate=q->gear>=QCOM_UFS_HS_G5&&qcom_ufs_hw_major(q)==5U?1U:2U;
	rate=of_read_string(&q->dev->of,"limit-gear-rate",NULL);
	if(rate){
		if(!strcmp(rate,"rate-a"))q->rate=1;
		else if(strcmp(rate,"rate-b"))dev_warn(q->dev,"ignoring rate limit %s",rate);
		else if(q->rate!=1)q->rate=2;
		free(rate);
	}
	return 0;
}

/*
 * The PHY is always powered up with the maximum gear the controller
 * supports, except for pre-v4 controllers that only have the HS-G2
 * sequence. The negotiated gear is applied afterwards without reloading
 * the PHY, so a lower gear still costs nothing extra at init.
 */
unsigned qcom_ufs_phy_gear(qcom_ufs*q){
	unsigned dev_major;
	if(unlikely(!q))return 0;
	if(qcom_ufs_hw_major(q)<4U)return QCOM_UFS_HS_G2;
	if(qcom_ufs_hw_major(q)>=5U){
		dev_major=(q->boot_spare&QCOM_UFS_DEV_VER_MAJOR_MASK)>>
			QCOM_UFS_DEV_VER_MAJOR_SHIFT;
		/* UFS 3.1 and older need at most the HS-G4 PHY settings. */
		if(dev_major>0U&&dev_major<4U)return 4U;
	}
	return q->gear;
}

/*
 * The MPHY TX FSM must be in HIBERN8 once HCE is enabled and the PHY is
 * powered; anything else means the lane did not leave its disabled state.
 * A non-zero FSM value is reported so the caller can log the actual state.
 */
int qcom_ufs_hibern8_result(int result,uint32_t fsm){
	if(result)return result;
	if(fsm==UFS_TX_FSM_HIBERN8)return 0;
	return fsm?(int)(fsm&0xffU):EIO;
}

/*
 * A NOP OUT is retried only for transport errors; a timeout already
 * covers the full device probe window and must not be multiplied.
 */
bool qcom_ufs_dev_init_retry(unsigned attempts_left,int result){
	if(!result||result==ETIMEDOUT)return false;
	return attempts_left>1U;
}
