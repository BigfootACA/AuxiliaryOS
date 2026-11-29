/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC GLINK Type-C altmode consumer, based on Linux. */

#define TAG "qcom-pmic-glink-altmode"
#include"pmic-glink-altmode.h"

static_assert(sizeof(qcom_pmic_glink_header)==12,"PMIC GLINK header wire size mismatch");
static_assert(sizeof(usbc_write_request)==24,"PMIC GLINK write request wire size mismatch");
static_assert(sizeof(usbc_sc8180x_notify)==24,"SC8180X PMIC GLINK notification wire size mismatch");
static_assert(sizeof(usbc_notify)==32,"PMIC GLINK notification wire size mismatch");

static bool pmic_altmode_online(qcom_pmic_glink_altmode*altmode){
	bool online;
	uintn_t flags=spinlock_lock_irqsave(&altmode->state_lock);
	online=altmode->online&&!altmode->stopping;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	return online;
}

bool pmic_altmode_stamp_event(qcom_pmic_glink_altmode*altmode,pmic_altmode_event*event){
	bool online;
	uintn_t flags=spinlock_lock_irqsave(&altmode->state_lock);
	online=altmode->online&&!altmode->stopping;
	if(online)event->generation=altmode->generation;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	return online;
}

static bool pmic_altmode_event_current(qcom_pmic_glink_altmode*altmode,const pmic_altmode_event*event){
	bool current;
	uintn_t flags=spinlock_lock_irqsave(&altmode->state_lock);
	current=altmode->online&&!altmode->stopping&&
		altmode->generation==event->generation;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	return current;
}

static pmic_altmode_event**pmic_altmode_event_slot(qcom_pmic_glink_altmode*altmode,const pmic_altmode_event*event){
	if(event->type==PMIC_ALTMODE_EVENT_STATE)return &altmode->pending_state;
	return NULL;
}

static int pmic_altmode_queue_error(qcom_pmic_glink_altmode *altmode, int error)
{
	uintn_t flags = spinlock_lock_irqsave(&altmode->state_lock);

	altmode->generation++;
	altmode->notifications_requested = false;
	__atomic_store_n(&altmode->resync, true, __ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&altmode->state_lock, flags);
	complete(&altmode->event_available);
	return error;
}

int pmic_altmode_queue(qcom_pmic_glink_altmode*altmode,const pmic_altmode_event*event){
	pmic_altmode_event**slot;
	pmic_altmode_event*copy,*pending;
	list node;
	uintn_t flags;
	if(unlikely(!altmode||!event))return EINVAL;
	if(event->type!=PMIC_ALTMODE_EVENT_STATE&&event->type!=PMIC_ALTMODE_EVENT_NOTIFY)return EINVAL;
	if (event->type == PMIC_ALTMODE_EVENT_NOTIFY &&
	    event->port >= ARRAY_SIZE(altmode->ports))
		return EINVAL;
	copy = malloc(sizeof(*copy));
	if (!copy)
		return pmic_altmode_queue_error(altmode, ENOMEM);
	*copy=*event;
	copy->node=(list){NULL,NULL};
	flags=spinlock_lock_irqsave(&altmode->event_lock);
	if(__atomic_load_n(&altmode->stopping,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&altmode->event_lock,flags);
		free(copy);
		return ECANCELED;
	}
	slot=pmic_altmode_event_slot(altmode,event);
	pending = slot ? *slot : NULL;
	if (pending) {
		node=pending->node;
		*pending=*event;
		pending->node=node;
		spinlock_unlock_irqrestore(&altmode->event_lock,flags);
		free(copy);
		return 0;
	}
	if(altmode->events.count>=PMIC_GLINK_MAX_EVENTS){
		spinlock_unlock_irqrestore(&altmode->event_lock,flags);
		free(copy);
		return pmic_altmode_queue_error(altmode, ENOSPC);
	}
	list_queue_push(&altmode->events,&copy->node);
	if (slot)
		*slot = copy;
	spinlock_unlock_irqrestore(&altmode->event_lock,flags);
	complete(&altmode->event_available);
	return 0;
}

