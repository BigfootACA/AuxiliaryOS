/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "hci-qca"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/bluetooth/hci_qca.h>
#include<kernel/core/of.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/firmware/machine.h>
#include<kernel/time/timer.h>
#if defined(CONFIG_QCOM_SOC) && CONFIG_QCOM_SOC
#include<kernel/soc/qcom/acpi.h>
#endif

#define QCA_TX_TIMEOUT 1000U

struct qca_data{
	struct hci_uart hu;
	struct pwrseq_desc*power;
	const struct qca_btsoc_data*soc;
	regulator*supplies[QCA_MAX_SUPPLIES];
	unsigned supply_count,enabled_supplies;
	gpio_desc*enable;
	gpio_desc*swctrl;
	bool direct_power,power_on;
	enum qca_btsoc_type type;
	char*nvm,*patch;
	mutex tx_lock,wire_lock;
	completion awake;
	workqueue*wq;
	work_struct wake_work;
	delayed_work idle_work;
	bool running,ibs,tx_awake;
	struct qca_power_resources owned_resources;
	int error;
	/* Vendor events of the peripheral bring-up, in arrival order. */
	struct sk_buff_head peri_q;
	completion peri_event;
	/* From the read-only machine description, which outlives the device. */
	const uint8_t*overrides;
	size_t overrides_size;
};

struct qca_device{
	struct serdev_device*serdev;
	struct qca_power_resources resources;
	struct hci_dev*hdev;
};

static int qca_power_pulse(struct qca_data*q,bool on);
static bool qca_test_registration_failure;

void qca_serdev_test_fail_registration(bool fail){
	qca_test_registration_failure=fail;
}

static int qca_type_from_node(device*dev){
	const struct qca_btsoc_data*data=dev&&dev->of.match?dev->of.match->data:NULL;
	if(data)return data->type;
	if(of_is_compatible(&dev->of,"qcom,peach-bt"))return QCA_WCN7860;
	return qca_type_from_compatible(of_read_string(&dev->of,"compatible",NULL));
}

int qca_type_from_compatible(const char*compatible){
	if(!compatible)return ENODEV;
	if(!strcmp(compatible,"qcom,wcn3950-bt"))return QCA_WCN3950;
	if(!strcmp(compatible,"qcom,wcn3988-bt"))return QCA_WCN3988;
	if(!strcmp(compatible,"qcom,wcn3990-bt"))return QCA_WCN3990;
	if(!strcmp(compatible,"qcom,wcn3991-bt"))return QCA_WCN3991;
	if(!strcmp(compatible,"qcom,wcn3998-bt"))return QCA_WCN3998;
	if(!strcmp(compatible,"qcom,wcn6750-bt"))return QCA_WCN6750;
	if(!strcmp(compatible,"qcom,wcn6855-bt"))return QCA_WCN6855;
	if(!strcmp(compatible,"qcom,wcn7850-bt"))return QCA_WCN7850;
	if(!strcmp(compatible,"qcom,wcn7860-bt"))return QCA_WCN7860;
	if(!strcmp(compatible,"qcom,peach-bt"))return QCA_WCN7860;
	return ENODEV;
}

int qca_validate_direct_resources(device*dev,enum qca_btsoc_type type){
	const struct qca_btsoc_data*soc=qca_btsoc_get_data(type);
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	char property[64];
	if(!soc||!tree)return ENODEV;
	for(unsigned i=0;i<soc->supply_count;i++){
		int n=snprintf(property,sizeof(property),"%s-supply",soc->supply_names[i]);
		if(n<0||(size_t)n>=sizeof(property))return ENAMETOOLONG;
		if(fdt_getprop(tree,dev->of.node,property,NULL))continue;
		if(soc->supply_aliases&&soc->supply_aliases[i]){
			n=snprintf(property,sizeof(property),"%s-supply",soc->supply_aliases[i]);
			if(n>=0&&(size_t)n<sizeof(property)&&fdt_getprop(tree,dev->of.node,property,NULL))continue;
		}
		return ENODEV;
	}
	return 0;
}

static void qca_release_resources(struct qca_power_resources*r){
	if(!r||!r->owned)return;
	if(r->enable){gpiod_free(r->enable);gpiod_put(r->enable);}
	if(r->swctrl){gpiod_free(r->swctrl);gpiod_put(r->swctrl);}
	for(unsigned i=0;i<r->supply_count;i++)if(r->supplies[i])regulator_put(r->supplies[i]);
	r->enable=r->swctrl=NULL;
	r->supply_count=0;
	r->owned=false;
}

/*
 * Downstream BT power nodes (qcom,peach-bt and its kin) name each rail
 * qcom,bt-vdd<rail>-supply, with qcom,bt-vdd<rail>-config = <min_uV max_uV
 * load_uA ...>. Rails power up I/O and always-on first, core next, RF last;
 * any rail this list does not know follows in tree order.
 */
static const char*const qca_downstream_rails[]={
	"qcom,bt-vdd18-aon","qcom,bt-vdd12-io","qcom,bt-vdd-aon","qcom,bt-vdd-wlan-aon",
	"qcom,bt-vdd-dig","qcom,bt-vdd-rfa0p75","qcom,bt-vdd-rfa1p25","qcom,bt-vdd-rfa1p8",
};

/* The rail a downstream supply property names, without its -supply suffix. */
static bool qca_downstream_rail(const char*property,char*rail,size_t size){
	static const char prefix[]="qcom,bt-vdd",suffix[]="-supply";
	size_t length=strlen(property);
	if(length<=sizeof(prefix)-1U+sizeof(suffix)-1U||strncmp(property,prefix,sizeof(prefix)-1U)||
		strcmp(property+length-(sizeof(suffix)-1U),suffix))return false;
	length-=sizeof(suffix)-1U;
	if(length>=size)return false;
	memcpy(rail,property,length);
	rail[length]=0;
	return true;
}

static bool qca_has_downstream_binding(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	char rail[64];
	int property;
	if(!tree)return false;
	fdt_for_each_property_offset(property,tree,dev->of.node){
		const char*name;
		if(fdt_getprop_by_offset(tree,property,&name,NULL)&&qca_downstream_rail(name,rail,sizeof(rail)))return true;
	}
	return false;
}

