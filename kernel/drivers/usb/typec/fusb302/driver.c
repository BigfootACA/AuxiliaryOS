/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "fusb302-driver"
#include"fusb302.h"

int fusb_tcpc_set_pd_rx(tcpc_dev*tcpc,bool on){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!fusb)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	if((r=fusb_set_bits(fusb,FUSB_REG_CONTROL1,FUSB_CTL1_RX_FLUSH))!=0)goto done;
	if((r=fusb_set_bits(fusb,FUSB_REG_CONTROL0,FUSB_CTL0_TX_FLUSH))!=0)goto done;
	if(on)r=fusb_set_bits(fusb,FUSB_REG_SWITCHES1,FUSB_SW1_AUTO_GCRC);
	else r=fusb_clear_bits(fusb,FUSB_REG_SWITCHES1,FUSB_SW1_AUTO_GCRC);
	if(!r)r=fusb_pd_interrupts_locked(fusb,on);
	if(!r)fusb->pd_rx_on=on;
done:
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_tcpc_set_roles(tcpc_dev*tcpc,bool attached,typec_role power,typec_data_role data){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	uint8_t value=(power==TYPEC_SOURCE?FUSB_SW1_POWERROLE:0)|
		(data==TYPEC_HOST?FUSB_SW1_DATAROLE:0);
	int r;
	(void)attached;
	if(!fusb||power>TYPEC_SOURCE||data>TYPEC_HOST)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	r=fusb_update(fusb,FUSB_REG_SWITCHES1,FUSB_SW1_POWERROLE|FUSB_SW1_DATAROLE,value);
	mutex_unlock(&fusb->lock);
	return r;
}

static int fusb_start_toggling_locked(fusb302_data*fusb,typec_port_type type,typec_cc_status rp){
	fusb_toggle_mode mode=type==TYPEC_PORT_DRP?FUSB_TOGGLE_DRP:
		(type==TYPEC_PORT_SRC?FUSB_TOGGLE_SOURCE:FUSB_TOGGLE_SINK);
	int r=fusb_set_source_current(fusb,fusb_cc_current(rp));
	if(r)return r;
	return fusb_set_toggling_locked(fusb,mode);
}

int fusb_tcpc_start_toggling(tcpc_dev*tcpc,typec_port_type type,typec_cc_status rp){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!fusb||type>TYPEC_PORT_DRP)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	r=fusb_start_toggling_locked(fusb,type,rp);
	mutex_unlock(&fusb->lock);
	return r;
}

int fusb_tcpc_try_role(tcpc_dev*tcpc,typec_role role){
	return fusb_tcpc_start_toggling(tcpc,role==TYPEC_SOURCE?TYPEC_PORT_SRC:TYPEC_PORT_SNK,TYPEC_CC_RP_DEF);
}

static int fusb_send_message_locked(fusb302_data*fusb,const pd_message*message){
	uint8_t buffer[40];
	unsigned pos=0,length;
	if(!message)return EINVAL;
	length=2U+pd_header_cnt_le(message->header)*4U;
	if(length>30U)return E2BIG;
	buffer[pos++]=FUSB_TOKEN_SYNC1;buffer[pos++]=FUSB_TOKEN_SYNC1;
	buffer[pos++]=FUSB_TOKEN_SYNC1;buffer[pos++]=FUSB_TOKEN_SYNC2;
	buffer[pos++]=(uint8_t)(FUSB_TOKEN_PACKSYM|length);
	memcpy(buffer+pos,&message->header,2);pos+=2;
	if(length>2U){
		memcpy(buffer+pos,message->payload,length-2U);
		pos+=length-2U;
	}
	buffer[pos++]=FUSB_TOKEN_JAMCRC;buffer[pos++]=FUSB_TOKEN_EOP;
	buffer[pos++]=FUSB_TOKEN_TXOFF;buffer[pos++]=FUSB_TOKEN_TXON;
	return fusb_block_write(fusb,FUSB_REG_FIFO,buffer,pos);
}