pmic_altmode_event*pmic_altmode_dequeue(qcom_pmic_glink_altmode*altmode){
	pmic_altmode_event**slot;
	pmic_altmode_event*event;
	list*entry;
	uintn_t flags=spinlock_lock_irqsave(&altmode->event_lock);
	entry=list_queue_pop(&altmode->events);
	event=NULL;
	if(entry)event=container_of(entry,pmic_altmode_event,node);
	if(event){
		slot=pmic_altmode_event_slot(altmode,event);
		if (slot && *slot == event)
			*slot = NULL;
	}
	spinlock_unlock_irqrestore(&altmode->event_lock,flags);
	return event;
}

static int pmic_altmode_request(qcom_pmic_glink_altmode*altmode,uint32_t command,uint32_t argument){
	usbc_write_request request;
	int r;
	if((r=mutex_lock(&altmode->request_lock))!=0)return r;
	if(!pmic_altmode_online(altmode)){
		r=ENOTCONN;
		goto out;
	}
	memzero(&request,sizeof(request));
	request.header.owner=qcom_pmic_glink_cpu_to_le32(altmode->owner);
	request.header.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP);
	request.header.opcode=qcom_pmic_glink_cpu_to_le32(USBC_CMD_WRITE_REQ);
	request.command=qcom_pmic_glink_cpu_to_le32(command);
	request.argument=qcom_pmic_glink_cpu_to_le32(argument);
	completion_reinit(&altmode->request_ack);
	if((r=qcom_pmic_glink_send(altmode->client,&request,sizeof(request)))!=0)goto out;
	do{
		r=wait_for_completion_timeout(&altmode->request_ack,PMIC_GLINK_REQUEST_TIMEOUT);
	}while(r==EINTR);
	if(!r&&!pmic_altmode_online(altmode))r=ECANCELED;
out:
	mutex_unlock(&altmode->request_lock);
	return r;
}

static int pmic_altmode_display_state(const typec_mux_state *state,
				      typec_orientation orientation,
				      display_dp_event *event)
{
	typec_dp_mode dp = { 0 };
	int r = typec_dp_mode_decode(state, &dp);

	if (r && r != ENOTSUP)
		return r;
	if ((unsigned int)orientation > TYPEC_ORIENTATION_REVERSE ||
	    (dp.active && orientation == TYPEC_ORIENTATION_NONE))
		return EINVAL;
	*event = (display_dp_event){
		.orientation = orientation == TYPEC_ORIENTATION_NORMAL ?
				       DISPLAY_DP_ORIENTATION_NORMAL :
			       orientation == TYPEC_ORIENTATION_REVERSE ?
				       DISPLAY_DP_ORIENTATION_REVERSE :
				       DISPLAY_DP_ORIENTATION_NONE,
		.lanes = dp.lanes,
		.active = dp.active,
		.usb3 = dp.usb3,
		.hpd = dp.hpd,
		.irq = dp.irq,
	};
	return 0;
}

enum pmic_altmode_switch_action {
	ALTMODE_SWITCH_ORIENT,
	ALTMODE_SWITCH_ATTACH,
	ALTMODE_SWITCH_DETACH,
	ALTMODE_SWITCH_KEEP,
};

static int pmic_altmode_switch(pmic_glink_altmode_port *port,
			       typec_orientation orientation,
			       enum pmic_altmode_switch_action action)
{
	if (action == ALTMODE_SWITCH_KEEP)
		return 0;
	if (action == ALTMODE_SWITCH_ORIENT)
		return typec_switch_set(port->typec_switch, orientation);
	return typec_switch_set_port(port->typec_switch,
				     action == ALTMODE_SWITCH_ATTACH, orientation);
}

static int pmic_altmode_program_port(pmic_glink_altmode_port *port,
				     const typec_mux_state *state,
				     typec_orientation orientation,
				     enum pmic_altmode_switch_action action)
{
	typec_mux_state safe = { .mode = TYPEC_STATE_SAFE };
	int r;