static int qca_get_downstream_rail(device*dev,const char*rail,struct qca_power_resources*r){
	char config[80];
	uint32_t min=0,max=0,load=0;
	if(r->supply_count>=QCA_MAX_SUPPLIES)return E2BIG;
	errno=0;
	regulator*supply=regulator_get_optional(dev,rail);
	if(!supply)return errno?:ENODEV;
	r->supplies[r->supply_count++]=supply;
	snprintf(config,sizeof(config),"%s-config",rail);
	/* <min_uV max_uV load_uA ...>: a rail the chip needs at a level it cannot have fails the probe */
	int error;
	if(!of_read_u32_index(&dev->of,config,0,&min)&&!of_read_u32_index(&dev->of,config,1,&max)){
		if(min>INT_MAX||max>INT_MAX||max<min){
			dev_err(dev,"%s: invalid voltage range %u..%u uV",rail,min,max);
			return EINVAL;
		}
		if(min&&(error=regulator_set_voltage(supply,(int)min,(int)max))){
			dev_err(dev,"%s: cannot set %u..%u uV: %s",rail,min,max,strerror(error));
			return error;
		}
	}
	if(!of_read_u32_index(&dev->of,config,2,&load)){
		if(load>INT_MAX){
			dev_err(dev,"%s: invalid load %u uA",rail,load);
			return EINVAL;
		}
		if(load&&(error=regulator_set_load(supply,(int)load))){
			dev_err(dev,"%s: cannot set a %u uA load: %s",rail,load,strerror(error));
			return error;
		}
	}
	return 0;
}

static bool qca_known_rail(const char*rail){
	for(unsigned i=0;i<ARRAY_SIZE(qca_downstream_rails);i++)
		if(!strcmp(qca_downstream_rails[i],rail))return true;
	return false;
}

static int qca_get_downstream_supplies(device*dev,struct qca_power_resources*r){
	fdt tree=of_node_get_fdt(&dev->of);
	char property[80],rail[64];
	int offset,error;
	for(unsigned i=0;i<ARRAY_SIZE(qca_downstream_rails);i++){
		snprintf(property,sizeof(property),"%s-supply",qca_downstream_rails[i]);
		if(fdt_getprop(tree,dev->of.node,property,NULL)&&
			(error=qca_get_downstream_rail(dev,qca_downstream_rails[i],r)))return error;
	}
	fdt_for_each_property_offset(offset,tree,dev->of.node){
		const char*name;
		if(!fdt_getprop_by_offset(tree,offset,&name,NULL)||!qca_downstream_rail(name,rail,sizeof(rail))||
			qca_known_rail(rail))continue;
		if((error=qca_get_downstream_rail(dev,rail,r)))return error;
	}
	return 0;
}

int qca_get_direct_resources(device*dev,enum qca_btsoc_type type,
	struct qca_power_resources*r){
	const struct qca_btsoc_data*soc=qca_btsoc_get_data(type);
	int error;
	if(!dev||!soc||!r)return EINVAL;
	r->owned=true;
	/* Each rail by its upstream name first; a node that also names downstream rails may lack some. */
	bool downstream=qca_has_downstream_binding(dev);
	for(unsigned i=0;i<soc->supply_count;i++){
		unsigned index=r->supply_count;
		errno=0;
		r->supplies[index]=regulator_get_optional(dev,soc->supply_names[i]);
		if(!r->supplies[index]&&errno==EPROBE_DEFER){error=errno;goto fail;}
		if(!r->supplies[index]&&errno==ENODEV&&soc->supply_aliases&&soc->supply_aliases[i]){
			errno=0;
			r->supplies[index]=regulator_get_optional(dev,soc->supply_aliases[i]);
		}
		if(!r->supplies[index]&&errno==EPROBE_DEFER){error=errno;goto fail;}
		if(!r->supplies[index]){
			if(downstream&&errno==ENODEV)continue;
			error=errno?:ENODEV;
			goto fail;
		}
		r->supply_count++;
	}
	for(unsigned i=0;i<soc->optional_supply_count;i++){
		unsigned index=r->supply_count;
		errno=0;
		r->supplies[index]=regulator_get_optional(dev,soc->optional_supply_names[i]);
		if(!r->supplies[index]&&errno==EPROBE_DEFER){error=errno;goto fail;}
		if(!r->supplies[index]&&errno==ENODEV&&soc->optional_supply_aliases&&soc->optional_supply_aliases[i]){
			errno=0;
			r->supplies[index]=regulator_get_optional(dev,soc->optional_supply_aliases[i]);
		}
		if(!r->supplies[index]&&errno==EPROBE_DEFER){error=errno;goto fail;}
		if(r->supplies[index])r->supply_count++;
	}
	if(downstream&&(error=qca_get_downstream_supplies(dev,r)))goto fail;
	errno=0;
	r->enable=gpiod_get_optional(dev,"enable",0);
	if(!r->enable&&errno==ENODEV)r->enable=gpiod_get_optional(dev,"bt-enable",0);
	if(!r->enable&&errno==ENODEV)r->enable=gpiod_get_optional(dev,"qcom,bt-en",0);
	if(!r->enable&&errno==ENODEV)r->enable=gpiod_get_optional(dev,"qcom,bt-reset",0);
	if(!r->enable&&errno&&errno!=ENODEV){error=errno;goto fail;}
	if(r->enable){
		error=gpiod_request(r->enable,"qca-bt-enable");
		if(error)goto fail;
	}
	errno=0;
	r->swctrl=gpiod_get_optional(dev,"swctrl",0);
	if(!r->swctrl&&errno==ENODEV)r->swctrl=gpiod_get_optional(dev,"qcom,bt-sw-ctrl",0);
	if(!r->swctrl&&errno&&errno!=ENODEV){error=errno;goto fail;}
	if(r->swctrl){
		error=gpiod_request(r->swctrl,"qca-bt-swctrl");
		if(error)goto fail;
		error=gpiod_direction_input(r->swctrl);
		if(error)goto fail;
	}
	return 0;
fail:
	qca_release_resources(r);
	return error;
}

void qca_put_direct_resources(struct qca_power_resources*r){
	qca_release_resources(r);
}

static bool qca_has_direct_binding(device*dev,const struct qca_btsoc_data*soc){
	fdt tree=of_node_get_fdt(&dev->of);
	char name[64];
	if(!tree)return false;
	for(unsigned i=0;i<soc->supply_count;i++){
		int n=snprintf(name,sizeof(name),"%s-supply",soc->supply_names[i]);
		if(n>0&&(size_t)n<sizeof(name)&&fdt_getprop(tree,dev->of.node,name,NULL))return true;
		if(soc->supply_aliases&&soc->supply_aliases[i]){
			n=snprintf(name,sizeof(name),"%s-supply",soc->supply_aliases[i]);
			if(n>0&&(size_t)n<sizeof(name)&&fdt_getprop(tree,dev->of.node,name,NULL))return true;
		}
	}
	if(qca_has_downstream_binding(dev))return true;
	return fdt_getprop(tree,dev->of.node,"enable-gpios",NULL)||
		fdt_getprop(tree,dev->of.node,"bt-enable-gpios",NULL)||
		fdt_getprop(tree,dev->of.node,"qcom,bt-en-gpios",NULL)||
		fdt_getprop(tree,dev->of.node,"qcom,bt-reset-gpios",NULL)||
		fdt_getprop(tree,dev->of.node,"swctrl-gpios",NULL);
}

