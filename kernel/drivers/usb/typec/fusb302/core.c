/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Fairchild/ON Semiconductor FUSB302 USB Type-C and USB-PD controller. */

#define TAG "fusb302"
#include"fusb302.h"

const uint8_t fusb_ra_mdac[3]={4U,9U,18U};
const uint8_t fusb_rd_mdac[3]={38U,38U,61U};

bool fusb_prop_present(const of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt((of_node*)node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}

int fusb_read(fusb302_data*fusb,uint8_t reg,uint8_t*value){
	if(fusb&&fusb->client&&value)return i2c_smbus_read_byte_data(fusb->client,reg,value);
	return EINVAL;
}

int fusb_write(fusb302_data*fusb,uint8_t reg,uint8_t value){
	if(fusb&&fusb->client)return i2c_smbus_write_byte_data(fusb->client,reg,value);
	return EINVAL;
}

int fusb_block_write(fusb302_data*fusb,uint8_t reg,const uint8_t*data,size_t length){
	uint8_t buffer[48];
	i2c_msg message;
	int done=0,r;
	if(!fusb||!data||!length||length>sizeof(buffer)-1U)return EINVAL;
	buffer[0]=reg;
	memcpy(buffer+1,data,length);
	message=(i2c_msg){
		.addr=fusb->client->addr,
		.flags=fusb->client->flags,
		.len=(uint16_t)(length+1U),
		.buf=buffer,
	};
	r=i2c_transfer(fusb->client->adapter,&message,1,&done);
	return r?r:(done==1?0:EIO);
}

int fusb_block_read(fusb302_data*fusb,uint8_t reg,uint8_t*data,size_t length){
	i2c_msg messages[2];
	int done=0,r;
	if(!fusb||!data||!length||length>UINT16_MAX)return EINVAL;
	messages[0]=(i2c_msg){
		.addr=fusb->client->addr,
		.flags=fusb->client->flags,
		.len=1,
		.buf=&reg,
	};
	messages[1]=(i2c_msg){
		.addr=fusb->client->addr,
		.flags=(uint16_t)(fusb->client->flags|I2C_M_RD),
		.len=(uint16_t)length,
		.buf=data,
	};
	r=i2c_transfer(fusb->client->adapter,messages,2,&done);
	return r?r:(done==2?0:EIO);
}

int fusb_update(fusb302_data*fusb,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old;
	int r;
	if((r=fusb_read(fusb,reg,&old))!=0)return r;
	return fusb_write(fusb,reg,(uint8_t)((old&~mask)|(value&mask)));
}

int fusb_set_bits(fusb302_data*fusb,uint8_t reg,uint8_t bits){
	return fusb_update(fusb,reg,bits,bits);
}

int fusb_clear_bits(fusb302_data*fusb,uint8_t reg,uint8_t bits){
	return fusb_update(fusb,reg,bits,0);
}

int fusb_set_source_current(fusb302_data*fusb,fusb_source_current current){
	uint8_t value=current==FUSB_SOURCE_3A0?FUSB_CTL0_HOST_CUR_HIGH:
		(current==FUSB_SOURCE_1A5?FUSB_CTL0_HOST_CUR_MED:
		FUSB_CTL0_HOST_CUR_DEF);
	int r=fusb_update(fusb,FUSB_REG_CONTROL0,FUSB_CTL0_HOST_CUR_MASK,value);
	if(!r)fusb->source_current=current;
	return r;
}

fusb_source_current fusb_cc_current(typec_cc_status cc){
	return cc==TYPEC_CC_RP_3_0?FUSB_SOURCE_3A0:
		(cc==TYPEC_CC_RP_1_5?FUSB_SOURCE_1A5:FUSB_SOURCE_DEFAULT);
}

typec_cc_status fusb_current_cc(fusb_source_current current){
	return current==FUSB_SOURCE_3A0?TYPEC_CC_RP_3_0:
		(current==FUSB_SOURCE_1A5?TYPEC_CC_RP_1_5:TYPEC_CC_RP_DEF);
}

int fusb_set_toggling_locked(fusb302_data*fusb,fusb_toggle_mode mode){
	uint8_t value=mode==FUSB_TOGGLE_DRP?FUSB_CTL2_MODE_DRP:
		(mode==FUSB_TOGGLE_SINK?FUSB_CTL2_MODE_UFP:
		(mode==FUSB_TOGGLE_SOURCE?FUSB_CTL2_MODE_DFP:0));
	int r;
	if((r=fusb_clear_bits(fusb,FUSB_REG_CONTROL2,FUSB_CTL2_TOGGLE))!=0)
		return r;
	if((r=fusb_set_bits(fusb,FUSB_REG_MASK,FUSB_MASK_BC_LVL|FUSB_MASK_COMP_CHNG))!=0)return r;
	fusb->intr_bc=fusb->intr_comp=false;
	if((r=fusb_update(fusb,FUSB_REG_CONTROL2,FUSB_CTL2_MODE_MASK,value))!=0)
		return r;
	if(mode==FUSB_TOGGLE_OFF){
		if((r=fusb_set_bits(fusb,FUSB_REG_MASKA,FUSB_MASKA_TOGDONE))!=0)
			return r;
		fusb->intr_toggle=false;
	}else{
		if(fusb->vconn_on)return EBUSY;
		if((r=fusb_clear_bits(fusb,FUSB_REG_MASKA,FUSB_MASKA_TOGDONE))!=0)
			return r;
		if((r=fusb_set_bits(fusb,FUSB_REG_CONTROL2,FUSB_CTL2_TOGGLE))!=0)
			return r;
		fusb->intr_toggle=true;
		fusb->cc1=fusb->cc2=TYPEC_CC_OPEN;
	}
	fusb->toggling=mode;
	return 0;
}

int fusb_set_polarity_pull_locked(fusb302_data*fusb,typec_cc_polarity polarity,bool pull_up,bool pull_down){
	uint8_t switches0=0,switches1;
	int r;
	if(pull_down)switches0|=FUSB_SW0_CC1_PD|FUSB_SW0_CC2_PD;
	if(polarity==TYPEC_POLARITY_CC1){
		switches0|=FUSB_SW0_MEAS_CC1;
		if(pull_up)switches0|=FUSB_SW0_CC1_PU;
		if(fusb->vconn_on)switches0|=FUSB_SW0_VCONN_CC2;
		switches1=FUSB_SW1_TXCC1;
	}else{
		switches0|=FUSB_SW0_MEAS_CC2;
		if(pull_up)switches0|=FUSB_SW0_CC2_PU;
		if(fusb->vconn_on)switches0|=FUSB_SW0_VCONN_CC1;
		switches1=FUSB_SW1_TXCC2;
	}
	if((r=fusb_write(fusb,FUSB_REG_SWITCHES0,switches0))!=0)return r;
	if((r=fusb_update(fusb,FUSB_REG_SWITCHES1,FUSB_SW1_TXCC1|FUSB_SW1_TXCC2,switches1))!=0)return r;
	fusb->polarity=polarity;
	return 0;
}

int fusb_tcpc_init(tcpc_dev*tcpc){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	uint8_t status,id;
	int r;
	if(!fusb)return EINVAL;
	fusb->hw_touched=true;
	if((r=fusb_write(fusb,FUSB_REG_RESET,FUSB_RESET_SW))!=0)return r;
	usleep(100);
	if((r=fusb_update(fusb,FUSB_REG_CONTROL3,FUSB_CTL3_N_RETRIES_MASK|FUSB_CTL3_AUTO_RETRY,FUSB_CTL3_N_RETRIES_3|FUSB_CTL3_AUTO_RETRY))!=0)return r;
	if((r=fusb_write(fusb,FUSB_REG_MASK,(uint8_t)(0xffU&~FUSB_MASK_VBUSOK)))!=0)return r;
	if((r=fusb_write(fusb,FUSB_REG_MASKA,0xffU))!=0)return r;
	if((r=fusb_write(fusb,FUSB_REG_MASKB,0xffU))!=0)return r;
	if((r=fusb_clear_bits(fusb,FUSB_REG_CONTROL0,FUSB_CTL0_INT_MASK))!=0)return r;
	if((r=fusb_write(fusb,FUSB_REG_POWER,FUSB_POWER_ALL))!=0)return r;
	if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status))!=0)return r;
	if((r=fusb_read(fusb,FUSB_REG_DEVICE_ID,&id))!=0)return r;
	fusb->vbus_present=!!(status&FUSB_STATUS0_VBUSOK);
	dev_info(&fusb->dev,"FUSB302 device id %#02x",id);
	return 0;
}

