/* SPDX-License-Identifier: GPL-2.0-only */
/* PMIC GLINK altmode message dispatch and port lifecycle. */

#define TAG "qcom-pmic-glink-altmode"
#include"pmic-glink-altmode.h"

static void pmic_altmode_receive(const void*data,size_t length,void*private){
	qcom_pmic_glink_altmode*altmode=private;
	const qcom_pmic_glink_header*header=data;
	uint32_t value;
	uint16_t opcode,svid;
	if(!altmode||length<sizeof(*header))return;
	value=qcom_pmic_glink_le32_to_cpu(header->opcode);
	opcode=(uint16_t)(value&0xffU);
	svid=(uint16_t)(value>>16);
	switch(opcode){
		case USBC_CMD_WRITE_REQ:
			complete(&altmode->request_ack);
			break;
		case USBC_NOTIFY_IND:
			pmic_altmode_sc8280xp_notify(altmode,svid,data,length);
			break;
		case USBC_SC8180X_NOTIFY_IND:
			pmic_altmode_sc8180x_notify(altmode,data,length);
			break;
		default:
			break;
	}
}

static void pmic_altmode_state(bool online,void*private){
	qcom_pmic_glink_altmode*altmode=private;
	pmic_altmode_event event={
		.type=PMIC_ALTMODE_EVENT_STATE,
		.online=online,
	};
	uintn_t flags;
	int r;
	if(!altmode)return;
	flags=spinlock_lock_irqsave(&altmode->state_lock);
	if(altmode->stopping){
		spinlock_unlock_irqrestore(&altmode->state_lock,flags);
		return;
	}
	altmode->online=online;
	altmode->notifications_requested=false;
	altmode->generation++;
	event.generation=altmode->generation;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	if(!online)complete_all(&altmode->request_ack);
	r=pmic_altmode_queue(altmode,&event);
	if(r&&r!=ECANCELED){
		dev_warn(altmode->dev,"failed to queue PMIC GLINK state: %s",strerror(r));
		complete(&altmode->event_available);
	}
}

static void pmic_altmode_put_ports(qcom_pmic_glink_altmode*altmode){
	for(unsigned i=0;i<ARRAY_SIZE(altmode->ports);i++){
		pmic_glink_altmode_port*port=&altmode->ports[i];
		if (port->dp_events)
			display_dp_event_source_unregister(port->dp_events);
		port->dp_events = NULL;
		if(port->typec_retimer)typec_retimer_put(port->typec_retimer);
		if(port->typec_mux)typec_mux_put(port->typec_mux);
		if(port->typec_switch)typec_switch_put(port->typec_switch);
		port->typec_retimer=NULL;
		port->typec_mux=NULL;
		port->typec_switch=NULL;
		port->active=false;
	}
}

static int pmic_altmode_parse_ports(qcom_pmic_glink_altmode*altmode){
	fdt tree=of_node_get_fdt(&altmode->dev->of);
	int child,r;
	if(!tree)return ENODEV;
	fdt_for_each_subnode(child,tree,altmode->dev->of.node){
		pmic_glink_altmode_port*port;
		of_node node={
			.fdt=altmode->dev->of.fdt,
			.node=child,
		};
		uint32_t index;
		if(!fdt_is_enabled(tree,child)||!of_is_compatible(&node,"usb-c-connector"))continue;
		if((r=of_read_u32(&node,"reg",&index))!=0)return EINVAL;
		if(index>=ARRAY_SIZE(altmode->ports)){
			dev_warn(altmode->dev,"ignoring invalid PMIC GLINK port %u",index);
			continue;
		}
		port=&altmode->ports[index];
		if(port->active)return EEXIST;
		port->node=node;
		port->index=index;
		errno=0;
		port->typec_switch=typec_switch_get_node(&port->node);
		if(!port->typec_switch&&errno)return errno;
		errno=0;
		port->typec_mux=typec_mux_get_node(&port->node);
		if(!port->typec_mux&&errno)return errno;
		errno=0;
		port->typec_retimer=typec_retimer_get_node(&port->node);
		if(!port->typec_retimer&&errno)return errno;
		port->dp_events = display_dp_event_source_register(&port->node);
		if (!port->dp_events)
			return errno ?: ENOMEM;
		port->active=true;
	}
	return 0;
}

