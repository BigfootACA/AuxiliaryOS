/* SPDX-License-Identifier: GPL-2.0-only */
/* PMIC GLINK UCSI connector discovery and lifecycle. */

#define TAG "qcom-pmic-glink-ucsi"
#include"pmic-glink-ucsi.h"

static bool pmic_ucsi_has_role_switch(of_node*connector){
	of_node nodes[16];
	of_node endpoint;
	of_node previous;
	of_node remote;
	unsigned head=0;
	unsigned count=0;
	fdt tree;
	if(!connector||(tree=of_node_get_fdt(connector))==NULL)return false;
	nodes[count++]=*connector;
	while(head<count){
		of_node current=nodes[head++];
		bool have_previous=false;
		if(fdt_getprop(tree,current.node,"usb-role-switch",NULL))return true;
		while(of_graph_get_next_endpoint(&current,have_previous?&previous:NULL,&endpoint)==0){
			previous=endpoint;
			have_previous=true;
			if(of_graph_get_remote_port_parent(&endpoint,&remote)!=0||pmic_ucsi_node_seen(nodes,count,&remote))continue;
			if(count<ARRAY_SIZE(nodes))nodes[count++]=remote;
		}
	}
	return false;
}

static gpio_desc*pmic_ucsi_try_orientation_gpio(
	device*dev,of_node*node,const char*id,unsigned index
){
	errno=0;
	return gpiod_get_index_optional_from_node(dev,node,id,index,0);
}

/*
 * Index rule: a property on a per-connector node (the connector itself or its
 * USB wrapper) holds one entry at index 0; a shared array on a common node
 * (pmic-glink, qcom,ucsi-glink) is indexed by the connector reg (port->index).
 */
int pmic_ucsi_get_orientation_gpio(qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port){
	of_node usb,ucsi_node;
	fdt tree=of_node_get_fdt(&port->node);
	int parent=tree?fdt_parent_offset(tree,port->node.node):-1;
	int r;
	port->orientation_gpio=pmic_ucsi_try_orientation_gpio(ucsi->dev,&ucsi->dev->of,"orientation",port->index);
	if(!port->orientation_gpio&&errno==ENODEV)
		port->orientation_gpio=pmic_ucsi_try_orientation_gpio(ucsi->dev,&port->node,"orientation",0);
	if(!port->orientation_gpio&&errno==ENODEV&&tree&&parent>=0&&parent!=ucsi->dev->of.node&&
	   !fdt_node_check_compatible(tree,parent,"qcom,ucsi-glink")){
		ucsi_node=(of_node){.fdt=port->node.fdt,.node=parent};
		port->orientation_gpio=pmic_ucsi_try_orientation_gpio(ucsi->dev,&ucsi_node,"orientation",port->index);
		if(!port->orientation_gpio&&errno==ENODEV)
			port->orientation_gpio=pmic_ucsi_try_orientation_gpio(ucsi->dev,&ucsi_node,NULL,port->index);
	}
	if(!port->orientation_gpio&&errno==ENODEV&&pmic_glink_legacy_usb(&port->node,&usb)&&
	   of_is_compatible(&usb,"qcom,dwc-usb3-msm"))
		port->orientation_gpio=pmic_ucsi_try_orientation_gpio(ucsi->dev,&usb,NULL,0);
	if(!port->orientation_gpio){
		r=errno;
		if(r&&r!=ENODEV)return r;
		errno=0;
		return 0;
	}
	r=gpiod_request(port->orientation_gpio,"pmic-glink-ucsi-orientation");
	if(!r)r=gpiod_direction_input(port->orientation_gpio);
	if(r){
		gpiod_put(port->orientation_gpio);
		port->orientation_gpio=NULL;
	}
	return r;
}

int pmic_ucsi_get_role_switch(pmic_glink_ucsi_port*port){
	bool required=pmic_ucsi_has_role_switch(&port->node);
	int r;
	errno=0;
	port->role_switch=usb_role_switch_get(&port->consumer);
	if(port->role_switch)return 0;
	r=errno;
	if(required)return r?:EPROBE_DEFER;
	if(r&&r!=EPROBE_DEFER)return r;
	errno=0;
	return 0;
}