static int qca_disable_direct_power(struct qca_data*q){
	int error=0,r;
	if(q->enable&&(r=gpiod_set_value(q->enable,false))&&!error)error=r;
	if(q->type==QCA_WCN6750||q->type==QCA_WCN6855)msleep(100);
	while(q->enabled_supplies){
		regulator*supply=q->supplies[q->enabled_supplies-1];
		if(supply&&(r=regulator_disable(supply))){
			if(!error)error=r;
			break;
		}
		q->enabled_supplies--;
	}
	if(q->swctrl)(void)gpiod_get_value(q->swctrl);
	if(!error)q->power_on=false;
	return error;
}

static int qca_enable_direct_power(struct qca_data*q){
	int r;
	if(q->power_on)return 0;
	for(unsigned i=0;i<q->supply_count;i++){
		if(q->supplies[i]&&(r=regulator_enable(q->supplies[i]))){
			q->power_on=true;
			(void)qca_disable_direct_power(q);
			return r;
		}
		q->enabled_supplies++;
	}
	if(q->enable&&(r=gpiod_direction_output(q->enable,false))){
		q->power_on=true;
		(void)qca_disable_direct_power(q);
		return r;
	}
	q->power_on=true;
	return 0;
}

static int qca_power_enable(struct qca_data*q){
	if(q->power)return pwrseq_enable(q->power);
	return qca_enable_direct_power(q);
}

static int qca_power_disable(struct qca_data*q){
	if(q->power){
		int r=pwrseq_disable(q->power);
		if(!r&&(q->type==QCA_WCN6750||q->type==QCA_WCN6855))msleep(100);
		if(!r&&q->swctrl)(void)gpiod_get_value(q->swctrl);
		return r;
	}
	return qca_disable_direct_power(q);
}

static uint8_t qca_get_baudrate_value(unsigned speed){
	switch(speed){
		case 3200000:return QCA_BAUDRATE_3200000;
		case 3000000:return QCA_BAUDRATE_3000000;
		case 2000000:return QCA_BAUDRATE_2000000;
		case 1000000:return QCA_BAUDRATE_1000000;
		case 921600:return QCA_BAUDRATE_921600;
		default:return 0;
	}
}

static int qca_write(struct qca_data*q,const uint8_t*data,unsigned size){
	int r=mutex_lock(&q->wire_lock);
	if(r)return r;
	if(!__atomic_load_n(&q->running,__ATOMIC_ACQUIRE))r=ENODEV;
	else{
		ssize_t n=serdev_device_write(q->hu.serdev,data,size,QCA_TX_TIMEOUT);
		r=n<0?-n:(unsigned)n==size?0:ETIMEDOUT;
	}
	mutex_unlock(&q->wire_lock);
	return r;
}

static int qca_ibs_command(struct qca_data*q,uint8_t command){return qca_write(q,&command,1);}

static void qca_fault(struct qca_data*q,int error){
	__atomic_store_n(&q->error,error,__ATOMIC_RELEASE);
	uintn_t flags=spinlock_lock_irqsave(&q->hu.hdev->lock);
	q->hu.hdev->faulted=true;
	spinlock_unlock_irqrestore(&q->hu.hdev->lock,flags);
	hci_cmd_cancel(q->hu.hdev,error);
}

static void qca_wake_work(work_struct*work){
	struct qca_data*q=container_of(work,struct qca_data,wake_work);
	int r=qca_ibs_command(q,QCA_IBS_WAKE_ACK);
	if(r&&r!=ENODEV)qca_fault(q,r);
}

static void qca_idle_work(work_struct*work){
	struct qca_data*q=container_of(to_delayed_work(work),struct qca_data,idle_work);
	if(mutex_lock(&q->tx_lock))return;
	if(__atomic_load_n(&q->running,__ATOMIC_ACQUIRE)&&q->ibs&&q->tx_awake){
		int r=qca_ibs_command(q,QCA_IBS_SLEEP_IND);
		if(r)qca_fault(q,r);
		else q->tx_awake=false;
	}
	mutex_unlock(&q->tx_lock);
}

static int qca_ibs_recv(struct hci_dev*hdev,struct sk_buff*skb){
	struct qca_data*q=hci_get_drvdata(hdev);
	switch(hci_skb_pkt_type(skb)){
		case QCA_IBS_WAKE_IND:queue_work(q->wq,&q->wake_work);break;
		case QCA_IBS_WAKE_ACK:complete(&q->awake);break;
		case QCA_IBS_SLEEP_IND:break;
	}
	kfree_skb(skb);
	return 0;
}

static int qca_unknown(struct hci_dev*hdev,uint8_t type){
	dev_debug(&hdev->dev,"byte %#x starts no packet",type);
	return EPROTO;
}

/* Host id, event code and length follow the 0x34 peripheral packet type. */
static int qca_peri_recv(struct hci_dev*hdev,struct sk_buff*skb){
	struct qca_data*q=hci_get_drvdata(hdev);
	if(skb->len<5||skb->data[0]||skb->data[1]!=0xff){
		dev_debug(&hdev->dev,"PERI packet of %u bytes dropped",skb->len);
		kfree_skb(skb);
		return 0;
	}
	skb_queue_tail(&q->peri_q,skb);
	complete(&q->peri_event);
	return 0;
}

static void qca_vendor_event(struct hci_dev*hdev,const uint8_t*data,unsigned len){
	struct sk_buff*reply=NULL;
	uintn_t flags;
	int error;
	if(!data||len<2)return;
	if(!(reply=bt_skb_alloc(len,GFP_KERNEL)))return;
	skb_put_data(reply,data,len);
	flags=spinlock_lock_irqsave(&hdev->lock);
	if(hdev->pending&&hdev->pending_opcode==0xfc00){
		error=qca_validate_vendor_response(hdev->pending_param0,data,len);
		hdev->ncmd=1;
		hdev->reply=error?NULL:reply;
		if(error)kfree_skb(reply);
		reply=NULL;
		hdev->cmd_error=error;
		hdev->pending=false;
		complete(&hdev->cmd_done);
	}
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	kfree_skb(reply);
}

static const struct h4_recv_pkt qca_recv_pkts[]={
	{HCI_EVENT_PKT,2,1,1,257,NULL},
	{QCA_PERI_EVENT_PKT,3,2,1,258,qca_peri_recv},
	{HCI_ACLDATA_PKT,4,2,2,HCI_MAX_ACL_SIZE+4,NULL},
	{QCA_IBS_SLEEP_IND,0,0,0,0,qca_ibs_recv},
	{QCA_IBS_WAKE_IND,0,0,0,0,qca_ibs_recv},
	{QCA_IBS_WAKE_ACK,0,0,0,0,qca_ibs_recv},
};

