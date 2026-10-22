/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "tcpm-port"
#include"tcpm.h"

int tcpm_validate_pdos(const uint32_t*pdos,unsigned count,bool source){
	(void)source;
	if(!pdos||!count||count>PDO_MAX_OBJECTS)return EINVAL;
	if(pdo_type(pdos[0])!=PDO_TYPE_FIXED||pdo_fixed_voltage(pdos[0])!=5000U)
		return EINVAL;
	for(unsigned i=0;i<count;i++){
		uint32_t pdo=pdos[i];
		unsigned min,max;
		if(i&&pdo_type(pdo)<pdo_type(pdos[i-1U]))return EINVAL;
		switch(pdo_type(pdo)){
			case PDO_TYPE_FIXED:
				min=max=pdo_fixed_voltage(pdo);
				if(!pdo_fixed_current(pdo))return EINVAL;
				if(i&&pdo_type(pdos[i-1U])==PDO_TYPE_FIXED&&min<=pdo_fixed_voltage(pdos[i-1U]))return EINVAL;
				break;
			case PDO_TYPE_VAR:
				min=pdo_min_voltage(pdo);
				max=pdo_max_voltage(pdo);
				if(!pdo_max_current(pdo))return EINVAL;
				if(
					i&&pdo_type(pdos[i-1U])==PDO_TYPE_VAR&&
					(min<pdo_min_voltage(pdos[i-1U])||
					(min==pdo_min_voltage(pdos[i-1U])&&max==pdo_max_voltage(pdos[i-1U])))
				)return EINVAL;
				break;
			case PDO_TYPE_BATT:
				min=pdo_min_voltage(pdo);
				max=pdo_max_voltage(pdo);
				if(!pdo_max_power(pdo))return EINVAL;
				if(
					i&&pdo_type(pdos[i-1U])==PDO_TYPE_BATT&&
					(min<pdo_min_voltage(pdos[i-1U])||
					(min==pdo_min_voltage(pdos[i-1U])&&max==pdo_max_voltage(pdos[i-1U])))
				)return EINVAL;
				break;
			case PDO_TYPE_APDO:
				if(pdo_apdo_type(pdo)!=APDO_TYPE_PPS)return ENOTSUP;
				min=pdo_pps_apdo_min_voltage(pdo);
				max=pdo_pps_apdo_max_voltage(pdo);
				if(!pdo_pps_apdo_max_current(pdo))return EINVAL;
				if(
					i&&pdo_type(pdos[i-1U])==PDO_TYPE_APDO&&
					(max<pdo_pps_apdo_max_voltage(pdos[i-1U])||
					(min==pdo_pps_apdo_min_voltage(pdos[i-1U])&&
					max==pdo_pps_apdo_max_voltage(pdos[i-1U])&&
					pdo_pps_apdo_max_current(pdo)==pdo_pps_apdo_max_current(pdos[i-1U])))
				)return EINVAL;
				break;
			default:return EINVAL;
		}
		if(!min||min>max)return EINVAL;
	}
	return 0;
}

static int tcpm_read_pdos(const of_node*node,const char*name,uint32_t*pdos,unsigned*count){
	int n=of_count_u32((of_node*)node,name),r;
	if(n<=0||n>(int)PDO_MAX_OBJECTS)return n<0?ENOENT:EINVAL;
	for(int i=0;i<n;i++){
		r=of_read_u32_index((of_node*)node,name,i,&pdos[i]);
		if(r)return r;
	}
	*count=(unsigned)n;
	return 0;
}

