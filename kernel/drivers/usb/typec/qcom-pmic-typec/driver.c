/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "qcom-pmic-typec-driver"
#include"qcom-pmic-typec.h"
#include<kernel/core/of.h>

static int pmic_pdphy_clear_tx_locked(qcom_pmic_typec*tc){
	uint8_t value;
	int r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_TX_CONTROL,0);
	if(r)return r;
	return pmic_typec_read8(tc,tc->pdphy_base,PDPHY_TX_CONTROL,&value);
}

static int pmic_pdphy_transmit_signal_locked(qcom_pmic_typec*tc,tcpm_transmit_type type,unsigned negotiated_rev){
	uint8_t control;
	int r;
	if(type==TCPC_TX_BIST_MODE_2)
		return pmic_typec_write8(tc,tc->pdphy_base,PDPHY_BIST_MODE,PDPHY_BIST_ENABLE|PDPHY_BIST_TEST_DATA);
	if(type!=TCPC_TX_HARD_RESET&&type!=TCPC_TX_CABLE_RESET)return ENOTSUP;
	if((r=pmic_pdphy_clear_tx_locked(tc))!=0)return r;
	control=PDPHY_TX_SIGNAL|PDPHY_TX_FRAME(1U)|
		PDPHY_TX_RETRY(negotiated_rev==PD_REV30?2U:3U);
	return pmic_typec_write8(tc,tc->pdphy_base,PDPHY_TX_CONTROL,control);
}

static int pmic_pdphy_transmit_message_locked(qcom_pmic_typec*tc,tcpm_transmit_type type,const pd_message*message,unsigned negotiated_rev){
	uint8_t ack,size,control;
	unsigned objects,payload_length,total;
	int r;
	if(type!=TCPC_TX_SOP||!message)return ENOTSUP;
	objects=pd_header_cnt_le(message->header);
	if(objects>PD_MAX_PAYLOAD)return EINVAL;
	payload_length=objects*4U;
	total=sizeof(message->header)+payload_length;
	if((r=pmic_typec_read8(tc,tc->pdphy_base,PDPHY_RX_ACK,&ack))!=0)
		return r;
	if(ack)return EBUSY;
	if((r=pmic_pdphy_clear_tx_locked(tc))!=0)return r;
	if((r=pmic_typec_write(tc,tc->pdphy_base,PDPHY_TX_HEADER,&message->header,sizeof(message->header)))!=0)return r;
	if(payload_length&&(r=pmic_typec_write(tc,tc->pdphy_base,PDPHY_TX_DATA,message->payload,payload_length))!=0)return r;
	size=(uint8_t)(total-1U);
	if((r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_TX_SIZE,size))!=0)return r;
	if((r=pmic_pdphy_clear_tx_locked(tc))!=0)return r;
	if((r=pmic_typec_update(tc,tc->pdphy_base,PDPHY_MSG_CONFIG,PDPHY_MSG_REV_MASK,(uint8_t)MIN(negotiated_rev,PD_REV30)))!=0)return r;
	control=PDPHY_TX_MESSAGE|PDPHY_TX_FRAME(type)|
		PDPHY_TX_RETRY(negotiated_rev==PD_REV30?2U:3U);
	return pmic_typec_write8(tc,tc->pdphy_base,PDPHY_TX_CONTROL,control);
}

static int pmic_pdphy_transmit(tcpc_dev*tcpc,tcpm_transmit_type type,const pd_message*message,unsigned negotiated_rev){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!tc)return EINVAL;
	if(!tc->variant->pdphy)return ENOTSUP;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if(message)r=pmic_pdphy_transmit_message_locked(tc,type,message,negotiated_rev);
	else r=pmic_pdphy_transmit_signal_locked(tc,type,negotiated_rev);
	mutex_unlock(&tc->lock);
	return r;
}