static size_t qca_receive_buf(struct serdev_device*serdev,const uint8_t*data,size_t count){
	struct qca_data*q=serdev_device_get_drvdata(serdev);
	if(!__atomic_load_n(&q->running,__ATOMIC_ACQUIRE))return count;
	int r=h4_recv_buf(q->hu.hdev,&q->hu.rx,data,count,qca_recv_pkts,ARRAY_SIZE(qca_recv_pkts));
	if(r)qca_fault(q,r);
	return count;
}

static const struct serdev_device_ops qca_serdev_ops={.receive_buf=qca_receive_buf};

static int qca_legacy_controller(fdt tree){
	int bt=-1,count=0;
	while((bt=of_node_offset_by_compatible(tree,bt,"qcom,peach-bt"))>=0)
		if(fdt_is_enabled(tree,bt))count++;
	if(count!=1)return -FDT_ERR_NOTFOUND;
	const char*alias=fdt_get_alias(tree,"hsuart0");
	int node=alias?of_path_offset(tree,alias):-1;
	uint32_t wake;
	if(node<0||!fdt_is_enabled(tree,node)||fdt_node_check_compatible(tree,node,"qcom,msm-geni-serial-hs")||
		fdt_getprop_u32(tree,node,"qcom,wakeup-byte",0,&wake)||wake!=QCA_IBS_WAKE_IND)return -FDT_ERR_NOTFOUND;
	return node;
}

bool qca_serdev_has_controller(device*host){
	fdt tree=host?of_node_get_fdt(&host->of):NULL;
	if(!tree||qca_legacy_controller(tree)!=host->of.node)return false;
	/* The legacy rule only guesses; live or described children come first. */
	if(serdev_controller_has_children(host)){
		log_info("%s: legacy Bluetooth rule yields to the UART's children",host->id);
		return false;
	}
	return true;
}

static int qca_host_set_baudrate(struct qca_data*q,unsigned speed){
	unsigned actual=serdev_device_set_baudrate(q->hu.serdev,speed);
	if(!actual)return errno?:EIO;
	unsigned diff=actual>speed?actual-speed:speed-actual;
	return (uint64_t)diff*100>2U*(uint64_t)speed?ERANGE:0;
}

static int qca_restore_flow(struct serdev_device*serdev,bool enabled){
	int r=serdev_device_set_flow_control(serdev,enabled);
	if(r)(void)serdev_device_set_flow_control(serdev,enabled);
	return r;
}

static int qca_restore_rts(struct serdev_device*serdev,bool enabled){
	int r=serdev_device_set_rts(serdev,enabled);
	if(r)(void)serdev_device_set_rts(serdev,enabled);
	return r;
}

static int qca_close(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	int pulse=0;
	if(q->soc->power_off_pulse&&q->running)pulse=qca_power_pulse(q,false);
	__atomic_store_n(&q->running,false,__ATOMIC_RELEASE);
	complete_all(&q->awake);
	complete_all(&q->peri_event);
	int r=serdev_device_close(q->hu.serdev);
	cancel_delayed_work_sync(&q->idle_work);
	cancel_work_sync(&q->wake_work);
	if(r)return r;
	h4_recv_reset(&q->hu.rx);
	skb_queue_purge(&q->peri_q);
	q->ibs=q->tx_awake=false;
	int power=qca_power_disable(q);
	return r?:pulse?:power;
}

static int qca_open(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	int r,undo;
	bool flow=false,rts=false;
	__atomic_store_n(&q->error,0,__ATOMIC_RELEASE);
	completion_reinit(&q->peri_event);
	if((r=qca_power_enable(q)))return r;
	if((r=serdev_device_open(q->hu.serdev))){
		int power=qca_power_disable(q);
		return power?:r;
	}
	__atomic_store_n(&q->running,true,__ATOMIC_RELEASE);
	if((r=qca_host_set_baudrate(q,q->hu.init_speed)))goto fail;
	if((r=serdev_device_set_flow_control(q->hu.serdev,true)))goto fail;
	flow=true;
	if((r=serdev_device_set_rts(q->hu.serdev,true)))goto fail;
	rts=true;
	return 0;
fail:
	__atomic_store_n(&q->running,false,__ATOMIC_RELEASE);
	if(rts&&(undo=qca_restore_rts(q->hu.serdev,false))&&!r)r=undo;
	if(flow&&(undo=qca_restore_flow(q->hu.serdev,false))&&!r)r=undo;
	int close=serdev_device_close(q->hu.serdev);
	int power=qca_power_disable(q);
	return r?:close?:power;
}

static int qca_send(struct hci_dev*hdev,struct sk_buff*skb){
	struct qca_data*q=hci_get_drvdata(hdev);
	int r=mutex_lock(&q->tx_lock);
	if(r)return r;
	cancel_delayed_work(&q->idle_work);
	r=__atomic_load_n(&q->error,__ATOMIC_ACQUIRE);
	if(r)goto done;
	if(q->ibs&&!q->tx_awake){
		completion_reinit(&q->awake);
		for(unsigned retry=0;retry<3;retry++){
			if((r=qca_ibs_command(q,QCA_IBS_WAKE_IND)))goto done;
			r=wait_for_completion_timeout(&q->awake,100);
			if(!r)break;
			if(r!=ETIMEDOUT)goto done;
		}
		if(r)goto done;
		q->tx_awake=true;
	}
	uint8_t type=hci_skb_pkt_type(skb);
	if(!skb_headroom(skb)){r=ENOBUFS;goto done;}
	skb_push(skb,1);
	skb->data[0]=type;
	r=qca_write(q,skb->data,skb->len);
	if(!r){
		kfree_skb(skb);
		if(q->ibs)mod_delayed_work(q->wq,&q->idle_work,150);
	}
done:
	mutex_unlock(&q->tx_lock);
	if(r)qca_fault(q,r);
	return r;
}

#define QCA_PERI_TIMEOUT 2000U
#define QCA_PERI_PATCH_TIMEOUT 5000U
#define QCA_PERI_WAKE_RETRIES 10U
#define QCA_PERI_WAKE_TIMEOUT 10U

static bool peri_matches(const struct sk_buff*skb,unsigned kind,uint16_t opcode,uint8_t subcmd){
	const uint8_t*p=skb->data;
	if(p[QCA_PERI_EVT_KIND]!=kind)return false;
	/* The reset completion ends at the sub-command, without a subsystem byte. */
	if(kind==QCA_PERI_COMPLETE)
		return skb->len>QCA_PERI_CC_SUBCMD&&bt_get_le16(p+QCA_PERI_CC_OPCODE)==opcode&&
			p[QCA_PERI_CC_SUBCMD]==subcmd;
	if(kind==QCA_PERI_STATUS)
		return skb->len>=QCA_PERI_ST_OPCODE+2U&&bt_get_le16(p+QCA_PERI_ST_OPCODE)==opcode;
	return skb->len>QCA_PERI_NTF_SECOND&&p[QCA_PERI_EVT_CLASS]==QCA_PERI_NOTIFY_CLASS;
}

