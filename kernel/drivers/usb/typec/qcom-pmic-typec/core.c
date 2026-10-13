/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Qualcomm PM8150B/PMI632-family PMIC Type-C and USB-PD PHY. */

#define TAG "qcom-pmic-typec"
#include"qcom-pmic-typec.h"

const char*const pmic_typec_irq_names[PMIC_TYPEC_MAX_IRQS]={
	"or-rid-detect-change","vpd-detect","cc-state-change","vconn-oc",
	"vbus-change","attach-detach","legacy-cable-detect",
	"try-snk-src-detect","sig-tx","sig-rx","msg-tx","msg-rx",
	"msg-tx-failed","msg-tx-discarded","msg-rx-discarded","fr-swap",
};

static int pmic_typec_access(qcom_pmic_typec*tc,uint16_t base,unsigned offset,void*buffer,size_t length,bool write){
	bool invalid=!tc||!buffer||!length||offset>UINT16_MAX-base||length>UINT16_MAX-(unsigned)(base+offset)+1U;
	if(unlikely(invalid))return ERANGE;
	if(write)
		return spmi_write(&tc->spmi,(uint16_t)(base+offset),buffer,length);
	return spmi_read(&tc->spmi,(uint16_t)(base+offset),buffer,length);
}

int pmic_typec_read(qcom_pmic_typec*tc,uint16_t base,unsigned offset,void*buffer,size_t length){
	return pmic_typec_access(tc,base,offset,buffer,length,false);
}

int pmic_typec_write(qcom_pmic_typec*tc,uint16_t base,unsigned offset,const void*buffer,size_t length){
	return pmic_typec_access(tc,base,offset,(void*)buffer,length,true);
}

int pmic_typec_read8(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t*value){
	return pmic_typec_read(tc,base,offset,value,1);
}

int pmic_typec_write8(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t value){
	return pmic_typec_write(tc,base,offset,&value,1);
}

int pmic_typec_update(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t mask,uint8_t value){
	if(unlikely(!tc||offset>UINT16_MAX-base))return ERANGE;
	return spmi_update_bits(&tc->spmi,(uint16_t)(base+offset),mask,value);
}

static int pmic_typec_set_vbus_locked(qcom_pmic_typec*tc,bool on){
	uint8_t status=0,wanted=on?TYPEC_SM_VSAFE5V:TYPEC_SM_VSAFE0V;
	int r;
	if(on==tc->vbus_enabled)return 0;
	if(on)r=regulator_enable(tc->vbus);
	else r=regulator_disable(tc->vbus);
	if(r)return r;
	tc->vbus_enabled=on;
	for(unsigned i=0;i<PMIC_TYPEC_VSAFE_TRIES;i++){
		if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_SM_STATUS,&status))!=0)break;
		if(status&wanted)return 0;
		usleep(100);
	}
	if(!r)r=ETIMEDOUT;
	dev_warn(tc->dev,"VBUS did not reach vSafe%uV (status %#x)",on?5U:0U,status);
	return r;
}