int fusb_tcpc_pd_transmit(tcpc_dev*tcpc,tcpm_transmit_type type,const pd_message*message,unsigned revision){
	fusb302_data*fusb=tcpc?tcpc->driver_data:NULL;
	uint8_t spec=revision>=PD_REV30?FUSB_SW1_SPECREV_30:
		FUSB_SW1_SPECREV_20;
	int r;
	if(!fusb)return EINVAL;
	if((r=mutex_lock(&fusb->lock))!=0)return r;
	if(type==TCPC_TX_SOP){
		r=fusb_update(fusb,FUSB_REG_SWITCHES1,FUSB_SW1_SPECREV_MASK,spec);
		if(!r){
			r=fusb_update(
				fusb,FUSB_REG_CONTROL3,FUSB_CTL3_N_RETRIES_MASK|FUSB_CTL3_AUTO_RETRY,
				(revision>=PD_REV30?FUSB_CTL3_N_RETRIES_2:FUSB_CTL3_N_RETRIES_3)|FUSB_CTL3_AUTO_RETRY
			);
		}
		if(!r)r=fusb_send_message_locked(fusb,message);
	}else if(type==TCPC_TX_HARD_RESET)
		r=fusb_set_bits(fusb,FUSB_REG_CONTROL3,FUSB_CTL3_SEND_HARDRESET);
	else if(type==TCPC_TX_BIST_MODE_2)
		r=fusb_set_bits(fusb,FUSB_REG_CONTROL1,FUSB_CTL1_BIST_MODE2);
	else r=ENOTSUP;
	mutex_unlock(&fusb->lock);
	return r;
}

static typec_cc_status fusb_bc_to_cc(uint8_t level){
	return level==3U?TYPEC_CC_RP_3_0:
		(level==2U?TYPEC_CC_RP_1_5:(level==1U?TYPEC_CC_RP_DEF:
		TYPEC_CC_OPEN));
}

static int fusb_get_source_cc_locked(fusb302_data*fusb,typec_cc_polarity polarity,typec_cc_status*cc){
	uint8_t switches=polarity==TYPEC_POLARITY_CC1?
		FUSB_SW0_CC1_PU|FUSB_SW0_MEAS_CC1:
		FUSB_SW0_CC2_PU|FUSB_SW0_MEAS_CC2;
	uint8_t status;
	int r;
	if((r=fusb_write(fusb,FUSB_REG_SWITCHES0,switches))!=0)return r;
	if((r=fusb_write(fusb,FUSB_REG_MEASURE,fusb_rd_mdac[fusb->source_current]))!=0)return r;
	usleep(75);
	if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status))!=0)return r;
	if(status&FUSB_STATUS0_COMP){
		*cc=TYPEC_CC_OPEN;
		return 0;
	}
	if((r=fusb_write(fusb,FUSB_REG_MEASURE,fusb_ra_mdac[fusb->source_current]))!=0)return r;
	usleep(75);
	if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status))!=0)return r;
	*cc=status&FUSB_STATUS0_COMP?TYPEC_CC_RD:TYPEC_CC_RA;
	return 0;
}