	r = typec_mux_set(port->typec_mux, &safe);
	if (r)
		return r;
	r = typec_retimer_set(port->typec_retimer, &safe);
	if (r)
		return r;
	r = pmic_altmode_switch(port, orientation, action);
	if (r)
		return r;
	r = typec_mux_set(port->typec_mux, state);
	if (r)
		return r;
	return typec_retimer_set(port->typec_retimer, state);
}

static int pmic_altmode_configure(qcom_pmic_glink_altmode *altmode,
				pmic_glink_altmode_port *port,
				const typec_mux_state *state,
				typec_orientation orientation,
				uint64_t generation,
				enum pmic_altmode_switch_action action)
{
	display_dp_event next, inactive = { 0 };
	pmic_altmode_event current = { .generation = generation };
	typec_mux_state safe = { .mode = TYPEC_STATE_SAFE };
	uint64_t lease = 0;
	bool changed;
	int r;

	if (!port || !port->active || !state ||
	    (generation && !altmode))
		return EINVAL;
	if (generation && !pmic_altmode_event_current(altmode, &current))
		return ECANCELED;
	if (!port->dp_events)
		return pmic_altmode_switch(port, orientation, action);
	r = pmic_altmode_display_state(state, orientation, &next);
	if (r)
		return r;
	changed = !port->state_valid || port->orientation != orientation ||
		  port->svid != state->svid || port->mode != state->mode;
	if (!changed) {
		r = 0;
		if (action == ALTMODE_SWITCH_ATTACH || action == ALTMODE_SWITCH_DETACH)
			r = pmic_altmode_switch(port, orientation, action);
		if (!r)
			r = typec_mux_set(port->typec_mux, state);
		if (!r)
			r = typec_retimer_set(port->typec_retimer, state);
		if (!r && generation &&
		    !pmic_altmode_event_current(altmode, &current))
			r = ECANCELED;
		if (!r)
			r = display_dp_event_publish(port->dp_events, &next);
		if (r) {
			(void)display_dp_event_publish(port->dp_events,
						       &inactive);
			port->state_valid = false;
		}
		return r;
	}
	r = display_dp_event_prepare(port->dp_events, PMIC_GLINK_DRAIN_TIMEOUT,
				     &lease);
	if (r) {
		port->state_valid = false;
		return r;
	}
	if (generation && !pmic_altmode_event_current(altmode, &current)) {
		r = ECANCELED;
		goto abort;
	}
	r = pmic_altmode_program_port(port, state, orientation, action);
	if (!r && generation && !pmic_altmode_event_current(altmode, &current))
		r = ECANCELED;
	if (!r)
		r = display_dp_event_commit(port->dp_events, lease, &next);
	if (r) {
		(void)pmic_altmode_program_port(port, &safe,
						TYPEC_ORIENTATION_NONE,
						ALTMODE_SWITCH_ORIENT);
		goto abort;
	}
	port->orientation = orientation;
	port->svid = state->svid;
	port->mode = state->mode;
	port->state_valid = true;
	return 0;
abort:
	(void)display_dp_event_abort(port->dp_events, lease);
	port->state_valid = false;
	return r;
}

int pmic_altmode_configure_port(qcom_pmic_glink_altmode *altmode,
				pmic_glink_altmode_port *port,
				const typec_mux_state *state,
				typec_orientation orientation,
				uint64_t generation)
{
	return pmic_altmode_configure(altmode, port, state, orientation,
				      generation, ALTMODE_SWITCH_ORIENT);
}

int pmic_altmode_set_safe(pmic_glink_altmode_port *port)
{
	typec_mux_state state = { .mode = TYPEC_STATE_SAFE };

	if (!port || !port->active || !port->dp_events)
		return 0;
	return pmic_altmode_configure(NULL, port, &state, TYPEC_ORIENTATION_NONE, 0,
		port->orientation == TYPEC_ORIENTATION_NONE ? ALTMODE_SWITCH_KEEP :
							     ALTMODE_SWITCH_ORIENT);
}