int pmic_ucsi_parse_ports(qcom_pmic_glink_ucsi*ucsi){
	of_node nodes[PMIC_GLINK_MAX_PORTS]={0};
	fdt tree=device_get_fdt(ucsi->dev);
	int r=pmic_glink_parse_ports(ucsi->dev,nodes);
	if(r)return r;
	for(unsigned index=0;index<ARRAY_SIZE(nodes);index++){
		pmic_glink_ucsi_port*port=&ucsi->ports[index];
		if(!nodes[index].fdt)continue;
		port->node=nodes[index];
		port->index=index;
		port->role=USB_ROLE_NONE;
		port->orientation=TYPEC_ORIENTATION_NONE;
		port->consumer.of=port->node;
		/* Downstream DWC3 retains its extcon or fixed role policy. */
		port->use_role_switch=fdt_parent_offset(tree,port->node.node)==ucsi->dev->of.node;
		ucsi->legacy_poll|=!port->use_role_switch;
		port->active=true;
		port->prime_orientation=true;
	}
	return 0;
}

static unsigned pmic_ucsi_port_count(const qcom_pmic_glink_ucsi*ucsi){
	unsigned count=0;
	for(unsigned i=0;i<ARRAY_SIZE(ucsi->ports);i++)if(ucsi->ports[i].active)count++;
	return count;
}

qcom_pmic_glink_ucsi*qcom_pmic_glink_ucsi_register(qcom_pmic_glink*glink,device*dev){
	qcom_pmic_glink_ucsi*ucsi;
	unsigned port_count;
	int r;
	if(unlikely(!glink||!dev))return PSETERR(EINVAL);
	if(!(ucsi=zalloc(sizeof(*ucsi))))return NULL;
	ucsi->dev=dev;
	ucsi->glink=glink;
	completion_init(&ucsi->read_ack,"pmic-glink-ucsi-read");
	completion_init(&ucsi->write_ack,"pmic-glink-ucsi-write");
	completion_init(&ucsi->event,"pmic-glink-ucsi-event");
	spinlock_init(&ucsi->state_lock);
	if((r=pmic_ucsi_parse_ports(ucsi))!=0)goto fail;
	ucsi->worker=task_create_kernel_ex("pmic-glink-ucsi",pmic_ucsi_worker,ucsi,TASK_PRIORITY_DEFAULT,false);
	if(!ucsi->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	ucsi->client=qcom_pmic_glink_client_register(
		glink,
		PMIC_GLINK_OWNER_USBC,
		pmic_ucsi_receive,
		pmic_ucsi_state_change,
		ucsi
	);
	if(!ucsi->client){
		r=errno?:ENOMEM;
		goto fail_worker;
	}
	if((r=task_start(ucsi->worker))!=0)goto fail_client;
	port_count=pmic_ucsi_port_count(ucsi);
	dev_info(dev,"PMIC GLINK UCSI registered with %u connector%s",port_count,port_count==1U?"":"s");
	return ucsi;
fail_client:
	(void)qcom_pmic_glink_client_unregister(ucsi->client);
	ucsi->client=NULL;
fail_worker:
	task_free(ucsi->worker);
	ucsi->worker=NULL;
fail:
	pmic_ucsi_put_ports(ucsi);
	free(ucsi);
	SETERR(r);
	return NULL;
}

int qcom_pmic_glink_ucsi_unregister(qcom_pmic_glink_ucsi*ucsi){
	uintn_t flags;
	int r;
	if(unlikely(!ucsi))return EINVAL;
	flags=spinlock_lock_irqsave(&ucsi->state_lock);
	ucsi->stopping=true;
	ucsi->online=false;
	ucsi->generation++;
	spinlock_unlock_irqrestore(&ucsi->state_lock,flags);
	complete_all(&ucsi->read_ack);
	complete_all(&ucsi->write_ack);
	complete_all(&ucsi->event);
	if(ucsi->worker){
		do{
			r=task_join(ucsi->worker,NULL);
		}while(r==EINTR);
		if(r)return r;
		ucsi->worker=NULL;
	}
	if(ucsi->client){
		if((r=qcom_pmic_glink_client_unregister(ucsi->client))!=0)return r;
		ucsi->client=NULL;
	}
	pmic_ucsi_disconnect_all(ucsi);
	pmic_ucsi_put_ports(ucsi);
	free(ucsi);
	return 0;
}