static int fusb_handle_togdone_locked(fusb302_data*fusb){
	uint8_t status1a,status0,result;
	typec_cc_polarity polarity;
	typec_cc_status cc1=TYPEC_CC_OPEN,cc2=TYPEC_CC_OPEN,active;
	fusb_toggle_mode saved_mode;
	bool source;
	int r;
	if((r=fusb_read(fusb,FUSB_REG_STATUS1A,&status1a))!=0)return r;
	result=(status1a>>FUSB_TOGSS_SHIFT)&FUSB_TOGSS_MASK;
	if(result==FUSB_TOGSS_AUDIO){
		/* Audio accessory handling is intentionally outside this USB stack. */
		return fusb_set_toggling_locked(fusb,fusb->toggling);
	}
	if(result!=FUSB_TOGSS_SRC1&&result!=FUSB_TOGSS_SRC2&&result!=FUSB_TOGSS_SNK1&&result!=FUSB_TOGSS_SNK2)
		return fusb_set_toggling_locked(fusb,fusb->toggling);
	source=result==FUSB_TOGSS_SRC1||result==FUSB_TOGSS_SRC2;
	saved_mode=fusb->toggling;
	polarity=(result==FUSB_TOGSS_SRC2||result==FUSB_TOGSS_SNK2)?
		TYPEC_POLARITY_CC2:TYPEC_POLARITY_CC1;
	if(source){
		if(polarity==TYPEC_POLARITY_CC1)
			r=fusb_get_source_cc_locked(fusb,TYPEC_POLARITY_CC1,&cc1);
		else r=fusb_get_source_cc_locked(fusb,TYPEC_POLARITY_CC2,&cc2);
		if(r)return r;
		if((r=fusb_set_toggling_locked(fusb,FUSB_TOGGLE_OFF))!=0)return r;
		if(polarity==TYPEC_POLARITY_CC1)
			r=fusb_get_source_cc_locked(fusb,TYPEC_POLARITY_CC2,&cc2);
		else r=fusb_get_source_cc_locked(fusb,TYPEC_POLARITY_CC1,&cc1);
		if(r)return r;
		if(cc1==TYPEC_CC_RD&&(cc2==TYPEC_CC_OPEN||cc2==TYPEC_CC_RA))
			polarity=TYPEC_POLARITY_CC1;
		else if(cc2==TYPEC_CC_RD&&(cc1==TYPEC_CC_OPEN||cc1==TYPEC_CC_RA))polarity=TYPEC_POLARITY_CC2;
		else return fusb_set_toggling_locked(fusb,saved_mode);
		if((r=fusb_set_polarity_pull_locked(fusb,polarity,true,false))!=0)
			return r;
		fusb->pull=fusb_current_cc(fusb->source_current);
	}else{
		if((r=fusb_set_polarity_pull_locked(fusb,polarity,false,true))!=0)return r;
		if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status0))!=0)return r;
		active=fusb_bc_to_cc(status0&FUSB_STATUS0_BC_LVL_MASK);
		if(active==TYPEC_CC_OPEN)
			return fusb_set_toggling_locked(fusb,fusb->toggling);
		if(polarity==TYPEC_POLARITY_CC1)cc1=active;else cc2=active;
		fusb->pull=TYPEC_CC_RD;
	}
	if(!source&&(r=fusb_set_toggling_locked(fusb,FUSB_TOGGLE_OFF))!=0)
		return r;
	if(source){
		if((r=fusb_write(fusb,FUSB_REG_MEASURE,fusb_rd_mdac[fusb->source_current]))!=0)return r;
		if((r=fusb_clear_bits(fusb,FUSB_REG_MASK,FUSB_MASK_COMP_CHNG))!=0)
			return r;
		fusb->intr_comp=true;
	}else{
		if((r=fusb_clear_bits(fusb,FUSB_REG_MASK,FUSB_MASK_BC_LVL))!=0)
			return r;
		fusb->intr_bc=true;
	}
	fusb->polarity=polarity;fusb->cc1=cc1;fusb->cc2=cc2;
	if(fusb->port)tcpm_cc_change(fusb->port);
	return 0;
}

static int fusb_handle_bc_locked(fusb302_data*fusb){
	uint8_t status;
	typec_cc_status cc;
	int r;
	if(!fusb->intr_bc)return 0;
	if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status))!=0)return r;
	if(status&FUSB_STATUS0_ACTIVITY){
		task_msleep(FUSB_BC_DEBOUNCE_MS);
		if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status))!=0)return r;
	}
	cc=fusb_bc_to_cc(status&FUSB_STATUS0_BC_LVL_MASK);
	if(fusb->polarity==TYPEC_POLARITY_CC1){
		if(fusb->cc1==cc)return 0;
		fusb->cc1=cc;
	}else{
		if(fusb->cc2==cc)return 0;
		fusb->cc2=cc;
	}
	if(fusb->port)tcpm_cc_change(fusb->port);
	return 0;
}

static int fusb_read_pd_message_locked(fusb302_data*fusb){
	pd_message message={0};
	uint8_t token,crc[4];
	unsigned length;
	int r;
	if((r=fusb_block_read(fusb,FUSB_REG_FIFO,&token,1))!=0)return r;
	if((r=fusb_block_read(fusb,FUSB_REG_FIFO,(uint8_t*)&message.header,2))!=0)return r;
	length=pd_header_cnt_le(message.header)*4U;
	if(length>sizeof(message.payload))return EPROTO;
	if(length&&(r=fusb_block_read(fusb,FUSB_REG_FIFO,(uint8_t*)message.payload,length))!=0)return r;
	if((r=fusb_block_read(fusb,FUSB_REG_FIFO,crc,sizeof(crc)))!=0)return r;
	(void)token;
	if(!length&&pd_header_type_le(message.header)==PD_CTRL_GOOD_CRC){
		if(fusb->port)tcpm_pd_transmit_complete(fusb->port,TCPC_TX_SUCCESS);
	}else if(fusb->port)tcpm_pd_receive(fusb->port,&message,TCPC_TX_SOP);
	return 0;
}