static int pmic_pdphy_receive_locked(qcom_pmic_typec*tc,pd_message*message,tcpm_transmit_type*type){
	uint8_t size,status,release=0;
	unsigned length;
	int r;
	memzero(message,sizeof(*message));
	if((r=pmic_typec_read8(tc,tc->pdphy_base,PDPHY_RX_SIZE,&size))!=0)
		return r;
	length=(unsigned)size+1U;
	if(length<sizeof(message->header)||length>sizeof(*message)){
		(void)pmic_typec_write8(tc,tc->pdphy_base,PDPHY_RX_ACK,release);
		return EPROTO;
	}
	if((r=pmic_typec_read8(tc,tc->pdphy_base,PDPHY_RX_STATUS,&status))!=0)goto release_buffer;
	if((r=pmic_typec_read(tc,tc->pdphy_base,PDPHY_RX_BUFFER,message,length))!=0)goto release_buffer;
	/* This generation only enables the SOP receive filter. */
	if((status&PDPHY_RX_FRAME_MASK)!=0U){
		r=EPROTO;
		goto release_buffer;
	}
	if(length!=sizeof(message->header)+pd_header_cnt_le(message->header)*4U)
		r=EPROTO;
	else *type=TCPC_TX_SOP;
release_buffer:
	if(pmic_typec_write8(tc,tc->pdphy_base,PDPHY_RX_ACK,release)&&!r)r=EIO;
	return r;
}

static int pmic_typec_hw_init_locked(qcom_pmic_typec*tc){
	int r;
	tc->hw_touched=true;
	if((r=pmic_typec_write8(tc,tc->port_base,TYPEC_INTERRUPT_CFG1,TYPEC_INTERRUPT_CFG1_MASK))!=0)return r;
	if((r=pmic_typec_write8(tc,tc->port_base,TYPEC_INTERRUPT_CFG2,TYPEC_INTERRUPT_CFG2_MASK))!=0)return r;
	if((r=pmic_typec_update(tc,tc->port_base,TYPEC_VCONN_CONTROL,TYPEC_VCONN_SOURCE|TYPEC_VCONN_VALUE,TYPEC_VCONN_SOURCE))!=0)return r;
	r=pmic_typec_update(
		tc,tc->port_base,TYPEC_EXIT_STATE_CFG,TYPEC_SRC_UPPER_REF|TYPEC_EXIT_SNK_TPD,
		TYPEC_SRC_UPPER_REF|TYPEC_EXIT_SNK_TPD
	);
	if(r)return r;
	if((r=pmic_typec_change_mode_locked(tc,TYPEC_TRY_SNK))!=0)return r;
	if(!tc->variant->pdphy)return 0;
	if(!tc->vdd_pdphy_enabled){
		if((r=regulator_enable(tc->vdd_pdphy))!=0)return r;
		tc->vdd_pdphy_enabled=true;
	}
	return pmic_pdphy_reset_locked(tc);
}

static int pmic_typec_hw_init(tcpc_dev*tcpc){
	qcom_pmic_typec*tc=tcpc?tcpc->driver_data:NULL;
	int r;
	if(!tc)return EINVAL;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	r=pmic_typec_hw_init_locked(tc);
	mutex_unlock(&tc->lock);
	return r;
}

static bool pmic_typec_irq(unsigned irq,void*argument){
	qcom_pmic_typec*tc=argument;
	uint32_t event=0;
	if(!tc||__atomic_load_n(&tc->stopping,__ATOMIC_ACQUIRE))return false;
	for(unsigned i=0;i<tc->nr_irqs;i++)if(tc->irq_registered[i]&&tc->irqs[i]==irq)event|=BIT(i);
	if(!event)return false;
	__atomic_fetch_or(&tc->pending_irqs,event,__ATOMIC_ACQ_REL);
	complete(&tc->irq_event);
	return true;
}