static int tcpm_parse_config(tcpm_port*port,const of_node*node,bool defaults){
	char*power=NULL,*data=NULL,*try_role=NULL;
	uint32_t microwatts;
	int r=0;
	port->max_rev=PD_REV30;
	port->pd_supported=!port->tcpc->no_pd&&
		!tcpm_prop_present(node,"pd-disable");
	port->pd_revision[0]=3U;
	port->pd_revision[1]=0U;
	port->pd_revision[2]=1U;
	port->pd_revision[3]=0U;
	port->port_type=TYPEC_PORT_DRP;
	port->data_policy=TCPM_DATA_DUAL;
	port->try_role=TYPEC_SINK;
	port->try_role_valid=defaults;
	if(defaults){
		uint32_t flags=PDO_FIXED_DUAL_ROLE|PDO_FIXED_DATA_SWAP|
			PDO_FIXED_USB_COMM;
		port->src_pdo[0]=PDO_FIXED(5000,400,flags);
		port->snk_pdo[0]=PDO_FIXED(5000,400,flags);
		port->nr_src_pdo=port->nr_snk_pdo=1;
		port->operating_snk_mw=2500;
	}else{
		power=of_read_string((of_node*)node,"power-role",NULL);
		data=of_read_string((of_node*)node,"data-role",NULL);
		try_role=of_read_string((of_node*)node,"try-power-role",NULL);
		if(!power||!strcmp(power,"dual"))port->port_type=TYPEC_PORT_DRP;
		else if(!strcmp(power,"source"))port->port_type=TYPEC_PORT_SRC;
		else if(!strcmp(power,"sink"))port->port_type=TYPEC_PORT_SNK;
		else r=EINVAL;
		if(!r&&(!data||!strcmp(data,"dual")))port->data_policy=TCPM_DATA_DUAL;
		else if(!r&&!strcmp(data,"host"))port->data_policy=TCPM_DATA_HOST;
		else if(!r&&!strcmp(data,"device"))port->data_policy=TCPM_DATA_DEVICE;
		else if(!r)r=EINVAL;
		if(!r&&try_role&&strcmp(try_role,"sink")&&strcmp(try_role,"source")&&strcmp(try_role,"dual"))r=EINVAL;
		else if(!r&&try_role&&!strcmp(try_role,"source")){
			port->try_role=TYPEC_SOURCE;
			port->try_role_valid=true;
		}else if(!r&&try_role&&!strcmp(try_role,"sink")){
			port->try_role=TYPEC_SINK;
			port->try_role_valid=true;
		}
		if(!r&&port->pd_supported&&port->port_type!=TYPEC_PORT_SNK)
			r=tcpm_read_pdos(node,"source-pdos",port->src_pdo,&port->nr_src_pdo);
		if(!r&&port->pd_supported&&port->port_type!=TYPEC_PORT_SRC)
			r=tcpm_read_pdos(node,"sink-pdos",port->snk_pdo,&port->nr_snk_pdo);
		if(!r&&port->pd_supported&&port->port_type!=TYPEC_PORT_SRC){
			// required, as in Linux; the read fails with a negative FDT code, not an errno
			if(of_read_u32((of_node*)node,"op-sink-microwatt",&microwatts))r=EINVAL;
			else port->operating_snk_mw=microwatts/1000U;
		}
	}
	free(power);
	free(data);
	free(try_role);
	if(r)return r;
	if(port->nr_src_pdo){
		r=tcpm_validate_pdos(port->src_pdo,port->nr_src_pdo,true);
		if(r)return r;
	}
	if(port->nr_snk_pdo){
		r=tcpm_validate_pdos(port->snk_pdo,port->nr_snk_pdo,false);
		if(r)return r;
	}
	int revision_count=of_count_u8((of_node*)node,"pd-revision");
	if(revision_count>0){
		if(revision_count!=4)return EINVAL;
		for(unsigned i=0;i<ARRAY_SIZE(port->pd_revision);i++){
			r=of_read_u8_index((of_node*)node,"pd-revision",(int)i,&port->pd_revision[i]);
			if(r)return EINVAL;
		}
		if(port->pd_revision[0]<2U||port->pd_revision[0]>3U)return ENOTSUP;
		port->max_rev=port->pd_revision[0]>=3U?PD_REV30:PD_REV20;
	}
	port->source_rp=port->nr_src_pdo?tcpm_rp_from_pdo(port->src_pdo[0]):
		TYPEC_CC_RP_DEF;
	return 0;
}

static int tcpm_role_set(usb_role_switch*sw,usb_role role){
	tcpm_port*port=usb_role_switch_get_drvdata(sw);
	if(!port||role>USB_ROLE_DEVICE)return EINVAL;
	if(role==USB_ROLE_NONE){
		spinlock_lock(&port->event_lock);
		port->request_none=true;
		port->events|=TCPM_EVENT_REQUEST;
		spinlock_unlock(&port->event_lock);
		(void)wait_queue_wake_all(&port->wait);
		return 0;
	}
	return tcpm_request_data_role(port,role==USB_ROLE_HOST?TYPEC_HOST:TYPEC_DEVICE);
}

static usb_role tcpm_role_get(usb_role_switch*sw){
	tcpm_port*port=usb_role_switch_get_drvdata(sw);
	return port?(usb_role)__atomic_load_n(&port->reported_role,__ATOMIC_ACQUIRE):USB_ROLE_NONE;
}