static void pmic_altmode_retry_port(pmic_glink_altmode_port *port,
				    const pmic_altmode_event *event, int error)
{
	if (error != EPROBE_DEFER &&
	    ((error != EBUSY && error != EAGAIN && error != ETIMEDOUT &&
	     error != ECANCELED) ||
	    port->retry_count >= PMIC_GLINK_MAX_RETRIES))
		return;
	port->retry = event ? *event :
			      (pmic_altmode_event){
				      .type = PMIC_ALTMODE_EVENT_STATE
			      };
	memzero(&port->retry.node, sizeof(port->retry.node));
	if(error!=EPROBE_DEFER)port->retry_count++;
	port->retry_pending = true;
}

static bool pmic_altmode_retries_pending(qcom_pmic_glink_altmode *altmode)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(altmode->ports); i++)
		if (altmode->ports[i].retry_pending)
			return true;
	return false;
}

static void pmic_altmode_safe_ports(qcom_pmic_glink_altmode *altmode,
				    bool restart)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(altmode->ports); i++) {
		pmic_glink_altmode_port *port = &altmode->ports[i];
		int r;

		if (restart) {
			port->retry_pending = false;
			port->retry_count = 0;
		}
		if (port->retry_pending)
			continue;
		if (!restart && port->retry_count >= PMIC_GLINK_MAX_RETRIES)
			continue;
		r = pmic_altmode_set_safe(port);
		if (r) {
			dev_warn(altmode->dev,
				 "failed to drain altmode port %u: %s",
				 port->index, strerror(r));
			pmic_altmode_retry_port(port, NULL, r);
		}
	}
}

static int pmic_altmode_enable_notifications(qcom_pmic_glink_altmode*altmode){
	bool request=false;
	uint64_t generation=0;
	int r;
	uintn_t flags=spinlock_lock_irqsave(&altmode->state_lock);
	if(altmode->online&&!altmode->stopping&&!altmode->notifications_requested){
		altmode->notifications_requested=true;
		generation=altmode->generation;
		request=true;
	}
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	if(!request)return 0;
	r=pmic_altmode_request(altmode,ALTMODE_PAN_EN,0);
	if(!r){
		dev_info(altmode->dev,"PMIC GLINK altmode startup notifications enabled");
		return 0;
	}
	flags=spinlock_lock_irqsave(&altmode->state_lock);
	if(altmode->generation==generation)altmode->notifications_requested=false;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	return r;
}

