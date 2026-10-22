/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "tcpm-state"
#include"tcpm.h"
#include<kernel/task/wait-event.h>

static void tcpm_run_state(tcpm_port*port){
	int r=0;
	port->state_dirty=false;
	switch(port->state){
		case TCPM_UNATTACHED:r=tcpm_begin_unattached(port);break;
		case TCPM_TRY_SOURCE:
		case TCPM_TRY_SINK:break;
		case TCPM_TOGGLING:
			if(!port->toggling&&port->tcpc->start_toggling){
				r=port->tcpc->start_toggling(port->tcpc,port->port_type,port->source_rp);
				if(!r)port->toggling=true;
			}break;
		case TCPM_SRC_STARTUP:
			port->negotiated_rev=port->max_rev;
			port->explicit_contract=false;
			port->caps_count=0;
			tcpm_reset_ids(port);
			r=tcpm_tcpc_set_pd_rx(port,port->pd_supported);
			if(!r)tcpm_set_state(port,port->pd_supported?TCPM_SRC_SEND_CAP:TCPM_SRC_READY);
			break;
		case TCPM_SRC_SEND_CAP:
			if(port->caps_count++>PD_N_HARD_RESET_COUNT*2U){
				tcpm_set_state(port,TCPM_HARD_RESET_SEND);break;
			}
			r=tcpm_send_data(port,PD_DATA_SOURCE_CAP,port->src_pdo,port->nr_src_pdo,TCPM_SRC_WAIT_REQUEST,0,TCPM_HARD_RESET_SEND);
			break;
		case TCPM_SRC_WAIT_REQUEST:
			tcpm_set_state_delayed(port,TCPM_SRC_WAIT_REQUEST,PD_T_SEND_SOURCE_CAP,TCPM_SRC_SEND_CAP);break;
		case TCPM_SRC_SEND_ACCEPT:
			r=tcpm_send_control(port,PD_CTRL_ACCEPT,TCPM_SRC_TRANSITION,PD_T_SRC_TRANSITION,TCPM_HARD_RESET_SEND);break;
		case TCPM_SRC_TRANSITION:
			if(port->tcpc->set_supply)
				r=port->tcpc->set_supply(port->tcpc,port->req_mv,port->req_ma);
			if(!r){
				port->explicit_contract=true;
				r=tcpm_send_control(port,PD_CTRL_PS_RDY,TCPM_SRC_READY,0,TCPM_HARD_RESET_SEND);
			}
			break;
		case TCPM_SRC_READY:
			port->hard_reset_count=port->caps_count=port->soft_reset_count=0;
			(void)tcpm_apply_role(port);break;
		case TCPM_SNK_STARTUP:
			port->negotiated_rev=port->max_rev;
			port->explicit_contract=false;
			port->caps_count=0;
			tcpm_reset_ids(port);
			r=tcpm_tcpc_set_pd_rx(port,port->pd_supported);
			if(!r)tcpm_set_state(port,port->pd_supported?TCPM_SNK_WAIT_CAP:TCPM_SNK_READY);
			break;
		case TCPM_SNK_WAIT_CAP:
			tcpm_set_state_delayed(port,TCPM_SNK_WAIT_CAP,PD_T_SINK_WAIT_CAP,port->caps_count++?TCPM_HARD_RESET_SEND:TCPM_SNK_GET_CAP);break;
		case TCPM_SNK_GET_CAP:
			r=tcpm_send_control(port,PD_CTRL_GET_SOURCE_CAP,TCPM_SNK_WAIT_CAP,0,TCPM_HARD_RESET_SEND);break;
		case TCPM_SNK_SEND_REQUEST:
			r=tcpm_send_data(port,PD_DATA_REQUEST,&port->sink_request,1,TCPM_SNK_WAIT_ACCEPT,0,TCPM_HARD_RESET_SEND);break;
		case TCPM_SNK_WAIT_ACCEPT:
			tcpm_set_state_delayed(port,TCPM_SNK_WAIT_ACCEPT,PD_T_SENDER_RESPONSE,TCPM_HARD_RESET_SEND);break;
		case TCPM_SNK_WAIT_PSRDY:break;
		case TCPM_SNK_READY:
			port->hard_reset_count=port->caps_count=port->soft_reset_count=0;
			(void)tcpm_apply_role(port);break;
		case TCPM_SOFT_RESET_SEND:
			r=tcpm_send_control(port,PD_CTRL_SOFT_RESET,TCPM_SOFT_RESET_WAIT,0,TCPM_HARD_RESET_SEND);break;
		case TCPM_SOFT_RESET_WAIT:
			tcpm_set_state_delayed(port,TCPM_SOFT_RESET_WAIT,PD_T_SENDER_RESPONSE,TCPM_HARD_RESET_SEND);break;
		case TCPM_SOFT_RESET_ACCEPT:
			r=tcpm_send_control(port,PD_CTRL_ACCEPT,port->pwr_role==TYPEC_SOURCE?TCPM_SRC_SEND_CAP:TCPM_SNK_WAIT_CAP,0,TCPM_HARD_RESET_SEND);break;
		case TCPM_HARD_RESET_SEND:
			if(port->hard_reset_count>=PD_N_HARD_RESET_COUNT){
				tcpm_set_state(port,TCPM_ERROR_RECOVERY);break;
			}
			r=tcpm_send(port,TCPC_TX_HARD_RESET,NULL,TCPM_HARD_RESET_BEGIN,PD_T_PS_HARD_RESET,TCPM_ERROR_RECOVERY);break;
		case TCPM_HARD_RESET_BEGIN:
			port->hard_reset_count++;
			port->explicit_contract=false;
			port->pd_capable=false;
			port->tx_pending=false;
			(void)tcpm_tcpc_set_pd_rx(port,false);
			(void)tcpm_tcpc_set_vconn(port,false);
			if(port->pwr_role==TYPEC_SOURCE){
				(void)tcpm_tcpc_set_vbus(port,false,false);
				tcpm_set_state_delayed(port,TCPM_HARD_RESET_SOURCE_ON,PD_T_SRC_RECOVER,TCPM_HARD_RESET_SOURCE_ON);
			}else{
				(void)tcpm_tcpc_set_vbus(port,false,false);
				tcpm_set_state_delayed(port,TCPM_HARD_RESET_SINK_ON,PD_T_SAFE_0V,TCPM_HARD_RESET_SINK_ON);
			}break;
		case TCPM_HARD_RESET_SOURCE_ON:
			if((r=tcpm_tcpc_set_vbus(port,true,false))==0){
				typec_cc_status inactive=port->polarity==TYPEC_POLARITY_CC2?
					port->cc1:port->cc2;
				if(inactive==TYPEC_CC_RA)
					r=tcpm_tcpc_set_vconn(port,true);
			}
			if(!r)
				tcpm_set_state(port,TCPM_SRC_STARTUP);
			break;
		case TCPM_HARD_RESET_SINK_ON:
			tcpm_refresh_vbus(port);
			if(port->vbus_present)tcpm_set_state(port,TCPM_SNK_STARTUP);
			else tcpm_set_state(port,TCPM_ERROR_RECOVERY);
			break;
		case TCPM_DR_SWAP_SEND:
			r=tcpm_send_control(port,PD_CTRL_DR_SWAP,TCPM_DR_SWAP_WAIT,0,tcpm_ready_state(port));break;
		case TCPM_DR_SWAP_WAIT:
			tcpm_set_state_delayed(port,TCPM_DR_SWAP_WAIT,PD_T_SENDER_RESPONSE,tcpm_ready_state(port));break;
		case TCPM_DR_SWAP_ACCEPT:
			r=tcpm_send_control(port,PD_CTRL_ACCEPT,TCPM_DR_SWAP_CHANGE,0,tcpm_ready_state(port));break;
		case TCPM_DR_SWAP_CHANGE:
			port->data_role=port->data_role==TYPEC_HOST?TYPEC_DEVICE:TYPEC_HOST;
			r=tcpm_apply_role(port);
			if(!r)tcpm_set_state(port,tcpm_ready_state(port));
			break;
		case TCPM_PR_SWAP_SEND:
			r=tcpm_send_control(port,PD_CTRL_PR_SWAP,TCPM_PR_SWAP_WAIT,0,tcpm_ready_state(port));break;
		case TCPM_PR_SWAP_WAIT:
			tcpm_set_state_delayed(port,TCPM_PR_SWAP_WAIT,PD_T_SENDER_RESPONSE,tcpm_ready_state(port));break;
		case TCPM_PR_SWAP_ACCEPT:
			r=tcpm_send_control(port,PD_CTRL_ACCEPT,TCPM_PR_SWAP_START,0,TCPM_ERROR_RECOVERY);break;
		case TCPM_PR_SWAP_START:
			if(port->pwr_role==TYPEC_SOURCE)
				tcpm_set_state_delayed(port,TCPM_PR_SWAP_SRC_OFF,PD_T_SRC_TRANSITION,TCPM_PR_SWAP_SRC_OFF);
			else tcpm_set_state(port,TCPM_PR_SWAP_SNK_WAIT_OFF);
			break;
		case TCPM_PR_SWAP_SRC_OFF:
			if((r=tcpm_tcpc_set_vbus(port,false,false))!=0)break;
			if((r=port->tcpc->set_cc(port->tcpc,TYPEC_CC_RD))!=0)break;
			port->pwr_role=TYPEC_SINK;
			if((r=tcpm_apply_role(port))==0)
				r=tcpm_send_control(port,PD_CTRL_PS_RDY,TCPM_PR_SWAP_SRC_WAIT_ON,0,TCPM_ERROR_RECOVERY);
			break;
		case TCPM_PR_SWAP_SRC_WAIT_ON:
			tcpm_set_state_delayed(port,TCPM_PR_SWAP_SRC_WAIT_ON,PD_T_PS_TRANSITION,TCPM_ERROR_RECOVERY);break;
		case TCPM_PR_SWAP_SNK_WAIT_OFF:
			tcpm_set_state_delayed(port,TCPM_PR_SWAP_SNK_WAIT_OFF,PD_T_PS_TRANSITION,TCPM_ERROR_RECOVERY);break;
		case TCPM_PR_SWAP_SNK_ON:
			(void)tcpm_tcpc_set_vbus(port,false,false);
			if((r=port->tcpc->set_cc(port->tcpc,port->source_rp))!=0)break;
			if((r=tcpm_tcpc_set_vbus(port,true,false))!=0)break;
			port->pwr_role=TYPEC_SOURCE;
			if((r=tcpm_apply_role(port))==0)
				tcpm_set_state_delayed(port,TCPM_PR_SWAP_SNK_PSRDY,PD_T_NEWSRC,TCPM_PR_SWAP_SNK_PSRDY);
			break;
		case TCPM_PR_SWAP_SNK_PSRDY:
			r=tcpm_send_control(port,PD_CTRL_PS_RDY,TCPM_SRC_STARTUP,PD_T_SWAP_SRC_START,TCPM_ERROR_RECOVERY);break;
		case TCPM_VCONN_SWAP_SEND:
			r=tcpm_send_control(port,PD_CTRL_VCONN_SWAP,TCPM_VCONN_SWAP_WAIT,0,tcpm_ready_state(port));break;
		case TCPM_VCONN_SWAP_WAIT:
			tcpm_set_state_delayed(port,TCPM_VCONN_SWAP_WAIT,PD_T_SENDER_RESPONSE,tcpm_ready_state(port));break;
		case TCPM_VCONN_SWAP_ACCEPT:
			r=tcpm_send_control(port,PD_CTRL_ACCEPT,TCPM_VCONN_SWAP_START,0,tcpm_ready_state(port));break;
		case TCPM_VCONN_SWAP_START:
			if(port->vconn_source)
				tcpm_set_state_delayed(port,TCPM_VCONN_SWAP_WAIT_PSRDY,PD_T_VCONN_SOURCE_ON,TCPM_HARD_RESET_SEND);
			else if((r=tcpm_tcpc_set_vconn(port,true))==0)
				r=tcpm_send_control(port,PD_CTRL_PS_RDY,tcpm_ready_state(port),0,TCPM_HARD_RESET_SEND);
			break;
		case TCPM_VCONN_SWAP_WAIT_PSRDY:break;
		case TCPM_BIST:
			if(BDO_MODE_MASK(port->bist_request)==BDO_MODE_CARRIER2){
				r=port->tcpc->pd_transmit(port->tcpc,TCPC_TX_BIST_MODE_2,NULL,port->negotiated_rev);
				if(!r)tcpm_set_state_delayed(port,TCPM_BIST,PD_T_BIST_CONT_MODE,TCPM_ERROR_RECOVERY);
			}else tcpm_set_state(port,tcpm_ready_state(port));
			break;
		case TCPM_ERROR_RECOVERY:
			tcpm_detach(port);
			tcpm_set_state_delayed(port,TCPM_ERROR_RECOVERY_WAIT,PD_T_ERROR_RECOVERY,TCPM_UNATTACHED);break;
		case TCPM_ERROR_RECOVERY_WAIT:break;
	}
	if(r&&r!=EBUSY){
		dev_warn(port->dev,"TCPM state %u failed: %s",(unsigned)port->state,strerror(r));
		if(port->state!=TCPM_ERROR_RECOVERY)
			tcpm_set_state(port,TCPM_ERROR_RECOVERY);
	}
}