int pmic_typec_get_vbus(tcpc_dev*tcpc){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t misc;
	int r;
	if(!tc)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return -r;
	r=pmic_typec_read8(tc,tc->port_base,TYPEC_MISC_STATUS,&misc);
	if(r){
		mutex_unlock(&tc->lock);
		return -r;
	}
	r=tc->vbus_enabled||!!(misc&TYPEC_VBUS_DETECT);
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_typec_set_vbus(tcpc_dev*tcpc,bool on,bool charge){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	int r;
	(void)charge;
	if(!tc)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	r=pmic_typec_set_vbus_locked(tc,on);
	mutex_unlock(&tc->lock);
	if(!r&&tc->port)tcpm_vbus_change(tc->port);
	return r;
}

static typec_cc_status pmic_typec_sink_cc(uint8_t status){
	if(status&(TYPEC_SNK_RP_3P0|TYPEC_SNK_DAM_3000MA))
		return TYPEC_CC_RP_3_0;
	if(status&(TYPEC_SNK_RP_1P5|TYPEC_SNK_DAM_1500MA))
		return TYPEC_CC_RP_1_5;
	if(status&(TYPEC_SNK_RP_STD|TYPEC_SNK_DAM_500MA|TYPEC_SNK_RP_SHORT))return TYPEC_CC_RP_DEF;
	return TYPEC_CC_OPEN;
}

int pmic_typec_get_cc(tcpc_dev*tcpc,typec_cc_status*cc1,typec_cc_status*cc2){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t misc,status;
	typec_cc_status active=TYPEC_CC_OPEN;
	int r;
	if(!tc||!cc1||!cc2)return EINVAL;
	*cc1=*cc2=TYPEC_CC_OPEN;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_MISC_STATUS,&misc))!=0||!(misc&TYPEC_CC_ATTACHED))goto done;
	if(misc&TYPEC_SNK_SRC_MODE){
		if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_SRC_STATUS,&status))!=0)goto done;
		switch(status&0x1fU){
			case TYPEC_SRC_AUDIO_RA_RA:
				*cc1=*cc2=TYPEC_CC_RA;goto done;
			case TYPEC_SRC_DEBUG_ACCESS:
				*cc1=*cc2=TYPEC_CC_RD;goto done;
			case TYPEC_SRC_RD_OPEN:active=TYPEC_CC_RD;break;
			case TYPEC_SRC_RD_RA_VCONN:
				*cc1=*cc2=TYPEC_CC_RA;active=TYPEC_CC_RD;break;
			case TYPEC_SRC_RA_OPEN:active=TYPEC_CC_RA;break;
			default:active=TYPEC_CC_OPEN;break;
		}
	}else{
		if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_SNK_STATUS,&status))!=0)goto done;
		active=pmic_typec_sink_cc(status);
	}
	if(misc&TYPEC_CC_ORIENTATION)*cc2=active;
	else *cc1=active;
done:
	mutex_unlock(&tc->lock);
	return r;
}

static uint8_t pmic_typec_rp(typec_cc_status cc){
	return cc==TYPEC_CC_RP_3_0?TYPEC_RP_3P0:
		(cc==TYPEC_CC_RP_1_5?TYPEC_RP_1P5:TYPEC_RP_DEF);
}

int pmic_typec_change_mode_locked(qcom_pmic_typec*tc,uint8_t mode){
	int r=pmic_typec_write8(tc,tc->port_base,TYPEC_MODE_CFG,TYPEC_DISABLE);
	if(r)return r;
	return pmic_typec_write8(tc,tc->port_base,TYPEC_MODE_CFG,mode);
}

int pmic_typec_set_cc(tcpc_dev*tcpc,typec_cc_status cc){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t misc=0,mode;
	bool attached=false,source=false;
	int r;
	if(!tc||cc>TYPEC_CC_RP_3_0||cc==TYPEC_CC_RA)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if(cc==TYPEC_CC_OPEN){
		r=pmic_typec_write8(tc,tc->port_base,TYPEC_MODE_CFG,TYPEC_DISABLE);
		goto done;
	}
	if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_MISC_STATUS,&misc))!=0)
		goto done;
	attached=!!(misc&TYPEC_CC_ATTACHED);
	source=!!(misc&TYPEC_SNK_SRC_MODE);
	if(cc>=TYPEC_CC_RP_DEF){
		if((r=pmic_typec_update(tc,tc->port_base,TYPEC_CURRSRC_CFG,TYPEC_RP_MASK,pmic_typec_rp(cc)))!=0)goto done;
		mode=TYPEC_SRC_ONLY;
	}else mode=TYPEC_SNK_ONLY;
	if(!attached||source!=(mode==TYPEC_SRC_ONLY))
		r=pmic_typec_change_mode_locked(tc,mode);
done:
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_typec_set_polarity(tcpc_dev*tcpc,typec_cc_polarity polarity){
	(void)tcpc;
	return polarity<=TYPEC_POLARITY_CC2?0:EINVAL;
}