static int pmic_altmode_apply(qcom_pmic_glink_altmode*altmode,const pmic_altmode_event*event){
	pmic_glink_altmode_port*port;
	typec_mux_state state={0};
	typec_displayport_data dp={0};
	typec_thunderbolt_data tbt={0};
	typec_enter_usb_data usb4={0};
	enum pmic_altmode_switch_action action;
	typec_orientation orientation;
	uint32_t cable_speed;
	int first=0,r;
	if(event->port>=ARRAY_SIZE(altmode->ports)||!(port=&altmode->ports[event->port])->active)return ENODEV;
	if(event->mux_ctrl>MUX_CTRL_STATE_TUNNELING)return ENOTSUP;
	action=event->mux_ctrl==MUX_CTRL_STATE_NO_CONN?ALTMODE_SWITCH_DETACH:ALTMODE_SWITCH_ATTACH;
	orientation=action==ALTMODE_SWITCH_DETACH?TYPEC_ORIENTATION_NONE:event->orientation;
	if(orientation!=TYPEC_ORIENTATION_NONE&&port->reported_orientation!=orientation)
		dev_info(altmode->dev,"Type-C orientation source=altmode connector=%u direction=%s",
			port->index+1U,typec_orientation_string(orientation));
	port->reported_orientation=orientation;
	if((r=pmic_altmode_get_route(altmode->dev,port))!=0)return r;
	if(!port->dp_events){
		state.mode=TYPEC_STATE_USB;
		return pmic_altmode_configure(altmode,port,&state,orientation,event->generation,action);
	}
	if(event->svid==USB_TYPEC_DP_SID){
		if(event->mux_ctrl==MUX_CTRL_STATE_NO_CONN||!event->mode_valid){
			state=(typec_mux_state){
				.svid=0,
				.mode=TYPEC_STATE_SAFE,
			};
			if (event->mux_ctrl != MUX_CTRL_STATE_NO_CONN)
				first = EPROTO;
		}else{
			dp.status=DP_STATUS_ENABLED|
				(event->hpd_state?DP_STATUS_HPD_STATE:0)|
				(event->hpd_irq?DP_STATUS_IRQ_HPD:0);
			dp.conf = DP_CONF_SET_PIN_ASSIGN(BIT(event->mode));
			state=(typec_mux_state){
				.svid=USB_TYPEC_DP_SID,
				.mode=TYPEC_DP_STATE_A+event->mode,
				.data=&dp,
			};
			typec_dp_mode decoded;

			first = typec_dp_mode_decode(&state, &decoded);
			if (!first &&
			    event->orientation == TYPEC_ORIENTATION_NONE)
				first = EPROTO;
			if (!first &&
			    ((event->mux_ctrl != MUX_CTRL_STATE_DP4LN &&
			      event->mux_ctrl != MUX_CTRL_STATE_USB3_DP) ||
			     (decoded.usb3 !=
			      (event->mux_ctrl == MUX_CTRL_STATE_USB3_DP))))
				first = EPROTO;
		}
	}else if(event->mux_ctrl==MUX_CTRL_STATE_TUNNELING){
		if(event->svid==USB_TYPEC_TBT_SID){
			if(event->usb_speed==0)cable_speed=TBT_CABLE_USB3_PASSIVE;
			else if(event->usb_speed==1)
				cable_speed=TBT_CABLE_10_AND_20GBPS;
			else{
				dev_warn(altmode->dev,"invalid TBT cable speed %u on port %u",event->usb_speed,event->port);
				cable_speed=TBT_CABLE_USB3_PASSIVE;
			}
			tbt.device_mode=TBT_MODE|TBT_SET_ADAPTER(TBT_ADAPTER_TBT3);
			tbt.cable_mode=TBT_MODE|TBT_SET_CABLE_SPEED(cable_speed);
			tbt.enter_vdo=TBT_MODE|TBT_ENTER_MODE_CABLE_SPEED(cable_speed);
			if(event->cable_type){
				tbt.cable_mode|=TBT_CABLE_ACTIVE_PASSIVE|
					TBT_SET_CABLE_ROUNDED(event->rounded_cable);
				tbt.enter_vdo|=TBT_CABLE_ACTIVE_PASSIVE|
					TBT_SET_CABLE_ROUNDED(event->rounded_cable);
			}
			state=(typec_mux_state){
				.svid=USB_TYPEC_TBT_SID,
				.mode=TYPEC_TBT_MODE,
				.data=&tbt,
			};
		}else{
			if(event->usb_speed==0)cable_speed=EUDO_CABLE_SPEED_USB4_GEN2;
			else if(event->usb_speed==1)
				cable_speed=EUDO_CABLE_SPEED_USB4_GEN3;
			else{
				dev_warn(altmode->dev,"invalid USB4 cable speed %u on port %u",event->usb_speed,event->port);
				cable_speed=EUDO_CABLE_SPEED_USB4_GEN2;
			}
			usb4.eudo=EUDO_SET_USB_MODE(EUDO_USB_MODE_USB4)|
				EUDO_SET_CABLE_SPEED(cable_speed)|
				EUDO_SET_CABLE_TYPE(event->cable_type);
			state=(typec_mux_state){
				.svid=0,
				.mode=TYPEC_MODE_USB4,
				.data=&usb4,
			};
		}
	}else if(event->mux_ctrl==MUX_CTRL_STATE_USB3_ONLY){
		state=(typec_mux_state){
			.svid=0,
			.mode=TYPEC_STATE_USB,
		};
	}else{
		state=(typec_mux_state){
			.svid=0,
			.mode=TYPEC_STATE_SAFE,
		};
		if(event->mux_ctrl!=MUX_CTRL_STATE_NO_CONN&&!first)first=ENOTSUP;
	}
	if (first) {
		r = pmic_altmode_set_safe(port);
		return r ?: first;
	}
	return pmic_altmode_configure(
		altmode, port, &state, orientation, event->generation, action);
}