int fusb_tcpc_get_vbus(tcpc_dev*tcpc){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	int present,r;
	if(!fusb)return -EINVAL;
	if((r=mutex_lock_uninterruptible(&fusb->lock))!=0)return r;
	present=fusb->vbus_present?1:0;
	mutex_unlock(&fusb->lock);
	return present;
}

int fusb_tcpc_get_cc(tcpc_dev*tcpc,typec_cc_status*cc1,typec_cc_status*cc2){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	if(!fusb||!cc1||!cc2)return EINVAL;
	if(mutex_lock(&fusb->lock)!=0)return EINTR;
	*cc1=fusb->cc1;
	*cc2=fusb->cc2;
	mutex_unlock(&fusb->lock);
	return 0;
}

int fusb_tcpc_set_cc(tcpc_dev*tcpc,typec_cc_status cc){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	uint8_t switches=0,rd_mdac;
	int r;
	if(!fusb||cc>TYPEC_CC_RP_3_0||cc==TYPEC_CC_RA)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	if((r=fusb_set_toggling_locked(fusb,FUSB_TOGGLE_OFF))!=0)goto done;
	if(cc==TYPEC_CC_RD)switches=FUSB_SW0_CC1_PD|FUSB_SW0_CC2_PD;
	else if(cc>=TYPEC_CC_RP_DEF)switches=fusb->polarity==TYPEC_POLARITY_CC2?
		FUSB_SW0_CC2_PU:FUSB_SW0_CC1_PU;
	if((r=fusb_update(fusb,FUSB_REG_SWITCHES0,FUSB_SW0_CC1_PU|FUSB_SW0_CC2_PU|FUSB_SW0_CC1_PD|FUSB_SW0_CC2_PD,switches))!=0)
		goto done;
	fusb->pull=cc;
	fusb->cc1=fusb->cc2=TYPEC_CC_OPEN;
	if((r=fusb_set_source_current(fusb,fusb_cc_current(cc)))!=0)goto done;
	if(cc>=TYPEC_CC_RP_DEF){
		rd_mdac=fusb_rd_mdac[fusb->source_current];
		if((r=fusb_write(fusb,FUSB_REG_MEASURE,rd_mdac))!=0)goto done;
		if((r=fusb_update(fusb,FUSB_REG_MASK,FUSB_MASK_BC_LVL|FUSB_MASK_COMP_CHNG,FUSB_MASK_BC_LVL))!=0)goto done;
		fusb->intr_comp=true;
		fusb->intr_bc=false;
	}else if(cc==TYPEC_CC_RD){
		if((r=fusb_update(fusb,FUSB_REG_MASK,FUSB_MASK_BC_LVL|FUSB_MASK_COMP_CHNG,FUSB_MASK_COMP_CHNG))!=0)goto done;
		fusb->intr_bc=true;
		fusb->intr_comp=false;
	}
done:
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_tcpc_set_polarity(tcpc_dev*tcpc,typec_cc_polarity polarity){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!fusb||polarity>TYPEC_POLARITY_CC2)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	r=fusb_set_polarity_pull_locked(fusb,polarity,fusb->pull>=TYPEC_CC_RP_DEF,fusb->pull==TYPEC_CC_RD);
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_tcpc_set_vconn(tcpc_dev*tcpc,bool on){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	uint8_t value=0;
	int r;
	if(!fusb)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	if(on)value=fusb->polarity==TYPEC_POLARITY_CC1?
		FUSB_SW0_VCONN_CC2:FUSB_SW0_VCONN_CC1;
	r=fusb_update(fusb,FUSB_REG_SWITCHES0,FUSB_SW0_VCONN_CC1|FUSB_SW0_VCONN_CC2,value);
	if(!r)fusb->vconn_on=on;
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_tcpc_set_vbus(tcpc_dev*tcpc,bool on,bool charge){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	int r=0;
	if(!fusb||!fusb->vbus)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	if(on!=fusb->vbus_on){
		if(on)r=regulator_enable(fusb->vbus);
		else r=regulator_disable(fusb->vbus);
		if(!r)fusb->vbus_on=on;
	}
	if(!r)fusb->charge_on=charge;
	if(!r&&on&&fusb->force_vbus_toggle&&fusb->port){
		fusb->vbus_present=false;
		tcpm_vbus_change(fusb->port);
		fusb->vbus_present=true;
		tcpm_vbus_change(fusb->port);
	}
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_pd_interrupts_locked(fusb302_data*fusb,bool on){
	uint8_t normal=FUSB_MASK_COLLISION;
	uint8_t a=FUSB_MASKA_RETRYFAIL|FUSB_MASKA_SOFTFAIL|
		FUSB_MASKA_HARDSENT|FUSB_MASKA_TX_SUCCESS|
		FUSB_MASKA_SOFTRESET|FUSB_MASKA_HARDRESET;
	int r;
	if(on)r=fusb_clear_bits(fusb,FUSB_REG_MASK,normal);
	else r=fusb_set_bits(fusb,FUSB_REG_MASK,normal);
	if(r)return r;
	if(on)r=fusb_clear_bits(fusb,FUSB_REG_MASKA,a);
	else r=fusb_set_bits(fusb,FUSB_REG_MASKA,a);
	if(r)return r;
	if(on)
		return fusb_clear_bits(fusb,FUSB_REG_MASKB,FUSB_MASKB_GCRCSENT);
	return fusb_set_bits(fusb,FUSB_REG_MASKB,FUSB_MASKB_GCRCSENT);
}
