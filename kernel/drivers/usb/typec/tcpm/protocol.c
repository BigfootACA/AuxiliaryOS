/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "tcpm-protocol"
#include"tcpm.h"

static unsigned tcpm_rp_current(typec_cc_status cc){
	return cc==TYPEC_CC_RP_3_0?3000U:(cc==TYPEC_CC_RP_1_5?1500U:500U);
}

int tcpm_attach_sink(tcpm_port*port){
	typec_cc_status active;
	int r;
	port->polarity=tcpm_is_rp(port->cc2)?TYPEC_POLARITY_CC2:
		TYPEC_POLARITY_CC1;
	active=port->polarity==TYPEC_POLARITY_CC2?port->cc2:port->cc1;
	if((r=port->tcpc->set_polarity(port->tcpc,port->polarity))!=0)return r;
	if((r=port->tcpc->set_cc(port->tcpc,TYPEC_CC_RD))!=0)return r;
	if((r=tcpm_tcpc_set_vbus(port,false,true))!=0)return r;
	if(port->tcpc->set_current_limit)
		(void)port->tcpc->set_current_limit(port->tcpc,tcpm_rp_current(active),5000U);
	port->toggling=false;
	port->pwr_role=TYPEC_SINK;
	port->data_role=tcpm_sink_data_role(port);
	if((r=tcpm_set_roles(port,true,port->pwr_role,port->data_role))!=0)return r;
	port->connected=true;
	tcpm_set_state(port,TCPM_SNK_STARTUP);
	dev_info(
		port->dev,
		"Type-C attached as sink/%s on CC%u",
		port->data_role==TYPEC_HOST?"host":"device",
		port->polarity==TYPEC_POLARITY_CC2?2U:1U
	);
	return 0;
}

void tcpm_refresh_cc(tcpm_port*port){
	typec_cc_status cc1=TYPEC_CC_OPEN,cc2=TYPEC_CC_OPEN;
	if(port->tcpc->get_cc(port->tcpc,&cc1,&cc2))return;
	port->cc1=cc1;
	port->cc2=cc2;
}

void tcpm_refresh_vbus(tcpm_port*port){
	int present=port->tcpc->get_vbus(port->tcpc);
	if(present>=0)port->vbus_present=present!=0;
}

void tcpm_connection_changed(tcpm_port*port){
	uint64_t now=tcpm_now();
	if(port->attached){
		if(tcpm_disconnected(port)){
			if(!port->detach_deadline)
				port->detach_deadline=now+PD_T_PD_DEBOUNCE;
		}else port->detach_deadline=0;
		return;
	}
	if(tcpm_source_candidate(port)&&port->port_type!=TYPEC_PORT_SNK){
		port->toggling=false;
		if(!port->attach_deadline)
			port->attach_deadline=now+PD_T_CC_DEBOUNCE;
	}else if(tcpm_sink_candidate(port)&&port->port_type!=TYPEC_PORT_SRC){
		port->toggling=false;
		if(!port->attach_deadline)
			port->attach_deadline=now+PD_T_CC_DEBOUNCE;
	}else port->attach_deadline=0;
}

typedef struct tcpm_offer{
	uint32_t rdo;
	unsigned mv;
	unsigned ma;
	unsigned mw;
	bool valid;
}tcpm_offer;