static int peri_wait(struct qca_data*q,unsigned kind,uint16_t opcode,uint8_t subcmd,
	uint64_t timeout,struct sk_buff**out){
	uint64_t start=timer_read_milliseconds();
	for(;;){
		struct sk_buff*skb=skb_dequeue(&q->peri_q);
		if(skb){
			if(peri_matches(skb,kind,opcode,subcmd)){
				*out=skb;
				return 0;
			}
			dev_debug(&q->hu.hdev->dev,"PERI event kind %u of %u bytes skipped",
				skb->data[QCA_PERI_EVT_KIND],skb->len);
			kfree_skb(skb);
			continue;
		}
		if(!__atomic_load_n(&q->running,__ATOMIC_ACQUIRE))return ENODEV;
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=timeout)return ETIMEDOUT;
		int r=wait_for_completion_timeout(&q->peri_event,timeout-elapsed);
		if(r)return r;
	}
}

/* param[0] is the sub-command. */
static int peri_command(struct qca_data*q,uint16_t opcode,const uint8_t*param,uint8_t plen,
	bool ack,struct sk_buff**out){
	uint8_t packet[QCA_PERI_CMD_HEADER+UINT8_MAX];
	struct sk_buff*skb=NULL;
	packet[0]=QCA_PERI_CMD_PKT;
	packet[1]=0;
	bt_put_le16(packet+2,opcode);
	packet[4]=plen;
	memcpy(packet+QCA_PERI_CMD_HEADER,param,plen);
	int r=qca_write(q,packet,QCA_PERI_CMD_HEADER+plen);
	if(r||!ack)return r;
	if((r=peri_wait(q,QCA_PERI_COMPLETE,opcode,param[0],QCA_PERI_TIMEOUT,&skb)))return r;
	if(out)*out=skb;
	else kfree_skb(skb);
	return 0;
}

/* Checks the status and, unless ss is negative, the echoed subsystem. */
static int peri_checked(struct qca_data*q,uint16_t opcode,const uint8_t*param,uint8_t plen,
	int ss,struct sk_buff**out){
	struct sk_buff*skb=NULL;
	int r=peri_command(q,opcode,param,plen,true,&skb);
	if(r)return r;
	const uint8_t*p=skb->data;
	if(p[QCA_PERI_CC_STATUS]||(ss>=0&&(skb->len<=QCA_PERI_CC_SS||p[QCA_PERI_CC_SS]!=ss))){
		dev_warn(&q->hu.hdev->dev,"PERI command %#x/%#x failed: status %#x",
			opcode,param[0],p[QCA_PERI_CC_STATUS]);
		kfree_skb(skb);
		return EPROTO;
	}
	if(out)*out=skb;
	else kfree_skb(skb);
	return 0;
}

static void peri_wake(struct qca_data*q){
	for(unsigned retry=0;retry<QCA_PERI_WAKE_RETRIES;retry++){
		completion_reinit(&q->awake);
		if(qca_ibs_command(q,QCA_IBS_WAKE_IND))return;
		if(!wait_for_completion_timeout(&q->awake,QCA_PERI_WAKE_TIMEOUT))return;
	}
}

static int peri_arbitrate(struct qca_data*q,uint8_t ss,uint8_t*state){
	const uint8_t param[]={QCA_PERI_ARBITRATE,ss,0};
	struct sk_buff*skb=NULL;
	int r=peri_command(q,QCA_PERI_EDL,param,sizeof(param),true,&skb);
	if(r)return r;
	*state=skb->data[QCA_PERI_CC_STATUS];
	if(skb->len<=QCA_PERI_CC_SS||skb->data[QCA_PERI_CC_SS]!=ss)r=EPROTO;
	kfree_skb(skb);
	return r;
}

/* ELF patches acknowledge only the last segment; NVMs acknowledge each one. */
static int peri_download(struct qca_data*q,const uint8_t*data,size_t size,uint8_t ss,bool ack_each){
	uint8_t param[QCA_PERI_TLV_HEADER+QCA_PERI_SEGMENT];
	size_t offset=0;
	while(offset<size){
		uint8_t n=(uint8_t)MIN(size-offset,QCA_PERI_SEGMENT);
		param[0]=QCA_PERI_TLV;
		param[1]=ss;
		param[2]=n;
		memcpy(param+QCA_PERI_TLV_HEADER,data+offset,n);
		offset+=n;
		uint8_t plen=QCA_PERI_TLV_HEADER+n;
		int r;
		if(ack_each||offset==size)r=peri_checked(q,QCA_PERI_EDL,param,plen,ss==QCA_PERI_SS?ss:-1,NULL);
		else r=peri_command(q,QCA_PERI_EDL,param,plen,false,NULL);
		if(r)return r;
	}
	return 0;
}

/* The notification carries a status and the patched subsystem. */
static int peri_wait_patched(struct qca_data*q,uint8_t ss){
	struct sk_buff*skb=NULL;
	int r=peri_wait(q,QCA_PERI_DONE,0,0,QCA_PERI_PATCH_TIMEOUT,&skb);
	if(r)return r;
	if(skb->data[QCA_PERI_NTF_FIRST]||skb->data[QCA_PERI_NTF_SECOND]!=ss)r=EPROTO;
	kfree_skb(skb);
	return r;
}

/* Nothing reaches the controller before the whole image is validated. */
static int peri_send_firmware(struct qca_data*q,const firmware*fw,uint8_t ss,bool nvm,uint8_t baud){
	if(!fw->size||fw->size>QCA_FIRMWARE_MAX_SIZE)return EFBIG;
	uint8_t*data=malloc(fw->size);
	if(!data)return ENOMEM;
	memcpy(data,fw->data,fw->size);
	struct qca_fw_config config={.type=nvm?TLV_TYPE_NVM:ELF_TYPE_PATCH,.user_baud_rate=baud};
	int r=qca_tlv_check_data(&config,data,fw->size);
	if(r)dev_warn(&q->hu.hdev->dev,"peripheral %s %s is malformed",nvm?"NVM":"patch",fw->name);
	if(!r)r=peri_download(q,data,fw->size,ss,nvm);
	free(data);
	return r;
}

/* The completion's subsystem byte holds the length of the big-endian id. */
static int peri_board_id(struct qca_data*q,uint16_t*id){
	const uint8_t param[]={QCA_PERI_BOARD_ID};
	struct sk_buff*skb=NULL;
	int r=peri_command(q,QCA_PERI_EDL,param,sizeof(param),true,&skb);
	if(r)return r;
	const uint8_t*p=skb->data;
	if(p[QCA_PERI_CC_STATUS]||skb->len<QCA_PERI_CC_DATA+QCA_PERI_BOARD_ID_SIZE||
		p[QCA_PERI_CC_SS]!=QCA_PERI_BOARD_ID_SIZE)r=EPROTO;
	else *id=(uint16_t)(p[QCA_PERI_CC_DATA]<<8|p[QCA_PERI_CC_DATA+1]);
	kfree_skb(skb);
	return r;
}