static int tcpm_orientation_get(usb_role_switch*sw){
	tcpm_port*port=usb_role_switch_get_drvdata(sw);
	typec_orientation orientation=port?(typec_orientation)__atomic_load_n(&port->orientation,__ATOMIC_ACQUIRE):TYPEC_ORIENTATION_NONE;
	return orientation==TYPEC_ORIENTATION_NONE?-1:
		(orientation==TYPEC_ORIENTATION_REVERSE?1:0);
}

static void tcpm_release_connections(tcpm_port*port){
	if(port->dwc3_role)usb_role_switch_put(port->dwc3_role);
	typec_retimer_put(port->retimer);
	typec_mux_put(port->mux);
	typec_switch_put(port->orientation_switch);
	port->dwc3_role=NULL;
	port->retimer=NULL;
	port->mux=NULL;
	port->orientation_switch=NULL;
}

static int tcpm_init_connections(tcpm_port*port){
	errno=0;
	port->orientation_switch=typec_switch_get_node(&port->connector);
	if(!port->orientation_switch&&errno)return errno;
	errno=0;
	port->mux=typec_mux_get_node(&port->connector);
	if(!port->mux&&errno)return errno;
	errno=0;
	port->retimer=typec_retimer_get_node(&port->connector);
	if(!port->retimer&&errno)return errno;
	return 0;
}

tcpm_port*tcpm_register_port(device*dev,tcpc_dev*tcpc){
	tcpm_port*port;
	usb_role_switch_desc role_desc;
	fdt tree;
	int connector=-1,r;
	if(
		!dev||!tcpc||!tcpc->init||!tcpc->get_vbus||!tcpc->set_cc||
		!tcpc->get_cc||!tcpc->set_polarity||!tcpc->set_vconn||
		!tcpc->set_vbus||!tcpc->set_pd_rx||!tcpc->set_roles||!tcpc->pd_transmit
	)return PSETERR(EINVAL);
	if(!(tree=of_node_get_fdt(&dev->of)))return PSETERR(ENODEV);
	if(!(port=zalloc(sizeof(*port))))return PSETERR(ENOMEM);
	port->dev=dev;
	port->tcpc=tcpc;
	port->wait=(wait_queue)wait_queue_initiator("tcpm");
	port->event_lock=(spinlock)spinlock_initiator;
	mutex_init(&port->lock,"tcpm-port");
	port->requested_data=port->requested_power=port->requested_vconn=-1;
	if(tcpc->connector){
		port->connector=*tcpc->connector;
		port->connector_child=tcpc->connector->node!=dev->of.node;
	}else{
		connector=fdt_subnode_offset(tree,dev->of.node,"connector");
		if(connector>=0)port->connector=(of_node){
			.fdt=dev->of.fdt,
			.node=connector,
		};
		else port->connector=dev->of;
		port->connector_child=connector>=0;
	}
	if((r=tcpm_parse_config(port,&port->connector,!port->connector_child))!=0)goto fail;
	if(!tcpc->set_supply)for(unsigned i=0;i<port->nr_src_pdo;i++)
		if(pdo_type(port->src_pdo[i])!=PDO_TYPE_FIXED||pdo_fixed_voltage(port->src_pdo[i])!=5000U){
			r=ENOTSUP;
			goto fail;
		}
	port->connector_dev=(device){
		.id="tcpm-connector",
		.parent=dev,
		.of=port->connector,
		.status=DEVICE_STARTED,
	};
	if((r=tcpm_init_connections(port))!=0)goto fail;
	if((r=tcpc->init(tcpc))!=0)goto fail;
	role_desc=(usb_role_switch_desc){
		.name="tcpm-role",
		.set=tcpm_role_set,
		.get=tcpm_role_get,
		.get_orientation=tcpm_orientation_get,
		.driver_data=port,
	};
	port->role_provider=usb_role_switch_register(dev,&role_desc);
	if(!port->role_provider){
		r=errno?:EIO;
		goto fail;
	}
	tcpm_refresh_vbus(port);
	tcpm_refresh_cc(port);
	port->state=TCPM_UNATTACHED;
	port->state_dirty=true;
	port->reported_role=USB_ROLE_NONE;
	port->orientation=TYPEC_ORIENTATION_NONE;
	port->worker=task_create_kernel_ex("tcpm",tcpm_worker,port,TASK_PRIORITY_DEFAULT,false);
	if(!port->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(port->worker))!=0){
		task_free(port->worker);
		port->worker=NULL;
		goto fail;
	}
	port->worker_started=true;
	dev_info(
		dev,
		"TCPM registered (%s power, %s data, PD %u.%u)",
		port->port_type==TYPEC_PORT_DRP?"dual":(port->port_type==TYPEC_PORT_SRC?"source":"sink"),
		port->data_policy==TCPM_DATA_DUAL?"dual":(port->data_policy==TCPM_DATA_HOST?"host":"device"),
		(unsigned)port->pd_revision[0],
		(unsigned)port->pd_revision[1]
	);
	errno=0;
	return port;