static void tcpm_consider_offer(tcpm_port*port,tcpm_offer*best,unsigned src_index,uint32_t src,uint32_t sink){
	pd_pdo_type st=pdo_type(src),kt=pdo_type(sink);
	unsigned min_mv=0,max_mv=0,ma=0,mw=0,flags=RDO_NO_SUSPEND;
	uint32_t rdo=0;
	if(st==PDO_TYPE_APDO){
		if(kt!=PDO_TYPE_APDO||pdo_apdo_type(src)!=APDO_TYPE_PPS||pdo_apdo_type(sink)!=APDO_TYPE_PPS||port->negotiated_rev<PD_REV30)return;
		min_mv=pdo_pps_apdo_min_voltage(src);
		if(pdo_pps_apdo_min_voltage(sink)>min_mv)
			min_mv=pdo_pps_apdo_min_voltage(sink);
		max_mv=pdo_pps_apdo_max_voltage(src);
		if(pdo_pps_apdo_max_voltage(sink)<max_mv)
			max_mv=pdo_pps_apdo_max_voltage(sink);
		if(min_mv>max_mv)return;
		ma=pdo_pps_apdo_max_current(src);
		if(pdo_pps_apdo_max_current(sink)<ma)
			ma=pdo_pps_apdo_max_current(sink);
		mw=max_mv*ma/1000U;
		rdo=RDO_PROG(src_index,max_mv,ma,flags);
	}else{
		unsigned src_min,src_max,sink_min,sink_max,src_ma=UINT_MAX,
			sink_ma=UINT_MAX,src_mw=UINT_MAX,sink_mw=UINT_MAX;
		if(st==PDO_TYPE_FIXED){
			src_min=src_max=pdo_fixed_voltage(src);
			src_ma=pdo_fixed_current(src);
		}else{
			src_min=pdo_min_voltage(src);
			src_max=pdo_max_voltage(src);
			if(st==PDO_TYPE_BATT)src_mw=pdo_max_power(src);
			else src_ma=pdo_max_current(src);
		}
		if(kt==PDO_TYPE_FIXED){
			sink_min=sink_max=pdo_fixed_voltage(sink);
			sink_ma=pdo_fixed_current(sink);
		}else if(kt==PDO_TYPE_APDO)return;
		else{
			sink_min=pdo_min_voltage(sink);
			sink_max=pdo_max_voltage(sink);
			if(kt==PDO_TYPE_BATT)sink_mw=pdo_max_power(sink);
			else sink_ma=pdo_max_current(sink);
		}
		min_mv=src_min>sink_min?src_min:sink_min;
		max_mv=src_max<sink_max?src_max:sink_max;
		if(min_mv>max_mv)return;
		if(st==PDO_TYPE_BATT){
			mw=src_mw<sink_mw?src_mw:sink_mw;
			if(sink_ma!=UINT_MAX&&max_mv)
				mw=(max_mv*sink_ma/1000U)<mw?
					max_mv*sink_ma/1000U:mw;
			if(mw==UINT_MAX)return;
			rdo=RDO_BATT(src_index,mw,mw,flags);
			ma=max_mv?mw*1000U/max_mv:0;
		}else{
			ma=src_ma<sink_ma?src_ma:sink_ma;
			if(sink_mw!=UINT_MAX&&max_mv&&sink_mw*1000U/max_mv<ma)
				ma=sink_mw*1000U/max_mv;
			if(ma==UINT_MAX)return;
			mw=max_mv*ma/1000U;
			rdo=RDO_FIXED(src_index,ma,ma,flags);
		}
	}
	if(port->snk_pdo[0]&PDO_FIXED_USB_COMM)flags|=RDO_USB_COMM;
	if(mw<port->operating_snk_mw)flags|=RDO_CAP_MISMATCH;
	/* Flags occupy the same bits in all RDO encodings. */
	rdo|=flags;
	if(!best->valid||mw>best->mw)*best=(tcpm_offer){
		.rdo=rdo,
		.mv=max_mv,
		.ma=ma,
		.mw=mw,
		.valid=true,
	};
}

static int tcpm_select_pdo(tcpm_port*port){
	tcpm_offer best={0};
	for(unsigned s=0;s<port->nr_partner_src;s++)
		for(unsigned k=0;k<port->nr_snk_pdo;k++)
			tcpm_consider_offer(port,&best,s+1U,port->partner_src[s],port->snk_pdo[k]);
	if(!best.valid)return ENOTSUP;
	port->sink_request=best.rdo;
	port->req_mv=best.mv;
	port->req_ma=best.ma;
	port->req_mw=best.mw;
	return 0;
}