static int peri_patch(struct qca_data*q,struct qca_btsoc_version version,uint8_t baud){
	device*dev=&q->hu.hdev->dev;
	const firmware*fw=NULL;
	char name[64];
	uint16_t id=0;
	int r=qca_get_peri_firmware_name(name,sizeof(name),version,0,false);
	if(!r)r=qca_request_firmware(&fw,name,dev);
	if(r)return r;
	dev_info(dev,"loaded peripheral patch %s (%zu bytes)",fw->name,fw->size);
	r=peri_send_firmware(q,fw,QCA_PERI_SS,false,baud);
	release_firmware(fw);
	if(r)return r;
	if((r=peri_board_id(q,&id)))return r;
	if((r=qca_get_peri_firmware_name(name,sizeof(name),version,id,true)))return r;
	r=qca_request_firmware(&fw,name,dev);
	if(r&&firmware_missing(r)&&id&&!(r=qca_get_peri_firmware_name(name,sizeof(name),version,0,true)))
		r=qca_request_firmware(&fw,name,dev);
	if(r)return r;
	dev_info(dev,"loaded peripheral NVM %s (%zu bytes)",fw->name,fw->size);
	r=peri_send_firmware(q,fw,QCA_PERI_SS,true,baud);
	release_firmware(fw);
	if(r)return r;
	const uint8_t reset[]={QCA_PERI_RESET};
	if((r=peri_checked(q,QCA_PERI_GENERAL,reset,sizeof(reset),-1,NULL)))return r;
	return peri_wait_patched(q,QCA_PERI_SS);
}

static int peri_tmel(struct qca_data*q,struct qca_btsoc_version version){
	device*dev=&q->hu.hdev->dev;
	const firmware*fw=NULL;
	char name[64];
	uint8_t state;
	peri_wake(q);
	int r=peri_arbitrate(q,QCA_TMEL_SS,&state);
	if(r)return r;
	if(state==QCA_TMEL_ABSENT||state==QCA_TMEL_FOREIGN||state==QCA_PERI_PATCHED)return 0;
	if(state==QCA_PERI_PATCHING)return peri_wait_patched(q,QCA_TMEL_SS);
	if(state!=QCA_PERI_UNPATCHED)return EPROTO;
	const uint8_t getver[]={QCA_PERI_GETVER,QCA_TMEL_SS};
	if((r=peri_checked(q,QCA_PERI_EDL,getver,sizeof(getver),QCA_TMEL_SS,NULL)))return r;
	if((r=qca_get_tmel_firmware_name(name,sizeof(name),version)))return r;
	r=request_firmware_in(&fw,QCA_TMEL_FIRMWARE_DIR,name,dev);
	if(r)return r;
	dev_info(dev,"loaded TME-L patch %s (%zu bytes)",fw->name,fw->size);
	r=peri_send_firmware(q,fw,QCA_TMEL_SS,false,0);
	release_firmware(fw);
	return r?:peri_wait_patched(q,QCA_TMEL_SS);
}

/* An activated status means done; otherwise a notification follows. */
static int peri_activate(struct qca_data*q){
	const uint8_t param[]={QCA_PERI_ACTIVATE,QCA_PERI_BT_SS,QCA_PERI_ACTION_ACTIVATE};
	struct sk_buff*skb=NULL;
	int r=peri_command(q,QCA_PERI_GENERAL,param,sizeof(param),false,NULL);
	if(!r)r=peri_wait(q,QCA_PERI_STATUS,QCA_PERI_GENERAL,0,QCA_PERI_TIMEOUT,&skb);
	if(r)return r;
	bool done=skb->data[QCA_PERI_ST_RESULT]==QCA_PERI_PATCHED;
	kfree_skb(skb);
	if(done)return 0;
	if((r=peri_wait(q,QCA_PERI_ACTIVATED,0,0,QCA_PERI_PATCH_TIMEOUT,&skb)))return r;
	if(skb->data[QCA_PERI_NTF_FIRST]!=QCA_PERI_BT_SS||
		skb->data[QCA_PERI_NTF_SECOND]!=QCA_PERI_ACTION_ACTIVATE)r=EPROTO;
	kfree_skb(skb);
	return r;
}

/* Like the vendor HAL: patch the shared peripheral and TME-L, then activate BT. */
static int qca_peri_setup(struct qca_data*q,struct qca_btsoc_version version,uint8_t baud){
	device*dev=&q->hu.hdev->dev;
	const uint8_t getver[]={QCA_PERI_GETVER,QCA_PERI_SS};
	char name[64];
	uint8_t state;
	if(qca_get_peri_firmware_name(name,sizeof(name),version,0,false))return 0;
	peri_wake(q);
	int r=peri_checked(q,QCA_PERI_EDL,getver,sizeof(getver),QCA_PERI_SS,NULL);
	if(!r)r=peri_arbitrate(q,QCA_PERI_SS,&state);
	if(r)return r;
	dev_debug(dev,"peripheral arbitration state %#x",state);
	if(state==QCA_PERI_UNPATCHED)r=peri_patch(q,version,baud);
	else if(state==QCA_PERI_PATCHING)r=peri_wait_patched(q,QCA_PERI_SS);
	else if(state!=QCA_PERI_PATCHED)r=EPROTO;
	if(r)return r;
	if((r=peri_tmel(q,version)))
		dev_warn(dev,"TME-L patch failed: %s",strerror(r));
	if((r=peri_activate(q)))return r;
	dev_debug(dev,"peripheral subsystem patched and Bluetooth activated");
	return 0;
}

/* RTS holds the controller's reply back until the host runs at the new rate too. */
static int qca_change_speed(struct qca_data*q,const uint8_t*command,unsigned size,unsigned settle){
	struct serdev_device*serdev=q->hu.serdev;
	unsigned old_baud=q->hu.init_speed;
	bool changed=false;
	int r=serdev_device_set_rts(serdev,false);
	if(r)return r;
	if(!(r=serdev_device_set_flow_control(serdev,false)))r=qca_write(q,command,size);
	if(!r)r=serdev_device_wait_until_sent(serdev,QCA_TX_TIMEOUT);
	if(!r&&settle)msleep(settle);
	if(!r){r=qca_host_set_baudrate(q,q->hu.oper_speed);changed=!r;}
	int undo=qca_restore_flow(serdev,true);
	if(!r)r=undo;
	undo=qca_restore_rts(serdev,true);
	if(!r)r=undo;
	if(r&&changed){
		undo=qca_host_set_baudrate(q,old_baud);
		if(undo)r=undo;
	}
	return r;
}