qcom_pmic_glink_altmode*qcom_pmic_glink_altmode_register(qcom_pmic_glink*glink,device*dev){
	qcom_pmic_glink_altmode*altmode;
	pmic_altmode_event*event;
	int r;
	if(unlikely(!glink||!dev))return PSETERR(EINVAL);
	if(!(altmode=zalloc(sizeof(*altmode))))return NULL;
	altmode->dev=dev;
	altmode->glink=glink;
	altmode->owner=of_is_compatible(&dev->of,"qcom,sc8180x-pmic-glink")?PMIC_GLINK_OWNER_USBC:PMIC_GLINK_OWNER_USBC_PAN;
	spinlock_init(&altmode->state_lock);
	spinlock_init(&altmode->event_lock);
	mutex_init(&altmode->request_lock,"pmic-glink-altmode-request");
	completion_init(&altmode->event_available,"pmic-glink-altmode-event");
	completion_init(&altmode->request_ack,"pmic-glink-altmode-ack");
	altmode->events=list_queue_initiator;
	if((r=pmic_altmode_parse_ports(altmode))!=0)goto fail;
	altmode->worker=task_create_kernel_ex("pmic-glink-altmode",pmic_altmode_worker,altmode,TASK_PRIORITY_DEFAULT,false);
	if(!altmode->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	altmode->client=qcom_pmic_glink_client_register(
		glink,altmode->owner,pmic_altmode_receive,pmic_altmode_state,altmode
	);
	if(!altmode->client){
		r=errno?:ENOMEM;
		goto fail_worker;
	}
	if((r=task_start(altmode->worker))!=0)goto fail_client;
	dev_info(
		dev,
		"PMIC GLINK altmode registered with %u ports",
		(unsigned)(altmode->ports[0].active+altmode->ports[1].active+altmode->ports[2].active)
	);
	return altmode;
fail_client:
	(void)qcom_pmic_glink_client_unregister(altmode->client);
	altmode->client=NULL;
fail_worker:
	task_free(altmode->worker);
	altmode->worker=NULL;
fail:
	while((event=pmic_altmode_dequeue(altmode)))free(event);
	pmic_altmode_put_ports(altmode);
	free(altmode);
	SETERR(r);
	return NULL;
}

int qcom_pmic_glink_altmode_unregister(qcom_pmic_glink_altmode*altmode){
	pmic_altmode_event*event;
	uintn_t flags;
	int r;
	if(unlikely(!altmode))return EINVAL;
	flags=spinlock_lock_irqsave(&altmode->state_lock);
	__atomic_store_n(&altmode->stopping,true,__ATOMIC_RELEASE);
	altmode->online=false;
	spinlock_unlock_irqrestore(&altmode->state_lock,flags);
	complete_all(&altmode->request_ack);
	complete_all(&altmode->event_available);
	if(altmode->worker){
		do{
			r=task_join(altmode->worker,NULL);
		}while(r==EINTR);
		if(r)return r;
		altmode->worker=NULL;
	}
	if(altmode->client){
		if((r=qcom_pmic_glink_client_unregister(altmode->client))!=0)return r;
		altmode->client=NULL;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(altmode->ports); i++) {
		r = pmic_altmode_set_safe(&altmode->ports[i]);
		if (r == ECANCELED)
			r = pmic_altmode_set_safe(&altmode->ports[i]);
		if (r)
			return r;
	}
	while((event=pmic_altmode_dequeue(altmode)))free(event);
	pmic_altmode_put_ports(altmode);
	free(altmode);
	return 0;
}