static int tcpm_validate_request(tcpm_port*port,uint32_t request){
	unsigned index=rdo_index(request),mv=0,ma=0,mw=0;
	uint32_t pdo;
	if(!index||index>port->nr_src_pdo)return EINVAL;
	pdo=port->src_pdo[index-1U];
	switch(pdo_type(pdo)){
		case PDO_TYPE_FIXED:
			mv=pdo_fixed_voltage(pdo);
			ma=rdo_op_current(request);
			if(!ma||ma>pdo_fixed_current(pdo)||rdo_max_current(request)>pdo_fixed_current(pdo))return ERANGE;
			mw=mv*ma/1000U;
			break;
		case PDO_TYPE_VAR:
			mv=pdo_max_voltage(pdo);
			ma=rdo_op_current(request);
			if(!ma||ma>pdo_max_current(pdo)||rdo_max_current(request)>pdo_max_current(pdo))return ERANGE;
			mw=mv*ma/1000U;
			break;
		case PDO_TYPE_BATT:
			mv=pdo_max_voltage(pdo);
			mw=rdo_op_power(request);
			if(!mw||mw>pdo_max_power(pdo)||rdo_max_power(request)>pdo_max_power(pdo))return ERANGE;
			ma=mw*1000U/mv;
			break;
		case PDO_TYPE_APDO:
			if(pdo_apdo_type(pdo)!=APDO_TYPE_PPS)return ENOTSUP;
			mv=rdo_prog_voltage(request);
			ma=rdo_prog_current(request);
			if(mv<pdo_pps_apdo_min_voltage(pdo)||mv>pdo_pps_apdo_max_voltage(pdo)||!ma||ma>pdo_pps_apdo_max_current(pdo))return ERANGE;
			mw=mv*ma/1000U;
			break;
	}
	if((mv!=5000U||pdo_type(pdo)!=PDO_TYPE_FIXED)&&!port->tcpc->set_supply)return ENOTSUP;
	port->sink_request=request;
	port->req_mv=mv;
	port->req_ma=ma;
	port->req_mw=mw;
	return 0;
}

static void tcpm_protocol_error(tcpm_port*port){
	if(port->soft_reset_count++<1U)tcpm_set_state(port,TCPM_SOFT_RESET_SEND);
	else tcpm_set_state(port,TCPM_HARD_RESET_SEND);
}

static bool tcpm_swap_allowed(const tcpm_port*port,pd_ctrl_msg_type swap){
	if(!port->explicit_contract)return false;
	if(swap==PD_CTRL_DR_SWAP)return port->data_policy==TCPM_DATA_DUAL;
	if(swap==PD_CTRL_PR_SWAP)return port->port_type==TYPEC_PORT_DRP;
	return true;
}

static void tcpm_reject_unsupported(tcpm_port*port){
	tcpm_state ready=tcpm_ready_state(port);
	pd_ctrl_msg_type reply=port->negotiated_rev>=PD_REV30?PD_CTRL_NOT_SUPP:PD_CTRL_REJECT;
	(void)tcpm_send_control(port,reply,ready,0,ready);
}