static int qca_set_speed(struct qca_data*q,uint8_t baud){
	const uint8_t command[]={HCI_COMMAND_PKT,0x48,0xfc,1,baud};
	return qca_change_speed(q,command,sizeof(command),10);
}

/* The peripheral subsystem answers this command at the rate it selects. */
static int peri_set_baudrate(struct qca_data*q,uint8_t baud){
	const uint8_t command[]={QCA_PERI_CMD_PKT,0,QCA_PERI_GENERAL&0xffU,QCA_PERI_GENERAL>>8,2,QCA_PERI_SET_BAUD,baud};
	struct sk_buff*skb=NULL;
	peri_wake(q);
	int r=qca_change_speed(q,command,sizeof(command),0);
	if(r)return r;
	r=peri_wait(q,QCA_PERI_COMPLETE,QCA_PERI_GENERAL,QCA_PERI_SET_BAUD,QCA_PERI_TIMEOUT,&skb);
	if(r)return __atomic_load_n(&q->error,__ATOMIC_ACQUIRE)?:r;
	/* Unlike the other completions, this one reports success as 1. */
	uint8_t status=skb->data[QCA_PERI_CC_STATUS];
	kfree_skb(skb);
	if(status!=QCA_PERI_BAUD_SET){
		dev_warn(&q->hu.hdev->dev,"peripheral baud rate %#x refused: status %#x",baud,status);
		r=EPROTO;
	}
	return r;
}

static int qca_power_pulse(struct qca_data*q,bool on){
	uint8_t pulse=on?0xfc:0xc0;
	unsigned old_baud=q->hu.init_speed;
	bool changed=false;
	int r=qca_host_set_baudrate(q,on?old_baud:2400);
	if(r)return r;
	if((r=serdev_device_set_flow_control(q->hu.serdev,false)))goto restore;
	r=qca_write(q,&pulse,1);
	if(!r)r=serdev_device_wait_until_sent(q->hu.serdev,QCA_TX_TIMEOUT);
	if(!r&&!on)msleep(5);
	if(!r&&on)msleep(100);
restore:
	if(!r&&on){r=qca_host_set_baudrate(q,old_baud);changed=!r;}
	int undo=qca_restore_flow(q->hu.serdev,true);
	if(!r)r=undo;
	if(r&&(changed||!on)){
		undo=qca_host_set_baudrate(q,old_baud);
		if(undo)r=undo;
	}
	return r;
}

static int qca_setup(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	struct qca_btsoc_version version;
	uint8_t baud=qca_get_baudrate_value(q->hu.oper_speed);
	int r;
	if(q->soc->power_pulse&&(r=qca_power_pulse(q,false)))return r;
	if(q->enable&&(q->type==QCA_WCN3950||q->type==QCA_WCN3988||
		q->type==QCA_WCN3990||q->type==QCA_WCN3991||q->type==QCA_WCN3998||
		q->type==QCA_WCN6750||q->type==QCA_WCN6855||q->type==QCA_WCN7850||
		q->type==QCA_WCN7860)){
		if((r=gpiod_set_value(q->enable,false)))return r;
		msleep(50);
		if((r=gpiod_set_value(q->enable,true)))return r;
		msleep(50);
	}
	if(q->swctrl)(void)gpiod_get_value(q->swctrl);
	if(q->soc->power_pulse&&(r=qca_power_pulse(q,true)))return r;
	if(q->soc->power_pulse){
		if((r=serdev_device_close(q->hu.serdev)))return r;
		if((r=serdev_device_open(q->hu.serdev)))return r;
		if((r=serdev_device_set_flow_control(q->hu.serdev,false)))return r;
	}
	r=qca_read_soc_version_for_type(hdev,&version,q->type);
	if(r)return r;
	if(q->soc->peripheral_baud&&(r=peri_set_baudrate(q,baud)))return r;
	if((r=qca_set_speed(q,baud)))return r;
	/* Before this existed the controller ran without it, so keep going. */
	if(q->type==QCA_WCN7860&&(r=qca_peri_setup(q,version,baud)))
		dev_warn(&hdev->dev,"peripheral bring-up failed: %s",strerror(r));
	r=qca_uart_setup(hdev,baud,q->type,version,q->nvm,q->patch,q->overrides,q->overrides_size);
	if(r)return r;
	q->ibs=true;
	q->tx_awake=false;
	return 0;
}

struct hci_dev*qca_serdev_register(struct serdev_device*serdev,struct pwrseq_desc*power,
	enum qca_btsoc_type type,unsigned speed,const char*nvm,const char*patch,
	const uint8_t*overrides,size_t overrides_size,
	struct qca_power_resources*resources){
	struct hci_dev*hdev=NULL;
	struct qca_data*q=NULL;
	const struct qca_btsoc_data*soc=qca_btsoc_get_data(type);
	int r=EINVAL;
	if(!serdev||!soc||!qca_get_baudrate_value(speed)||(!power&&!resources)){errno=EINVAL;return NULL;}
	if(serdev->opened||serdev_device_get_drvdata(serdev)){errno=EBUSY;return NULL;}
	r=ENOMEM;
	if(!(q=zalloc(sizeof(*q)))||!(hdev=hci_alloc_dev()))goto fail;
	if(nvm&&!(q->nvm=strdup(nvm)))goto fail;
	if(patch&&!(q->patch=strdup(patch)))goto fail;
	q->hu=(struct hci_uart){.hdev=hdev,.serdev=serdev,.init_speed=115200,.oper_speed=speed};
	q->hu.rx.unknown=qca_unknown;
	q->power=power;q->soc=soc;q->type=type;
	q->overrides=overrides;
	q->overrides_size=overrides_size;
	if(resources){
		q->owned_resources=*resources;
		if(!resources->owned){errno=EINVAL;goto fail;}
		q->enable=resources->enable;q->swctrl=resources->swctrl;
		q->supply_count=MIN(resources->supply_count,QCA_MAX_SUPPLIES);
		for(unsigned i=0;i<q->supply_count;i++)q->supplies[i]=resources->supplies[i];
	}
	mutex_init(&q->tx_lock,"qca-transmit");
	mutex_init(&q->wire_lock,"qca-wire");
	completion_init(&q->awake,"qca-wake");
	completion_init(&q->peri_event,"qca-peri");
	skb_queue_head_init(&q->peri_q);
	INIT_WORK(&q->wake_work,qca_wake_work);
	INIT_DELAYED_WORK(&q->idle_work,qca_idle_work);
	if(!(q->wq=alloc_ordered_workqueue("qca-ibs",0)))goto fail;
	hdev->dev.parent=&serdev->dev;
	hdev->open=qca_open;hdev->close=qca_close;hdev->send=qca_send;hdev->setup=qca_setup;
	hdev->set_bdaddr=qca_set_bdaddr;
	hdev->recv_vendor=qca_vendor_event;
	hci_set_drvdata(hdev,q);
	serdev_device_set_drvdata(serdev,q);
	serdev_device_set_client_ops(serdev,&qca_serdev_ops);
	if(qca_test_registration_failure){
		qca_test_registration_failure=false;
		r=EIO;
		goto fail;
	}
	if(!(r=hci_register_dev(hdev))){
		if(resources){
			resources->enable=resources->swctrl=NULL;
			memzero(resources->supplies,sizeof(resources->supplies));
			resources->supply_count=0;
			resources->owned=false;
		}
		return hdev;
	}
fail:
	if(q&&serdev_device_get_drvdata(serdev)==q){
		serdev_device_set_drvdata(serdev,NULL);
		serdev_device_set_client_ops(serdev,NULL);
	}
	if(q){
		if(!q->power&&q->power_on)qca_disable_direct_power(q);
		q->owned_resources.owned=false;
		if(q->wq)destroy_workqueue(q->wq);
		free(q->nvm);free(q->patch);free(q);
	}
	hci_free_dev(hdev);
	errno=r;
	return NULL;
}