int pmic_altmode_worker(void*argument){
	qcom_pmic_glink_altmode*altmode=argument;
	for(;;){
		pmic_altmode_event*event;
		bool retry_due = false;
		int r;
		do{
			if (pmic_altmode_retries_pending(altmode))
				r = wait_for_completion_handoff_timeout(
					&altmode->event_available,
					PMIC_GLINK_RETRY_DELAY);
			else
				r = wait_for_completion_handoff(
					&altmode->event_available);
		}while(r==EINTR);
		if (r == ETIMEDOUT) {
			retry_due = true;
			r = 0;
		}
		if(r&&r!=ENOTSUP)break;
		if (__atomic_exchange_n(&altmode->resync, false,
					__ATOMIC_ACQ_REL)) {
			pmic_altmode_safe_ports(altmode, true);
		}
		while((event=pmic_altmode_dequeue(altmode))){
			if(__atomic_load_n(&altmode->stopping,__ATOMIC_ACQUIRE)){
				free(event);
				continue;
			}
			if(event->type==PMIC_ALTMODE_EVENT_STATE){
				if(event->online&&pmic_altmode_online(altmode)){
					pmic_altmode_safe_ports(altmode, true);
					r=pmic_altmode_enable_notifications(altmode);
					if(r)dev_warn(altmode->dev,"failed to enable altmode notifications: %s",strerror(r));
				}else if(!event->online&&!pmic_altmode_online(altmode)){
					pmic_altmode_safe_ports(altmode, true);
				}
			}else if(pmic_altmode_event_current(altmode,event)){
				pmic_glink_altmode_port *port =
					&altmode->ports[event->port];

				port->retry_pending = false;
				port->retry_count = 0;
				r=pmic_altmode_apply(altmode,event);
				pmic_altmode_retry_port(port, event, r);
				if(r&&r!=ENOTSUP&&r!=EPROBE_DEFER)
					dev_warn(altmode->dev,"failed to apply altmode state on port %u: %s",event->port,strerror(r));
				r=pmic_altmode_request(altmode,ALTMODE_PAN_ACK,event->port);
				if(r)dev_warn(altmode->dev,"failed to acknowledge altmode port %u: %s",event->port,strerror(r));
			}
			free(event);
		}
		if(__atomic_load_n(&altmode->stopping,__ATOMIC_ACQUIRE))break;
		if (retry_due) {
			for (unsigned int i = 0; i < ARRAY_SIZE(altmode->ports);
			     i++) {
				pmic_glink_altmode_port *port =
					&altmode->ports[i];
				pmic_altmode_event retry = port->retry;

				if (!port->retry_pending)
					continue;
				port->retry_pending = false;
				if (retry.type == PMIC_ALTMODE_EVENT_STATE)
					r = pmic_altmode_set_safe(port);
				else if (pmic_altmode_event_current(altmode,
								    &retry))
					r = pmic_altmode_apply(altmode, &retry);
				else
					continue;
				pmic_altmode_retry_port(port, &retry, r);
				if (r && r != EPROBE_DEFER)
					dev_warn(
						altmode->dev,
						"altmode port %u retry failed: %s",
						port->index, strerror(r));
			}
		}
		if (__atomic_load_n(&altmode->resync, __ATOMIC_ACQUIRE)) {
			complete(&altmode->event_available);
			continue;
		}
		if(!pmic_altmode_online(altmode)){
			pmic_altmode_safe_ports(altmode, false);
		}else if((r=pmic_altmode_enable_notifications(altmode))!=0)
			dev_warn(altmode->dev,"failed to enable altmode notifications: %s",strerror(r));
	}
	return 0;
}

typec_orientation pmic_altmode_orientation(uint8_t orientation){
	if(orientation==0)return TYPEC_ORIENTATION_NORMAL;
	if(orientation==1)return TYPEC_ORIENTATION_REVERSE;
	return TYPEC_ORIENTATION_NONE;
}