static void tcpm_handle_control(tcpm_port*port,pd_ctrl_msg_type type){
	switch(type){
		case PD_CTRL_GOOD_CRC:
		case PD_CTRL_PING:return;
		case PD_CTRL_GET_SOURCE_CAP:
			if(port->pwr_role==TYPEC_SOURCE)
				tcpm_set_state(port,TCPM_SRC_SEND_CAP);
			else tcpm_reject_unsupported(port);
			return;
		case PD_CTRL_GET_SINK_CAP:
			if(port->nr_snk_pdo){
				(void)tcpm_send_data(
					port,
					PD_DATA_SINK_CAP,
					port->snk_pdo,
					port->nr_snk_pdo,
					tcpm_ready_state(port),
					0,
					tcpm_ready_state(port)
				);
			}
			return;
		case PD_CTRL_SOFT_RESET:
			tcpm_reset_ids(port);
			port->explicit_contract=false;
			tcpm_set_state(port,TCPM_SOFT_RESET_ACCEPT);return;
		case PD_CTRL_ACCEPT:
			switch(port->state){
				case TCPM_SNK_WAIT_ACCEPT:
					tcpm_set_state_delayed(port,TCPM_SNK_WAIT_PSRDY,PD_T_PS_TRANSITION,TCPM_HARD_RESET_SEND);return;
				case TCPM_SOFT_RESET_WAIT:
					tcpm_reset_ids(port);
					port->soft_reset_count=0;
					tcpm_set_state(port,port->pwr_role==TYPEC_SOURCE?TCPM_SRC_SEND_CAP:TCPM_SNK_WAIT_CAP);return;
				case TCPM_DR_SWAP_WAIT:tcpm_set_state(port,TCPM_DR_SWAP_CHANGE);return;
				case TCPM_PR_SWAP_WAIT:tcpm_set_state(port,TCPM_PR_SWAP_START);return;
				case TCPM_VCONN_SWAP_WAIT:tcpm_set_state(port,TCPM_VCONN_SWAP_START);return;
				default:tcpm_protocol_error(port);return;
			}
		case PD_CTRL_REJECT:
		case PD_CTRL_WAIT:
		case PD_CTRL_NOT_SUPP:
			if(port->state==TCPM_SNK_WAIT_ACCEPT)
				tcpm_set_state(port,port->explicit_contract?TCPM_SNK_READY:TCPM_SNK_WAIT_CAP);
			else if(port->state==TCPM_DR_SWAP_WAIT||port->state==TCPM_PR_SWAP_WAIT||port->state==TCPM_VCONN_SWAP_WAIT)
				tcpm_set_state(port,tcpm_ready_state(port));
			else tcpm_protocol_error(port);
			return;
		case PD_CTRL_PS_RDY:
			if(port->state==TCPM_SNK_WAIT_PSRDY){
				if(port->tcpc->set_current_limit)
					(void)port->tcpc->set_current_limit(port->tcpc,port->req_ma,port->req_mv);
				port->explicit_contract=true;
				port->pd_capable=true;
				tcpm_set_state(port,TCPM_SNK_READY);
			}else if(port->state==TCPM_PR_SWAP_SRC_WAIT_ON){
				tcpm_set_state(port,TCPM_SNK_STARTUP);
			}else if(port->state==TCPM_PR_SWAP_SNK_WAIT_OFF){
				tcpm_set_state(port,TCPM_PR_SWAP_SNK_ON);
			}else if(port->state==TCPM_VCONN_SWAP_WAIT_PSRDY){
				(void)tcpm_tcpc_set_vconn(port,false);
				tcpm_set_state(port,tcpm_ready_state(port));
			}else tcpm_protocol_error(port);
			return;
		case PD_CTRL_DR_SWAP:
		case PD_CTRL_PR_SWAP:
		case PD_CTRL_VCONN_SWAP:
			if(!tcpm_swap_allowed(port,type)){
				tcpm_reject_unsupported(port);
			}else tcpm_set_state(port,type==PD_CTRL_DR_SWAP?TCPM_DR_SWAP_ACCEPT:(type==PD_CTRL_PR_SWAP?TCPM_PR_SWAP_ACCEPT:TCPM_VCONN_SWAP_ACCEPT));
			return;
		default:
			tcpm_reject_unsupported(port);
	}
}

static void tcpm_handle_data(tcpm_port*port,pd_data_msg_type type,const pd_message*message,unsigned count){
	switch(type){
		case PD_DATA_SOURCE_CAP:
			if(!count)return;
			port->nr_partner_src=count;
			for(unsigned i=0;i<count;i++)
				port->partner_src[i]=pd_le32(message->payload[i]);
			if(tcpm_validate_pdos(port->partner_src,count,true)){
				tcpm_protocol_error(port);return;
			}
			if(port->pwr_role!=TYPEC_SINK){
				tcpm_protocol_error(port);
				return;
			}
			if(tcpm_select_pdo(port)){
				tcpm_set_state(port,TCPM_HARD_RESET_SEND);
				return;
			}
			port->pd_capable=true;
			port->caps_count=0;
			tcpm_set_state(port,TCPM_SNK_SEND_REQUEST);return;
		case PD_DATA_REQUEST:
			if(port->pwr_role!=TYPEC_SOURCE||count!=1U){
				tcpm_protocol_error(port);
				return;
			}
			if(tcpm_validate_request(port,pd_le32(message->payload[0]))){
				tcpm_state next=port->explicit_contract?TCPM_SRC_READY:
					TCPM_SRC_WAIT_REQUEST;
				(void)tcpm_send_control(port,PD_CTRL_REJECT,next,0,next);
			}else{
				port->pd_capable=true;
				tcpm_set_state(port,TCPM_SRC_SEND_ACCEPT);
			}
			return;
		case PD_DATA_SINK_CAP:
			port->nr_partner_snk=count;
			for(unsigned i=0;i<count;i++)
				port->partner_snk[i]=pd_le32(message->payload[i]);
			if(count&&tcpm_validate_pdos(port->partner_snk,count,false))
				port->nr_partner_snk=0;
			return;
		case PD_DATA_BIST:
			if(count==1U){
				port->bist_request=pd_le32(message->payload[0]);
				tcpm_set_state(port,TCPM_BIST);
				return;
			}
			tcpm_reject_unsupported(port);
			return;
		case PD_DATA_VENDOR_DEF:
		case PD_DATA_ALERT:
		default:
			tcpm_reject_unsupported(port);
	}
}