int qca_serdev_unregister(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	int r;
	if(!q->power&&!hdev->opened&&q->power_on&&
		(r=qca_disable_direct_power(q)))return r;
	if((r=hci_unregister_dev(hdev)))return r;
	destroy_workqueue(q->wq);
	qca_release_resources(&q->owned_resources);
	serdev_device_set_drvdata(q->hu.serdev,NULL);
	serdev_device_set_client_ops(q->hu.serdev,NULL);
	skb_queue_purge(&q->peri_q);
	free(q->nvm);free(q->patch);free(q);
	hci_free_dev(hdev);
	return 0;
}

/* Machine NVM overrides whose node names a compatible of this device. */
static const uint8_t*qca_machine_overrides(device*dev,size_t*size){
	const void*machine=machine_description();
	int node=machine_description_node("/bluetooth");
	int length=0;
	bool match=false;
	*size=0;
	if(node<0)return NULL;
	const char*list=fdt_getprop(machine,node,"compatible",&length);
	for(int at=0;list&&at<length;at+=(int)strlen(list+at)+1)
		if(of_is_compatible(&dev->of,list+at))match=true;
	if(!match)return NULL;
	const uint8_t*records=fdt_getprop(machine,node,"qcom,nvm-overrides",&length);
	if(!records||length<=0)return NULL;
	*size=(size_t)length;
	return records;
}

static int qca_probe(device*dev){
	struct qca_device*d=dev->data;
	int type=qca_type_from_node(dev);
	const struct qca_btsoc_data*soc=qca_btsoc_get_data(type);
	unsigned speed=3200000;
	char*nvm=of_read_string(&dev->of,"firmware-name",NULL);
	char*patch=of_read_string_index(&dev->of,"firmware-name",1,NULL);
	if(!patch)patch=of_read_string(&dev->of,"qcom,rampatch-name",NULL);
	unsigned configured;
	if(!of_read_u32(&dev->of,"max-speed",&configured))speed=configured;
	int r=EINVAL;
	if(type==ENODEV||!soc||!qca_get_baudrate_value(speed)){
		r=ENODEV;
		goto done;
	}
	if((r=pinctrl_apply_default(dev)))goto done;
	d->resources.power=pwrseq_get(dev,"bluetooth");
	if(!d->resources.power){
		int power_error=errno;
		if(!qca_has_direct_binding(dev,soc)){r=power_error;goto done;}
		errno=0;
		if((r=qca_get_direct_resources(dev,type,&d->resources)))goto done;
	}
	if(of_is_compatible(&dev->of,"qcom,peach-bt")){
		int node=qca_legacy_controller(of_node_get_fdt(&dev->of));
		if(node<0){r=ENODEV;goto fail_resources;}
		of_node controller={.fdt=dev->of.fdt,.node=node};
		d->serdev=serdev_device_get_from_node(dev,&controller);
	}else d->serdev=serdev_device_get(dev);
	if(!d->serdev){r=errno;goto fail_resources;}
	size_t overrides_size;
	const uint8_t*overrides=qca_machine_overrides(dev,&overrides_size);
	d->hdev=qca_serdev_register(d->serdev,d->resources.power,type,speed,nvm,patch,
		overrides,overrides_size,d->resources.power?NULL:&d->resources);
	if(d->hdev){r=0;goto done;}
	r=errno;
	serdev_device_put(d->serdev);d->serdev=NULL;
fail_resources:
	if(d->resources.power){pwrseq_put(d->resources.power);d->resources.power=NULL;}
	qca_release_resources(&d->resources);
done:
	free(nvm);free(patch);
	return r;
}

static int qca_remove(device*dev){
	struct qca_device*d=dev->data;
	int r;
	if(d->hdev){
		if((r=qca_serdev_unregister(d->hdev)))return r;
		d->hdev=NULL;
	}
	if(d->serdev){
		if((r=serdev_device_put(d->serdev)))return r;
		d->serdev=NULL;
	}
	if(d->resources.power){
		if((r=pwrseq_put(d->resources.power)))return r;
		d->resources.power=NULL;
	}
	qca_release_resources(&d->resources);
	return 0;
}

static const of_match qca_matches[]={
	{"qcom,wcn3950-bt",&qca_btsoc_data[QCA_WCN3950]},
	{"qcom,wcn3988-bt",&qca_btsoc_data[QCA_WCN3988]},
	{"qcom,wcn3990-bt",&qca_btsoc_data[QCA_WCN3990]},
	{"qcom,wcn3991-bt",&qca_btsoc_data[QCA_WCN3991]},
	{"qcom,wcn3998-bt",&qca_btsoc_data[QCA_WCN3998]},
	{"qcom,wcn6750-bt",&qca_btsoc_data[QCA_WCN6750]},
	{"qcom,wcn6855-bt",&qca_btsoc_data[QCA_WCN6855]},
	{"qcom,wcn7860-bt",&qca_btsoc_data[QCA_WCN7860]},
	{"qcom,wcn7850-bt",&qca_btsoc_data[QCA_WCN7850]},
	{"qcom,peach-bt",NULL},
	{NULL,NULL},
};

static driver qca_driver={
	.id="hci-qca",.name="Qualcomm Bluetooth UART",.type=DRIVER_GENERIC,
	.data_size=sizeof(struct qca_device),.of=(of_match*)qca_matches,
	.probe=qca_probe,.remove=qca_remove,
#if defined(CONFIG_QCOM_SOC) && CONFIG_QCOM_SOC
	/* A bound driver without ACPI ops hides the description-only one. */
	.acpi=&qcom_bluetooth_acpi,
#endif
};
REGISTER_DRIVER(qca_driver);