fail:
	if(port->role_provider)usb_role_switch_unregister(port->role_provider);
	tcpm_release_connections(port);
	free(port);
	return PSETERR(r);
}

int tcpm_unregister_port(tcpm_port*port){
	int r;
	if(!port)return 0;
	__atomic_store_n(&port->stopping,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&port->wait);
	if(port->worker_started&&port->worker){
		do{
			r=task_join(port->worker,NULL);
		}while(r==EINTR);
		if(r)return r;
		port->worker=NULL;
		port->worker_started=false;
	}
	if((r=mutex_lock_uninterruptible(&port->lock))!=0)return r;
	tcpm_detach(port);
	mutex_unlock(&port->lock);
	usb_role_switch_unregister(port->role_provider);
	tcpm_release_connections(port);
	free(port);
	return 0;
}

void tcpm_vbus_change(tcpm_port*port){
	tcpm_wake(port,TCPM_EVENT_VBUS);
}

void tcpm_cc_change(tcpm_port*port){
	tcpm_wake(port,TCPM_EVENT_CC);
}

void tcpm_pd_receive(tcpm_port*port,const pd_message*message,tcpm_transmit_type sop){
	if(!port||!message||sop>TCPC_TX_SOP_DEBUG_PRIME_PRIME)return;
	spinlock_lock(&port->event_lock);
	if(port->rx_count<TCPM_RX_DEPTH){
		port->rx[port->rx_head]=(tcpm_rx_event){
			.message=*message,
			.sop=sop,
		};
		port->rx_head=(port->rx_head+1U)%TCPM_RX_DEPTH;
		port->rx_count++;
	}else port->events|=TCPM_EVENT_ERROR;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
}

void tcpm_pd_transmit_complete(tcpm_port*port,tcpm_transmit_status status){
	if(!port||status>TCPC_TX_FAILED)return;
	spinlock_lock(&port->event_lock);
	port->tx_status=status;
	port->events|=TCPM_EVENT_TX;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
}

void tcpm_pd_hard_reset(tcpm_port*port){
	tcpm_wake(port,TCPM_EVENT_HARD_RST);
}

void tcpm_tcpc_reset(tcpm_port*port){
	tcpm_wake(port,TCPM_EVENT_TCPC_RST);
}

void tcpm_port_error_recovery(tcpm_port*port){
	tcpm_wake(port,TCPM_EVENT_ERROR);
}

bool tcpm_port_is_toggling(tcpm_port*port){
	return port&&__atomic_load_n(&port->toggling,__ATOMIC_ACQUIRE);
}

int tcpm_request_data_role(tcpm_port*port,typec_data_role role){
	if(!port||role>TYPEC_HOST)return EINVAL;
	if((port->data_policy==TCPM_DATA_HOST&&role!=TYPEC_HOST)||(port->data_policy==TCPM_DATA_DEVICE&&role!=TYPEC_DEVICE))return ENOTSUP;
	spinlock_lock(&port->event_lock);
	port->requested_data=role;
	port->events|=TCPM_EVENT_REQUEST;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
	return 0;
}

int tcpm_request_power_role(tcpm_port*port,typec_role role){
	if(!port||role>TYPEC_SOURCE)return EINVAL;
	if((port->port_type==TYPEC_PORT_SRC&&role!=TYPEC_SOURCE)||(port->port_type==TYPEC_PORT_SNK&&role!=TYPEC_SINK))return ENOTSUP;
	spinlock_lock(&port->event_lock);
	port->requested_power=role;
	port->events|=TCPM_EVENT_REQUEST;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
	return 0;
}

int tcpm_request_vconn_role(tcpm_port*port,typec_role role){
	if(!port||role>TYPEC_SOURCE)return EINVAL;
	spinlock_lock(&port->event_lock);
	port->requested_vconn=role;
	port->events|=TCPM_EVENT_REQUEST;
	spinlock_unlock(&port->event_lock);
	(void)wait_queue_wake_all(&port->wait);
	return 0;
}