void tcpm_handle_message(tcpm_port*port,const tcpm_rx_event*event){
	uint16_t header=pd_le16(event->message.header);
	unsigned count=pd_header_cnt(header),type=pd_header_type(header);
	unsigned rev=pd_header_rev(header),id=pd_header_msgid(header);
	unsigned sop=(unsigned)event->sop;
	if(event->sop>TCPC_TX_SOP_DEBUG_PRIME_PRIME||count>PD_MAX_PAYLOAD)return;
	if(header&PD_HEADER_EXT_HDR){
		(void)tcpm_send_control(port,PD_CTRL_NOT_SUPP,tcpm_ready_state(port),0,tcpm_ready_state(port));
		return;
	}
	if(!count&&type==PD_CTRL_SOFT_RESET){
		tcpm_handle_control(port,PD_CTRL_SOFT_RESET);return;
	}
	if(rev<PD_REV20||rev>PD_MAX_REV){
		tcpm_protocol_error(port);
		return;
	}
	if(port->rx_msgid[sop]==(int)id)return;
	port->rx_msgid[sop]=(int)id;
	if(rev<port->negotiated_rev&&rev>=PD_REV20)port->negotiated_rev=rev;
	if(count)tcpm_handle_data(port,(pd_data_msg_type)type,&event->message,count);
	else tcpm_handle_control(port,(pd_ctrl_msg_type)type);
}

bool tcpm_pop_rx(tcpm_port*port,tcpm_rx_event*out){
	bool have=false;
	spinlock_lock(&port->event_lock);
	if(port->rx_count){
		*out=port->rx[port->rx_tail];
		port->rx_tail=(port->rx_tail+1U)%TCPM_RX_DEPTH;
		port->rx_count--;
		have=true;
	}
	spinlock_unlock(&port->event_lock);
	return have;
}

void tcpm_flush_rx(tcpm_port*port){
	spinlock_lock(&port->event_lock);
	port->rx_head=port->rx_tail=port->rx_count=0;
	spinlock_unlock(&port->event_lock);
}

void tcpm_handle_requests(tcpm_port*port){
	if(port->request_none){
		port->request_none=false;
		tcpm_set_state(port,TCPM_ERROR_RECOVERY);
		return;
	}
	if(!port->attached){
		if(port->requested_power>=0&&port->port_type==TYPEC_PORT_DRP){
			port->try_role=(typec_role)port->requested_power;
			port->try_role_valid=true;
			port->requested_power=-1;
			tcpm_set_state(port,TCPM_ERROR_RECOVERY);
			return;
		}
		if(port->requested_data>=0&&port->port_type==TYPEC_PORT_DRP){
			port->try_role=port->requested_data==TYPEC_HOST?
				TYPEC_SOURCE:TYPEC_SINK;
			port->try_role_valid=true;
			port->requested_data=-1;
				tcpm_set_state(port,TCPM_ERROR_RECOVERY);
			}
		if(port->port_type!=TYPEC_PORT_DRP){
			port->requested_power=-1;
			port->requested_data=-1;
		}
		port->requested_vconn=-1;
		return;
	}
	if(port->requested_power==(int)port->pwr_role)port->requested_power=-1;
	if(port->requested_data==(int)port->data_role)port->requested_data=-1;
	if(port->requested_vconn==(int)port->vconn_role)port->requested_vconn=-1;
	if(!port->explicit_contract)return;
	if(port->requested_power>=0&&port->requested_power!=(int)port->pwr_role&&port->port_type==TYPEC_PORT_DRP){
		port->requested_power=-1;
		tcpm_set_state(port,TCPM_PR_SWAP_SEND);
		return;
	}
	if(port->requested_data>=0&&port->requested_data!=(int)port->data_role&&port->data_policy==TCPM_DATA_DUAL){
		port->requested_data=-1;
		tcpm_set_state(port,TCPM_DR_SWAP_SEND);
		return;
	}
	if(port->requested_vconn>=0&&port->requested_vconn!=(int)port->vconn_role){
		port->requested_vconn=-1;
		tcpm_set_state(port,TCPM_VCONN_SWAP_SEND);
	}
}