void pmic_altmode_sc8180x_notify(qcom_pmic_glink_altmode*altmode,const void*data,size_t length){
	const usbc_sc8180x_notify*message=data;
	pmic_altmode_event event={.type=PMIC_ALTMODE_EVENT_NOTIFY};
	uint32_t notification;
	uint8_t mux;
	int r;
	if(length!=sizeof(*message)){
		dev_warn(altmode->dev,"invalid SC8180X altmode message length %zu",length);
		return;
	}
	notification=qcom_pmic_glink_le32_to_cpu(message->notification);
	event.port=(notification&SC8180X_PORT_MASK);
	event.orientation=pmic_altmode_orientation((uint8_t)((notification&SC8180X_ORIENTATION_MASK)>>8));
	mux=(uint8_t)((notification&SC8180X_MUX_MASK)>>16);
	event.svid=mux==2?USB_TYPEC_DP_SID:0;
	event.mux_ctrl=event.svid?MUX_CTRL_STATE_DP4LN:(mux==1?MUX_CTRL_STATE_USB3_ONLY:MUX_CTRL_STATE_NO_CONN);
	event.mode=(uint8_t)((notification&SC8180X_MODE_MASK)>>24);
	event.mode_valid=event.mode<=TYPEC_DP_STATE_F-TYPEC_DP_STATE_A;
	if (event.svid && event.mode_valid &&
	    (event.mode == 3 || event.mode == 5))
		event.mux_ctrl = MUX_CTRL_STATE_USB3_DP;
	event.hpd_state=(notification&SC8180X_HPD_STATE_MASK)!=0;
	event.hpd_irq=(notification&SC8180X_HPD_IRQ_MASK)!=0;
	if(event.port>=ARRAY_SIZE(altmode->ports)||!altmode->ports[event.port].active){
		dev_warn(altmode->dev,"altmode notification for undefined port %u",event.port);
		return;
	}
	if(!pmic_altmode_stamp_event(altmode,&event))return;
	if((r=pmic_altmode_queue(altmode,&event))!=0&&r!=ECANCELED)
		dev_warn(altmode->dev,"failed to queue altmode notification: %s",strerror(r));
}

void pmic_altmode_sc8280xp_notify(qcom_pmic_glink_altmode*altmode,uint16_t svid,const void*data,size_t length){
	const usbc_notify*message=data;
	pmic_altmode_event event={.type=PMIC_ALTMODE_EVENT_NOTIFY};
	uint8_t dp;
	int r;
	if(length!=sizeof(*message)){
		dev_warn(altmode->dev,"invalid altmode message length %zu",length);
		return;
	}
	event.port=message->port;
	if(event.port>=ARRAY_SIZE(altmode->ports)||!altmode->ports[event.port].active){
		dev_warn(altmode->dev,"altmode notification for undefined port %u",event.port);
		return;
	}
	event.orientation=pmic_altmode_orientation(message->orientation);
	event.svid=svid;
	event.mux_ctrl=message->mux_ctrl;
	event.mode_valid=true;
	if(svid==USB_TYPEC_DP_SID){
		dp=message->extended[0];
		event.mode=dp&SC8280XP_DPAM_MASK;
		event.mode_valid=event.mode>=1&&event.mode<=6;
		if(event.mode_valid)event.mode--;
		event.hpd_state=(dp&SC8280XP_HPD_STATE_MASK)!=0;
		event.hpd_irq=(dp&SC8280XP_HPD_IRQ_MASK)!=0;
	}else if(event.mux_ctrl==MUX_CTRL_STATE_TUNNELING){
		event.usb_speed=message->extended[0]&SC8280XP_USB_SPEED_MASK;
		event.cable_type=(message->extended[0]&SC8280XP_CABLE_TYPE_MASK)>>SC8280XP_CABLE_TYPE_SHIFT;
		event.rounded_cable=(message->extended[0]&SC8280XP_ROUNDED_CABLE_MASK)!=0;
		event.power_limited=(message->extended[0]&SC8280XP_POWER_LIMITED_MASK)!=0;
	}
	if(!pmic_altmode_stamp_event(altmode,&event))return;
	if((r=pmic_altmode_queue(altmode,&event))!=0&&r!=ECANCELED)
		dev_warn(altmode->dev,"failed to queue altmode notification: %s",strerror(r));
}