int pmic_typec_set_vconn(tcpc_dev*tcpc,bool on){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t misc,mask,value;
	int r;
	if(!tc)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if((r=pmic_typec_read8(tc,tc->port_base,TYPEC_MISC_STATUS,&misc))!=0)
		goto done;
	if(on){
		mask=TYPEC_VCONN_ORIENTATION|TYPEC_VCONN_VALUE|TYPEC_VCONN_SOURCE;
		value=TYPEC_VCONN_VALUE|TYPEC_VCONN_SOURCE;
		if(!(misc&TYPEC_CC_ORIENTATION))value|=TYPEC_VCONN_ORIENTATION;
	}else{
		mask=TYPEC_VCONN_VALUE;
		value=0;
	}
	r=pmic_typec_update(tc,tc->port_base,TYPEC_VCONN_CONTROL,mask,value);
done:
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_typec_start_toggling(tcpc_dev*tcpc,typec_port_type port_type,typec_cc_status source_rp){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t mode;
	int r;
	if(!tc||port_type>TYPEC_PORT_DRP)return EINVAL;
	mode=port_type==TYPEC_PORT_SRC?TYPEC_SRC_ONLY:
		(port_type==TYPEC_PORT_SNK?TYPEC_SNK_ONLY:
		(tc->try_source?TYPEC_TRY_SRC:TYPEC_TRY_SNK));
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if(port_type!=TYPEC_PORT_SNK)
		r=pmic_typec_update(tc,tc->port_base,TYPEC_CURRSRC_CFG,TYPEC_RP_MASK,pmic_typec_rp(source_rp));
	if(!r)r=pmic_typec_change_mode_locked(tc,mode);
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_typec_try_role(tcpc_dev*tcpc,typec_role role){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t mode;
	int r;
	if(!tc||role>TYPEC_SOURCE)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	tc->try_source=role==TYPEC_SOURCE;
	mode=tc->try_source?TYPEC_TRY_SRC:TYPEC_TRY_SNK;
	r=pmic_typec_change_mode_locked(tc,mode);
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_pdphy_reset_on_locked(qcom_pmic_typec*tc){
	int r,first=0;
	r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_TX_CONTROL,0);
	if(r&&!first)first=r;
	r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_BIST_MODE,0);
	if(r&&!first)first=r;
	r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_FRAME_FILTER,0);
	if(r&&!first)first=r;
	return first;
}

static int pmic_pdphy_reset_off_locked(qcom_pmic_typec*tc){
	return pmic_typec_write8(tc,tc->pdphy_base,PDPHY_FRAME_FILTER,PDPHY_FILTER_SOP|PDPHY_FILTER_HARD_RESET);
}

int pmic_pdphy_reset_locked(qcom_pmic_typec*tc){
	int r=pmic_pdphy_reset_on_locked(tc);
	if(r)return r;
	if((r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_ENABLE_CONTROL,0))!=0)
		return r;
	usleep(500);
	if((r=pmic_typec_update(tc,tc->pdphy_base,PDPHY_MSG_CONFIG,PDPHY_MSG_REV_MASK,PD_REV20))!=0)return r;
	if((r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_ENABLE_CONTROL,PDPHY_ENABLE))!=0)return r;
	return pmic_pdphy_reset_off_locked(tc);
}

int pmic_pdphy_set_pd_rx(tcpc_dev*tcpc,bool on){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!tc)return EINVAL;
	if(!tc->variant->pdphy)return 0;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_RX_ACK,on?0:PDPHY_RX_BUFFER_TOKEN);
	if(!r)tc->pd_rx_enabled=on;
	mutex_unlock(&tc->lock);
	return r;
}

int pmic_pdphy_set_roles(tcpc_dev*tcpc,bool attached,typec_role power,typec_data_role data){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	uint8_t value;
	int r;
	(void)attached;
	if(!tc||power>TYPEC_SOURCE||data>TYPEC_HOST)return EINVAL;
	if(!tc->variant->pdphy)return 0;
	value=(power==TYPEC_SOURCE?PDPHY_MSG_POWER_ROLE:0)|
		(data==TYPEC_HOST?PDPHY_MSG_DATA_ROLE:0);
	if((r=mutex_lock(&tc->lock))!=0)return r;
	r=pmic_typec_update(tc,tc->pdphy_base,PDPHY_MSG_CONFIG,PDPHY_MSG_POWER_ROLE|PDPHY_MSG_DATA_ROLE,value);
	mutex_unlock(&tc->lock);
	return r;
}