static uint64_t tcpm_next_deadline(const tcpm_port*port){
	uint64_t deadline=0,list[]={port->state_deadline,port->tx_deadline,port->attach_deadline,port->detach_deadline,port->role_retry_deadline};
	for(unsigned i=0;i<ARRAY_SIZE(list);i++)
		if(list[i]&&(!deadline||list[i]<deadline))deadline=list[i];
	return deadline;
}

static void tcpm_process_deadlines(tcpm_port*port){
	uint64_t now=tcpm_now();
	if(port->tx_pending&&port->tx_deadline&&now>=port->tx_deadline)
		tcpm_tx_failed(port);
	if(port->state_deadline&&now>=port->state_deadline){
		port->state_deadline=0;
		tcpm_set_state(port,port->timeout_state);
	}
	if(port->attach_deadline&&now>=port->attach_deadline){
		port->attach_deadline=0;
		tcpm_refresh_cc(port);
		tcpm_refresh_vbus(port);
		if(tcpm_source_candidate(port)&&port->port_type!=TYPEC_PORT_SNK){
			if(tcpm_attach_source(port))tcpm_set_state(port,TCPM_ERROR_RECOVERY);
		}else if(tcpm_sink_candidate(port)&&port->port_type!=TYPEC_PORT_SRC){
			if(tcpm_attach_sink(port))tcpm_set_state(port,TCPM_ERROR_RECOVERY);
		}
	}
	if(port->detach_deadline&&now>=port->detach_deadline){
		port->detach_deadline=0;
		tcpm_refresh_cc(port);
		tcpm_refresh_vbus(port);
		if(port->attached&&tcpm_disconnected(port)){
			dev_info(port->dev,"Type-C detached");
			tcpm_set_state(port,TCPM_UNATTACHED);
		}
	}
	if(port->role_retry_deadline&&now>=port->role_retry_deadline){
		port->role_retry_deadline=0;
		(void)tcpm_set_path(port);
	}
}

