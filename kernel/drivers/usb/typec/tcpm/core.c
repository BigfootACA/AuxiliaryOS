/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * USB Type-C Port Manager and USB Power Delivery policy engine.
 *
 * The state layout and protocol timings follow the Linux TCPM policy engine.
 * TCPC callbacks are always made from the port worker, never from hard IRQ
 * context.  This keeps the core reusable by I2C, SPI and MMIO controllers.
 */

#define TAG "tcpm"
#include"tcpm.h"

uint64_t tcpm_now(void){
	return timer_read_milliseconds();
}

bool tcpm_prop_present(const of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt((of_node*)node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}

bool tcpm_is_rp(typec_cc_status cc){
	return cc==TYPEC_CC_RP_DEF||cc==TYPEC_CC_RP_1_5||cc==TYPEC_CC_RP_3_0;
}

bool tcpm_is_rd(typec_cc_status cc){
	return cc==TYPEC_CC_RD;
}

tcpm_state tcpm_ready_state(const tcpm_port*port){
	return port->pwr_role==TYPEC_SOURCE?TCPM_SRC_READY:TCPM_SNK_READY;
}

void tcpm_wake(tcpm_port*port,uint32_t events){
	if(!port)return;
	spinlock_lock(&port->event_lock);
	port->events|=events;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
}

void tcpm_set_state(tcpm_port*port,tcpm_state state){
	port->state=state;
	port->state_deadline=0;
	port->state_dirty=true;
}

void tcpm_set_state_delayed(tcpm_port*port,tcpm_state state,unsigned delay,tcpm_state timeout){
	port->state=state;
	port->state_dirty=delay==0;
	port->timeout_state=timeout;
	port->state_deadline=delay?tcpm_now()+delay:0;
}

void tcpm_reset_ids(tcpm_port*port){
	port->message_id=0;
	for(unsigned i=0;i<ARRAY_SIZE(port->rx_msgid);i++)port->rx_msgid[i]=-1;
}

int tcpm_tcpc_set_vbus(tcpm_port*port,bool on,bool charge){
	int r=port->tcpc->set_vbus(port->tcpc,on,charge);
	if(!r)port->vbus_source=on;
	return r;
}

int tcpm_tcpc_set_vconn(tcpm_port*port,bool on){
	int r=port->tcpc->set_vconn(port->tcpc,on);
	if(!r){
		port->vconn_source=on;
		port->vconn_role=on?TYPEC_SOURCE:TYPEC_SINK;
	}
	return r;
}

int tcpm_tcpc_set_pd_rx(tcpm_port*port,bool on){
	int r=port->tcpc->set_pd_rx(port->tcpc,on);
	if(!r)port->pd_rx=on;
	return r;
}

static usb_role tcpm_usb_role(const tcpm_port*port){
	if(!port->attached)return USB_ROLE_NONE;
	return port->data_role==TYPEC_HOST?USB_ROLE_HOST:USB_ROLE_DEVICE;
}

int tcpm_set_path(tcpm_port*port){
	usb_role role=tcpm_usb_role(port);
	typec_orientation orientation=role==USB_ROLE_NONE?
		TYPEC_ORIENTATION_NONE:(port->polarity==TYPEC_POLARITY_CC2?
		TYPEC_ORIENTATION_REVERSE:TYPEC_ORIENTATION_NORMAL);
	typec_mux_state mux_state={
		.mode=role==USB_ROLE_NONE?TYPEC_STATE_SAFE:TYPEC_STATE_USB,
	};
	int first=0,r;
	if((r=typec_switch_set(port->orientation_switch,orientation))&&!first)
		first=r;
	if((r=typec_mux_set(port->mux,&mux_state))&&!first)first=r;
	if((r=typec_retimer_set(port->retimer,&mux_state))&&!first)first=r;
	/* Providers can appear after the TCPC; retry graph lookup lazily. */
	if(!port->dwc3_role&&port->connector_child){
		errno=0;
		port->dwc3_role=usb_role_switch_get(&port->connector_dev);
		if(!port->dwc3_role){
			errno=0;
			if(role!=USB_ROLE_NONE)port->role_retry_deadline=tcpm_now()+500U;
		}else port->role_retry_deadline=0;
	}
	if(port->dwc3_role&&(r=usb_role_switch_set_role(port->dwc3_role,role))){
		if(r==ENODEV){
			usb_role_switch_put(port->dwc3_role);
			port->dwc3_role=NULL;
			if(role!=USB_ROLE_NONE)port->role_retry_deadline=tcpm_now()+500U;
		}else if(!first)first=r;
	}
	port->reported_role=role;
	port->orientation=orientation;
	return first;
}

int tcpm_set_roles(tcpm_port*port,bool attached,typec_role power,typec_data_role data){
	int r=port->tcpc->set_roles(port->tcpc,attached,power,data);
	if(r)return r;
	port->attached=attached;
	port->pwr_role=power;
	port->data_role=data;
	return tcpm_set_path(port);
}

static typec_data_role tcpm_source_data_role(const tcpm_port*port){
	return port->data_policy==TCPM_DATA_DEVICE?TYPEC_DEVICE:TYPEC_HOST;
}

typec_data_role tcpm_sink_data_role(const tcpm_port*port){
	return port->data_policy==TCPM_DATA_HOST?TYPEC_HOST:TYPEC_DEVICE;
}

typec_cc_status tcpm_rp_from_pdo(uint32_t pdo){
	unsigned ma=pdo_type(pdo)==PDO_TYPE_FIXED?pdo_fixed_current(pdo):500U;
	return ma>=3000U?TYPEC_CC_RP_3_0:
		(ma>=1500U?TYPEC_CC_RP_1_5:TYPEC_CC_RP_DEF);
}

int tcpm_apply_role(tcpm_port*port){
	return tcpm_set_roles(port,true,port->pwr_role,port->data_role);
}

int tcpm_send(
	tcpm_port*port,
	tcpm_transmit_type sop,
	const pd_message*message,
	tcpm_state success,
	unsigned success_delay,
	tcpm_state failure
){
	int r;
	if(port->tx_pending)return EBUSY;
	r=port->tcpc->pd_transmit(port->tcpc,sop,message,port->negotiated_rev);
	if(r){
		tcpm_set_state(port,failure);
		return 0;
	}
	port->state_deadline=0;
	port->tx_type=sop;
	if(message)port->tx_message=*message;
	else memset(&port->tx_message,0,sizeof(port->tx_message));
	port->tx_success_state=success;
	port->tx_fail_state=failure;
	port->tx_success_delay=success_delay;
	port->tx_retries=0;
	port->tx_deadline=tcpm_now()+PD_T_TCPC_TX_TIMEOUT;
	port->tx_pending=true;
	return 0;
}

int tcpm_send_control(tcpm_port*port,pd_ctrl_msg_type type,tcpm_state success,unsigned success_delay,tcpm_state failure){
	pd_message message={0};
	message.header=pd_le16(PD_HEADER(type,port->pwr_role==TYPEC_SOURCE,port->data_role==TYPEC_HOST,port->negotiated_rev,port->message_id,0,false));
	return tcpm_send(port,TCPC_TX_SOP,&message,success,success_delay,failure);
}

int tcpm_send_data(
	tcpm_port*port,
	pd_data_msg_type type,
	const uint32_t*payload,
	unsigned count,
	tcpm_state success,
	unsigned success_delay,
	tcpm_state failure
){
	pd_message message={0};
	if(!count||count>PD_MAX_PAYLOAD||!payload)return EINVAL;
	message.header=pd_le16(PD_HEADER(type,port->pwr_role==TYPEC_SOURCE,port->data_role==TYPEC_HOST,port->negotiated_rev,port->message_id,count,false));
	for(unsigned i=0;i<count;i++)message.payload[i]=pd_le32(payload[i]);
	return tcpm_send(port,TCPC_TX_SOP,&message,success,success_delay,failure);
}

void tcpm_tx_failed(tcpm_port*port){
	int r;
	if(port->tx_retries<2U){
		port->tx_retries++;
		r=port->tcpc->pd_transmit(
			port->tcpc,
			port->tx_type,
			port->tx_type==TCPC_TX_HARD_RESET?NULL:&port->tx_message,
			port->negotiated_rev
		);
		if(!r){
			port->tx_deadline=tcpm_now()+PD_T_TCPC_TX_TIMEOUT;
			return;
		}
	}
	port->tx_pending=false;
	port->tx_deadline=0;
	tcpm_set_state(port,port->tx_fail_state);
}

void tcpm_process_tx(tcpm_port*port,tcpm_transmit_status status){
	if(!port->tx_pending)return;
	if(status!=TCPC_TX_SUCCESS){
		tcpm_tx_failed(port);
		return;
	}
	port->tx_pending=false;
	port->tx_deadline=0;
	if(port->tx_type==TCPC_TX_SOP)
		port->message_id=(port->message_id+1U)&PD_HEADER_ID_MASK;
	tcpm_set_state_delayed(port,port->tx_success_state,port->tx_success_delay,port->tx_success_state);
}

void tcpm_detach(tcpm_port*port){
	port->attach_deadline=port->detach_deadline=0;
	port->role_retry_deadline=0;
	port->tx_pending=false;
	port->tx_deadline=0;
	(void)tcpm_tcpc_set_pd_rx(port,false);
	(void)tcpm_tcpc_set_vconn(port,false);
	(void)tcpm_tcpc_set_vbus(port,false,false);
	(void)port->tcpc->set_cc(port->tcpc,TYPEC_CC_OPEN);
	if(port->attached)(void)tcpm_set_roles(port,false,port->pwr_role,port->data_role);
	else (void)tcpm_set_path(port);
	port->attached=false;
	port->connected=false;
	port->explicit_contract=false;
	port->pd_capable=false;
	port->nr_partner_src=port->nr_partner_snk=0;
	port->reported_role=USB_ROLE_NONE;
	port->orientation=TYPEC_ORIENTATION_NONE;
	port->vbus_source=port->vconn_source=false;
	port->toggling=false;
	port->hard_reset_count=port->caps_count=port->soft_reset_count=0;
	tcpm_reset_ids(port);
}

int tcpm_begin_unattached(tcpm_port*port){
	int r;
	tcpm_detach(port);
	if(port->port_type==TYPEC_PORT_DRP&&port->try_role_valid){
		if(port->try_role==TYPEC_SOURCE){
			if(port->tcpc->try_role)r=port->tcpc->try_role(port->tcpc,TYPEC_SOURCE);
			else r=port->tcpc->set_cc(port->tcpc,port->source_rp);
			if(!r){
				tcpm_set_state_delayed(port,TCPM_TRY_SOURCE,PD_T_DRP_TRY,TCPM_TOGGLING);
				return 0;
			}
		}else{
			if(port->tcpc->try_role)r=port->tcpc->try_role(port->tcpc,TYPEC_SINK);
			else r=port->tcpc->set_cc(port->tcpc,TYPEC_CC_RD);
			if(!r){
				tcpm_set_state_delayed(port,TCPM_TRY_SINK,PD_T_DRP_TRY,TCPM_TOGGLING);
				return 0;
			}
		}
	}
	if(port->tcpc->start_toggling){
		r=port->tcpc->start_toggling(port->tcpc,port->port_type,port->source_rp);
		if(!r){
			port->toggling=true;
			port->state=TCPM_TOGGLING;
			return 0;
		}
	}
	port->toggling=false;
	r=port->tcpc->set_cc(port->tcpc,port->port_type==TYPEC_PORT_SRC?port->source_rp:TYPEC_CC_RD);
	if(!r)port->state=TCPM_TOGGLING;
	return r;
}

bool tcpm_source_candidate(const tcpm_port*port){
	return (tcpm_is_rd(port->cc1)&&!tcpm_is_rd(port->cc2))||
		(tcpm_is_rd(port->cc2)&&!tcpm_is_rd(port->cc1));
}

bool tcpm_sink_candidate(const tcpm_port*port){
	return ((tcpm_is_rp(port->cc1)&&!tcpm_is_rp(port->cc2))||
		(tcpm_is_rp(port->cc2)&&!tcpm_is_rp(port->cc1)))&&
		port->vbus_present;
}

bool tcpm_disconnected(const tcpm_port*port){
	typec_cc_status active=port->polarity==TYPEC_POLARITY_CC2?
		port->cc2:port->cc1;
	return port->pwr_role==TYPEC_SOURCE?!tcpm_is_rd(active):
		(!tcpm_is_rp(active)||!port->vbus_present);
}

int tcpm_attach_source(tcpm_port*port){
	typec_cc_status inactive;
	int r;
	port->polarity=tcpm_is_rd(port->cc2)?TYPEC_POLARITY_CC2:
		TYPEC_POLARITY_CC1;
	inactive=port->polarity==TYPEC_POLARITY_CC2?port->cc1:port->cc2;
	if((r=port->tcpc->set_polarity(port->tcpc,port->polarity))!=0)return r;
	if((r=port->tcpc->set_cc(port->tcpc,port->source_rp))!=0)return r;
	if((r=tcpm_tcpc_set_vconn(port,inactive==TYPEC_CC_RA))!=0)return r;
	if((r=tcpm_tcpc_set_vbus(port,true,false))!=0)return r;
	port->toggling=false;
	port->pwr_role=TYPEC_SOURCE;
	port->data_role=tcpm_source_data_role(port);
	if((r=tcpm_set_roles(port,true,port->pwr_role,port->data_role))!=0)return r;
	port->connected=true;
	tcpm_set_state(port,TCPM_SRC_STARTUP);
	dev_info(
		port->dev,
		"Type-C attached as source/%s on CC%u",
		port->data_role==TYPEC_HOST?"host":"device",
		port->polarity==TYPEC_POLARITY_CC2?2U:1U
	);
	return 0;
}