static int pmic_typec_process_irqs(qcom_pmic_typec*tc,uint32_t events){
	pd_message message;
	tcpm_transmit_type rx_type=TCPC_TX_SOP;
	tcpm_transmit_status tx_status=TCPC_TX_SUCCESS;
	uint32_t cc_events;
	bool cc=false,vbus=false,hard_reset=false,rx=false,tx=false,error=false;
	int first=0,r;
	cc_events=BIT(PMIC_TYPEC_OR_RID)|BIT(PMIC_TYPEC_VPD)|BIT(PMIC_TYPEC_CC_STATE)|BIT(PMIC_TYPEC_ATTACH_DETACH)|
		BIT(PMIC_TYPEC_LEGACY_CABLE)|BIT(PMIC_TYPEC_TRY_SNK_SRC);
	if(events&cc_events)cc=true;
	if(events&(BIT(PMIC_TYPEC_OR_RID)|BIT(PMIC_TYPEC_VBUS)))vbus=true;
	if(events&BIT(PMIC_TYPEC_VCONN_OC))error=true;
	if((r=mutex_lock(&tc->lock))!=0)return r;
	if(tc->variant->pdphy){
		if(events&BIT(PMIC_PDPHY_SIG_RX)){
			r=pmic_pdphy_reset_locked(tc);
			if(r&&!first)first=r;
			else hard_reset=true;
		}
		if(events&BIT(PMIC_PDPHY_MSG_RX)){
			r=pmic_pdphy_receive_locked(tc,&message,&rx_type);
			if(r&&!first)first=r;
			else rx=true;
		}
		if(events&BIT(PMIC_PDPHY_MSG_RX_DISCARD)){
			(void)pmic_typec_write8(tc,tc->pdphy_base,PDPHY_RX_ACK,0);
			error=true;
		}
		if(events&(BIT(PMIC_PDPHY_SIG_TX)|BIT(PMIC_PDPHY_MSG_TX))){
			tx=true;
			tx_status=TCPC_TX_SUCCESS;
		}
		if(events&BIT(PMIC_PDPHY_MSG_TX_DISCARD)){
			tx=true;
			tx_status=TCPC_TX_DISCARDED;
		}
		if(events&BIT(PMIC_PDPHY_MSG_TX_FAIL)){
			tx=true;
			tx_status=TCPC_TX_FAILED;
		}
		if(events&BIT(PMIC_PDPHY_FR_SWAP))error=true;
	}
	mutex_unlock(&tc->lock);
	if(!tc->port)return first;
	if(hard_reset)tcpm_pd_hard_reset(tc->port);
	if(rx)tcpm_pd_receive(tc->port,&message,rx_type);
	if(tx)tcpm_pd_transmit_complete(tc->port,tx_status);
	if(cc)tcpm_cc_change(tc->port);
	if(vbus)tcpm_vbus_change(tc->port);
	if(error)tcpm_port_error_recovery(tc->port);
	return first;
}

static int pmic_typec_irq_worker(void*argument){
	qcom_pmic_typec*tc=argument;
	while(!__atomic_load_n(&tc->stopping,__ATOMIC_ACQUIRE)){
		uint32_t events;
		int r;
		do{
			r=wait_for_completion(&tc->irq_event);
		}while(r==EINTR);
		if(__atomic_load_n(&tc->stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		events=__atomic_exchange_n(&tc->pending_irqs,0,__ATOMIC_ACQ_REL);
		if(!events)continue;
		r=pmic_typec_process_irqs(tc,events);
		if(r&&r!=ENODEV)dev_warn(
			tc->dev,"interrupt handling failed: %s",strerror(r)
		);
	}
	return 0;
}

static int pmic_typec_register_irq(qcom_pmic_typec*tc,unsigned slot){
	fdt tree=device_get_fdt(tc->dev);
	irq_type type;
	int index,r;
	if(!tree)return ENOENT;
	index=fdt_stringlist_search(tree,tc->dev->of.node,"interrupt-names",pmic_typec_irq_names[slot]);
	if(index<0)return ENOENT;
	if((r=of_irq_get(&tc->dev->of,index,&tc->irqs[slot],&type))!=0)return r;
	if((r=irq_register(tc->irqs[slot],pmic_typec_irq,tc,pmic_typec_irq_names[slot]))!=0)return r;
	tc->irq_registered[slot]=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(tc->irqs[slot],type))!=0)return r;
	return 0;
}