// an event, a message or a stop came, each set before port->wait is woken
static bool tcpm_work_pending(tcpm_port*port){
	return __atomic_load_n(&port->events,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&port->rx_count,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&port->stopping,__ATOMIC_ACQUIRE);
}

int tcpm_worker(void*argument){
	tcpm_port*port=argument;
	while(!__atomic_load_n(&port->stopping,__ATOMIC_ACQUIRE)){
		tcpm_rx_event rx;
		uint32_t events;
		if(mutex_lock_uninterruptible(&port->lock)!=0)break;
		spinlock_lock(&port->event_lock);
		events=port->events;
		port->events=0;
		spinlock_unlock(&port->event_lock);
		if(events&TCPM_EVENT_TX)tcpm_process_tx(port,port->tx_status);
		if(events&TCPM_EVENT_HARD_RST){
			tcpm_flush_rx(port);
			tcpm_set_state(port,TCPM_HARD_RESET_BEGIN);
		}
		if(events&TCPM_EVENT_TCPC_RST){
			tcpm_flush_rx(port);
			int r=port->tcpc->init(port->tcpc);
			if(r)dev_warn(port->dev,"TCPC reinitialization failed: %s",strerror(r));
			tcpm_set_state(port,TCPM_ERROR_RECOVERY);
		}
		if(events&TCPM_EVENT_ERROR){
			tcpm_flush_rx(port);
			tcpm_set_state(port,TCPM_ERROR_RECOVERY);
		}
		if(events&TCPM_EVENT_CC)tcpm_refresh_cc(port);
		if(events&TCPM_EVENT_VBUS)tcpm_refresh_vbus(port);
		if(events&(TCPM_EVENT_CC|TCPM_EVENT_VBUS))tcpm_connection_changed(port);
		while(tcpm_pop_rx(port,&rx)){
			tcpm_handle_message(port,&rx);
			if(port->state==TCPM_ERROR_RECOVERY||port->state==TCPM_HARD_RESET_SEND||port->state==TCPM_HARD_RESET_BEGIN){
				tcpm_flush_rx(port);break;
			}
		}
		if((events&TCPM_EVENT_REQUEST)||port->request_none||port->requested_data>=0||port->requested_power>=0||port->requested_vconn>=0)
			tcpm_handle_requests(port);
		tcpm_process_deadlines(port);
		for(unsigned i=0;port->state_dirty&&i<64U;i++)tcpm_run_state(port);
		uint64_t deadline=tcpm_next_deadline(port),now=tcpm_now();
		uint64_t delay=deadline?(deadline>now?deadline-now:1U):1000U;
		mutex_unlock(&port->lock);
		/*
		 * On the queue before looking for more to do: what came while the
		 * state machine ran is seen now, and what comes after wakes it,
		 * rather than waiting out the deadline.
		 */
		(void)wait_event_timeout(&port->wait,tcpm_work_pending(port),delay);
	}
	return 0;
}