static int fusb_drain_rx_locked(fusb302_data*fusb){
	uint8_t status1;
	int r;
	for(unsigned i=0;i<8U;i++){
		if((r=fusb_read(fusb,FUSB_REG_STATUS1,&status1))!=0)return r;
		if(status1&FUSB_STATUS1_RX_EMPTY)return 0;
		if((r=fusb_read_pd_message_locked(fusb))!=0)return r;
	}
	return EOVERFLOW;
}

static int fusb_process_irq_locked(fusb302_data*fusb){
	uint8_t interrupt,a,b,status0;
	bool present;
	int r;
	if((r=fusb_read(fusb,FUSB_REG_INTERRUPT,&interrupt))!=0)return r;
	if((r=fusb_read(fusb,FUSB_REG_INTERRUPTA,&a))!=0)return r;
	if((r=fusb_read(fusb,FUSB_REG_INTERRUPTB,&b))!=0)return r;
	if((r=fusb_read(fusb,FUSB_REG_STATUS0,&status0))!=0)return r;
	if(interrupt&FUSB_INT_VBUSOK){
		present=!!(status0&FUSB_STATUS0_VBUSOK);
		if(present!=fusb->vbus_present){
			fusb->vbus_present=present;
			if(fusb->port)tcpm_vbus_change(fusb->port);
		}
	}
	if((a&FUSB_INTA_TOGDONE)&&fusb->intr_toggle)
		if((r=fusb_handle_togdone_locked(fusb))!=0)return r;
	if((interrupt&FUSB_INT_BC_LVL)&&fusb->intr_bc)
		if((r=fusb_handle_bc_locked(fusb))!=0)return r;
	if((interrupt&FUSB_INT_COMP_CHNG)&&fusb->intr_comp&&(status0&FUSB_STATUS0_COMP)){
		fusb->cc1=fusb->cc2=TYPEC_CC_OPEN;
		if(fusb->port)tcpm_cc_change(fusb->port);
	}
	if((interrupt&FUSB_INT_COLLISION)||(a&(FUSB_INTA_RETRYFAIL|FUSB_INTA_SOFTFAIL)))
		if(fusb->port)tcpm_pd_transmit_complete(fusb->port,TCPC_TX_FAILED);
	if(a&FUSB_INTA_HARDSENT){
		if((r=fusb_set_bits(fusb,FUSB_REG_RESET,FUSB_RESET_PD))!=0)return r;
		if(fusb->port)tcpm_pd_transmit_complete(fusb->port,TCPC_TX_SUCCESS);
	}
	if(a&FUSB_INTA_HARDRESET){
		if((r=fusb_set_bits(fusb,FUSB_REG_RESET,FUSB_RESET_PD))!=0)return r;
		if(fusb->port)tcpm_pd_hard_reset(fusb->port);
	}
	if((a&(FUSB_INTA_TX_SUCCESS|FUSB_INTA_SOFTRESET))||(b&FUSB_INTB_GCRCSENT))
		if((r=fusb_drain_rx_locked(fusb))!=0&&r!=EOVERFLOW)return r;
	return 0;
}

bool fusb_irq(unsigned irq,void*argument){
	fusb302_data*fusb=argument;
	(void)irq;
	if(!fusb||__atomic_load_n(&fusb->stopping,__ATOMIC_ACQUIRE))return false;
	if(!__atomic_exchange_n(&fusb->irq_pending,true,__ATOMIC_ACQ_REL)){
		irq_disable(fusb->irq);
		complete(&fusb->irq_event);
	}
	return true;
}

int fusb_irq_worker(void*argument){
	fusb302_data*fusb=argument;
	while(!__atomic_load_n(&fusb->stopping,__ATOMIC_ACQUIRE)){
		int r;
		do{
			r=wait_for_completion(&fusb->irq_event);
		}while(r==EINTR);
		if(__atomic_load_n(&fusb->stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		if(mutex_lock_uninterruptible(&fusb->lock)==0){
			r=fusb_process_irq_locked(fusb);
			mutex_unlock(&fusb->lock);
			if(r&&r!=ENODEV){
				dev_warn(
					&fusb->dev,"interrupt handling failed: %s",strerror(r)
				);
			}
		}
		__atomic_store_n(&fusb->irq_pending,false,__ATOMIC_RELEASE);
		if(fusb->irq_registered)irq_enable(fusb->irq);
	}
	return 0;
}