static int pmic_typec_unregister_irqs(qcom_pmic_typec*tc){
	int first=0,r;
	if(!tc)return 0;
	for(unsigned i=0;i<tc->nr_irqs;i++)if(tc->irq_registered[i]){
		irq_disable(tc->irqs[i]);
		r=irq_unregister_handler(tc->irqs[i],pmic_typec_irq,tc);
		if(r&&r!=ENOENT){
			irq_enable(tc->irqs[i]);
			if(!first)first=r;
		}else tc->irq_registered[i]=false;
	}
	return first;
}

static int pmic_typec_stop_worker(qcom_pmic_typec*tc){
	int r;
	if(!tc||!tc->irq_worker)return 0;
	if(!tc->worker_started){
		task_free(tc->irq_worker);
		tc->irq_worker=NULL;
		return 0;
	}
	__atomic_store_n(&tc->stopping,true,__ATOMIC_RELEASE);
	complete_all(&tc->irq_event);
	do{
		r=task_join(tc->irq_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	tc->irq_worker=NULL;
	tc->worker_started=false;
	return 0;
}

static int pmic_typec_cleanup(qcom_pmic_typec*tc){
	int first=0,pd_error=0,r;
	if(!tc)return 0;
	if((r=pmic_typec_unregister_irqs(tc))!=0)return r;
	if((r=pmic_typec_stop_worker(tc))!=0)return r;
	if(tc->port){
		if((r=tcpm_unregister_port(tc->port))!=0)return r;
		tc->port=NULL;
	}
	if((r=mutex_lock_uninterruptible(&tc->lock))!=0)return r;
	if(tc->hw_touched){
		r=pmic_typec_write8(tc,tc->port_base,TYPEC_MODE_CFG,TYPEC_DISABLE);
		if(r&&!first)first=r;
		r=pmic_typec_update(tc,tc->port_base,TYPEC_VCONN_CONTROL,TYPEC_VCONN_VALUE,0);
		if(r&&!first)first=r;
		if(!first)tc->hw_touched=false;
	}
	if(tc->variant&&tc->variant->pdphy&&tc->vdd_pdphy_enabled){
		pd_error=pmic_pdphy_reset_on_locked(tc);
		r=pmic_typec_write8(tc,tc->pdphy_base,PDPHY_ENABLE_CONTROL,0);
		if(r&&!pd_error)pd_error=r;
		r=regulator_disable(tc->vdd_pdphy);
		if(!r)tc->vdd_pdphy_enabled=false;
		else if(!pd_error)pd_error=r;
		if(tc->vdd_pdphy_enabled&&!first)first=pd_error;
	}
	if(tc->vbus&&tc->vbus_enabled){
		r=regulator_disable(tc->vbus);
		if(!r)tc->vbus_enabled=false;
		else if(!first)first=r;
	}
	mutex_unlock(&tc->lock);
	if(tc->vdd_pdphy&&!tc->vdd_pdphy_enabled){
		regulator_put(tc->vdd_pdphy);
		tc->vdd_pdphy=NULL;
	}
	if(tc->vbus&&!tc->vbus_enabled){
		regulator_put(tc->vbus);
		tc->vbus=NULL;
	}
	return first;
}

static int pmic_typec_probe(device*dev){
	qcom_pmic_typec*tc;
	const qcom_pmic_typec_variant*variant;
	fdt tree;
	uint32_t base;
	int connector,r;
	if(unlikely(!dev||!dev->data||!dev->of.match||!dev->of.match->data))return EINVAL;
	tc=dev->data;
	variant=dev->of.match->data;
	memzero(tc,sizeof(*tc));
	tc->dev=dev;
	tc->variant=variant;
	mutex_init(&tc->lock,"qcom-pmic-typec");
	completion_init(&tc->irq_event,"qcom-pmic-typec-irq");
	if((r=spmi_device_init(dev,&tc->spmi))!=0)return r;
	tree=device_get_fdt(dev);
	if(!tree)return EINVAL;
	connector=of_subnode_offset(tree,dev->of.node,"connector");
	if(connector<0)return EINVAL;
	tc->connector=(of_node){
		.fdt=dev->of.fdt,
		.node=connector,
	};
	r=of_read_u32_index(&dev->of,"reg",0,&base);
	if(r)return r;
	if(base>UINT16_MAX-TYPEC_INTERRUPT_CFG2)return ERANGE;
	tc->port_base=(uint16_t)base;
	if(tc->variant->pdphy){
		r=of_read_u32_index(&dev->of,"reg",1,&base);
		if(r)return r;
		if(base>UINT16_MAX-PDPHY_RX_BUFFER-sizeof(pd_message)+1U)return ERANGE;
		tc->pdphy_base=(uint16_t)base;
	}
	errno=0;
	tc->vbus=regulator_get(dev,"vdd-vbus");
	if(!tc->vbus)return errno?:EPROBE_DEFER;
	if(tc->variant->pdphy){
		errno=0;
		tc->vdd_pdphy=regulator_get(dev,"vdd-pdphy");
		if(!tc->vdd_pdphy){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	tc->nr_irqs=tc->variant->pdphy?PMIC_TYPEC_MAX_IRQS:8U;
	tc->irq_worker=task_create_kernel_ex(
		"qcom-pmic-typec-irq",pmic_typec_irq_worker,tc,TASK_PRIORITY_DEFAULT,false
	);
	if(!tc->irq_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(tc->irq_worker))!=0)goto fail;
	tc->worker_started=true;
	for(unsigned i=0;i<tc->nr_irqs;i++)
		if((r=pmic_typec_register_irq(tc,i))!=0)goto fail;
	tc->tcpc=(tcpc_dev){
		.connector=&tc->connector,
		.driver_data=tc,
		.no_pd=!tc->variant->pdphy,
		.init=pmic_typec_hw_init,
		.get_vbus=pmic_typec_get_vbus,
		.set_vbus=pmic_typec_set_vbus,
		.get_cc=pmic_typec_get_cc,
		.set_cc=pmic_typec_set_cc,
		.set_polarity=pmic_typec_set_polarity,
		.set_vconn=pmic_typec_set_vconn,
		.set_pd_rx=pmic_pdphy_set_pd_rx,
		.set_roles=pmic_pdphy_set_roles,
		.start_toggling=pmic_typec_start_toggling,
		.try_role=pmic_typec_try_role,
		.pd_transmit=pmic_pdphy_transmit,
	};
	tc->port=tcpm_register_port(dev,&tc->tcpc);
	if(!tc->port){
		r=errno?:EIO;
		goto fail;
	}
	for(unsigned i=0;i<tc->nr_irqs;i++)irq_enable(tc->irqs[i]);
	dev_info(
		dev,"Qualcomm PMIC Type-C%s at SID %u bases %#x%s%#x",tc->variant->pdphy?"/PD PHY":"",
		tc->spmi.sid,tc->port_base,tc->variant->pdphy?"/":"",tc->variant->pdphy?tc->pdphy_base:0U
	);
	return 0;
fail:
	{
		int cleanup=pmic_typec_cleanup(tc);
		if(cleanup)dev->remove_pending=true;
		if(cleanup)return cleanup;
		return r;
	}
}

static int pmic_typec_remove(device*dev){
	qcom_pmic_typec*tc=dev?dev->data:NULL;
	if(!tc)return EINVAL;
	return pmic_typec_cleanup(tc);
}

static const qcom_pmic_typec_variant pm8150b_typec={.pdphy=true};
static const qcom_pmic_typec_variant pmi632_typec={.pdphy=false};

/* PM6150/PM7250B and PM4125 are binding-defined hardware fallbacks. */
static const of_match pmic_typec_matches[]={
	{"qcom,pm4125-typec",&pmi632_typec},
	{"qcom,pmi632-typec",&pmi632_typec},
	{"qcom,pm6150-typec",&pm8150b_typec},
	{"qcom,pm7250b-typec",&pm8150b_typec},
	{"qcom,pm8150b-typec",&pm8150b_typec},
	{NULL,NULL},
};

static driver pmic_typec_driver={
	.id="qcom-pmic-typec",
	.name="Qualcomm PMIC Type-C and PD PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pmic_typec),
	.probe=pmic_typec_probe,
	.remove=pmic_typec_remove,
	.of=(of_match*)pmic_typec_matches,
	.features={.irq=true},
};

REGISTER_DRIVER(pmic_typec_driver);
