/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "hci-qca"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/bluetooth/hci_qca.h>
#include<kernel/core/of.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/time/timer.h>
#if IS_ENABLED(QCOM_SOC)
#include<kernel/soc/qcom/acpi.h>
#endif

#define QCA_TX_TIMEOUT 1000U

struct qca_data{
	struct hci_uart hu;
	struct pwrseq_desc*power;
	enum qca_btsoc_type type;
	char*nvm,*patch;
	mutex tx_lock,wire_lock;
	completion awake;
	workqueue*wq;
	work_struct wake_work;
	delayed_work idle_work;
	bool running,ibs,tx_awake,peri_status;
	int error;
};

struct qca_device{
	struct serdev_device*serdev;
	struct pwrseq_desc*power;
	struct hci_dev*hdev;
};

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
	struct qca_data*q=hci_get_drvdata(hdev);
	(void)type;
	return __atomic_exchange_n(&q->peri_status,false,__ATOMIC_ACQ_REL)?0:EPROTO;
}

static const struct h4_recv_pkt qca_recv_pkts[]={
	{HCI_EVENT_PKT,2,1,1,257,NULL},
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
	while((bt=fdt_node_offset_by_compatible(tree,bt,"qcom,peach-bt"))>=0)
		if(fdt_is_enabled(tree,bt))count++;
	if(count!=1)return -FDT_ERR_NOTFOUND;
	const char*alias=fdt_get_alias(tree,"hsuart0");
	int node=alias?fdt_path_offset(tree,alias):-1;
	uint32_t wake;
	if(node<0||!fdt_is_enabled(tree,node)||fdt_node_check_compatible(tree,node,"qcom,msm-geni-serial-hs")||
		fdt_getprop_u32(tree,node,"qcom,wakeup-byte",0,&wake)||wake!=QCA_IBS_WAKE_IND)return -FDT_ERR_NOTFOUND;
	return node;
}

bool qca_serdev_has_controller(device*host){
	fdt tree=host?of_node_get_fdt(&host->of):NULL;
	return tree&&qca_legacy_controller(tree)==host->of.node;
}

static int qca_host_set_baudrate(struct qca_data*q,unsigned speed){
	unsigned actual=serdev_device_set_baudrate(q->hu.serdev,speed);
	if(!actual)return errno?:EIO;
	unsigned diff=actual>speed?actual-speed:speed-actual;
	return (uint64_t)diff*100>2U*(uint64_t)speed?ERANGE:0;
}

static int qca_close(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	__atomic_store_n(&q->running,false,__ATOMIC_RELEASE);
	complete_all(&q->awake);
	int r=serdev_device_close(q->hu.serdev);
	cancel_delayed_work_sync(&q->idle_work);
	cancel_work_sync(&q->wake_work);
	if(r)return r;
	h4_recv_reset(&q->hu.rx);
	q->ibs=q->tx_awake=false;
	__atomic_store_n(&q->peri_status,false,__ATOMIC_RELEASE);
	return pwrseq_disable(q->power);
}

static int qca_open(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	int r;
	__atomic_store_n(&q->error,0,__ATOMIC_RELEASE);
	if((r=pwrseq_enable(q->power)))return r;
	if((r=serdev_device_open(q->hu.serdev))){
		(void)pwrseq_disable(q->power);
		return r;
	}
	__atomic_store_n(&q->running,true,__ATOMIC_RELEASE);
	if((r=qca_host_set_baudrate(q,q->hu.init_speed)))return r;
	if((r=serdev_device_set_flow_control(q->hu.serdev,true)))return r;
	if((r=serdev_device_set_rts(q->hu.serdev,true)))return r;
	return 0;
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

static int peri_set_baudrate(struct qca_data*q,uint8_t baud){
	uint8_t command[]={0x31,0,0xf1,0xff,2,2,baud};
	__atomic_store_n(&q->peri_status,true,__ATOMIC_RELEASE);
	int r=qca_ibs_command(q,QCA_IBS_WAKE_IND);
	if(!r){
		msleep(10);
		r=qca_write(q,command,sizeof(command));
	}
	if(!r)r=serdev_device_wait_until_sent(q->hu.serdev,QCA_TX_TIMEOUT);
	if(!r)msleep(100);
	__atomic_store_n(&q->peri_status,false,__ATOMIC_RELEASE);
	return r?:__atomic_load_n(&q->error,__ATOMIC_ACQUIRE);
}

static int qca_set_speed(struct qca_data*q,uint8_t baud){
	struct serdev_device*serdev=q->hu.serdev;
	uint8_t command[]={HCI_COMMAND_PKT,0x48,0xfc,1,baud};
	int r=serdev_device_set_rts(serdev,false);
	if(r)return r;
	if(!(r=serdev_device_set_flow_control(serdev,false)))r=qca_write(q,command,sizeof(command));
	if(!r)r=serdev_device_wait_until_sent(serdev,QCA_TX_TIMEOUT);
	if(!r){msleep(10);r=qca_host_set_baudrate(q,q->hu.oper_speed);}
	int undo=serdev_device_set_flow_control(serdev,true);
	if(!r)r=undo;
	undo=serdev_device_set_rts(serdev,true);
	return r?:undo;
}

static int qca_setup(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	struct qca_btsoc_version version;
	uint8_t baud=qca_get_baudrate_value(q->hu.oper_speed);
	int r=qca_read_soc_version(hdev,&version);
	if(r)return r;
	if(q->type==QCA_WCN7860&&(r=peri_set_baudrate(q,baud)))return r;
	if((r=qca_set_speed(q,baud)))return r;
	if((r=qca_uart_setup(hdev,baud,q->type,version,q->nvm,q->patch)))return r;
	q->ibs=true;
	q->tx_awake=false;
	return 0;
}

struct hci_dev*qca_serdev_register(struct serdev_device*serdev,struct pwrseq_desc*power,
	enum qca_btsoc_type type,unsigned speed,const char*nvm,const char*patch){
	struct hci_dev*hdev=NULL;
	struct qca_data*q=NULL;
	int r=EINVAL;
	if(!serdev||!power||!qca_get_baudrate_value(speed)||
		(type!=QCA_WCN7850&&type!=QCA_WCN7860)){errno=EINVAL;return NULL;}
	if(serdev->opened||serdev_device_get_drvdata(serdev)){errno=EBUSY;return NULL;}
	r=ENOMEM;
	if(!(q=zalloc(sizeof(*q)))||!(hdev=hci_alloc_dev()))goto fail;
	if(nvm&&!(q->nvm=strdup(nvm)))goto fail;
	if(patch&&!(q->patch=strdup(patch)))goto fail;
	q->hu=(struct hci_uart){.hdev=hdev,.serdev=serdev,.init_speed=115200,.oper_speed=speed};
	q->hu.rx.unknown=qca_unknown;
	q->power=power;q->type=type;
	mutex_init(&q->tx_lock,"qca-transmit");
	mutex_init(&q->wire_lock,"qca-wire");
	completion_init(&q->awake,"qca-wake");
	INIT_WORK(&q->wake_work,qca_wake_work);
	INIT_DELAYED_WORK(&q->idle_work,qca_idle_work);
	if(!(q->wq=alloc_ordered_workqueue("qca-ibs",0)))goto fail;
	hdev->dev.parent=&serdev->dev;
	hdev->open=qca_open;hdev->close=qca_close;hdev->send=qca_send;hdev->setup=qca_setup;
	hdev->set_bdaddr=qca_set_bdaddr;
	hci_set_drvdata(hdev,q);
	serdev_device_set_drvdata(serdev,q);
	serdev_device_set_client_ops(serdev,&qca_serdev_ops);
	if(!(r=hci_register_dev(hdev)))return hdev;
fail:
	if(q&&serdev_device_get_drvdata(serdev)==q){
		serdev_device_set_drvdata(serdev,NULL);
		serdev_device_set_client_ops(serdev,NULL);
	}
	if(q){
		if(q->wq)destroy_workqueue(q->wq);
		free(q->nvm);free(q->patch);free(q);
	}
	hci_free_dev(hdev);
	errno=r;
	return NULL;
}

int qca_serdev_unregister(struct hci_dev*hdev){
	struct qca_data*q=hci_get_drvdata(hdev);
	int r=hci_unregister_dev(hdev);
	if(r)return r;
	destroy_workqueue(q->wq);
	serdev_device_set_drvdata(q->hu.serdev,NULL);
	serdev_device_set_client_ops(q->hu.serdev,NULL);
	free(q->nvm);free(q->patch);free(q);
	hci_free_dev(hdev);
	return 0;
}

static int qca_probe(device*dev){
	struct qca_device*d=dev->data;
	unsigned speed=3200000;
	char*nvm=of_read_string(&dev->of,"firmware-name",NULL);
	char*patch=of_read_string_index(&dev->of,"firmware-name",1,NULL);
	if(!patch)patch=of_read_string(&dev->of,"qcom,rampatch-name",NULL);
	unsigned configured;
	if(!of_read_u32(&dev->of,"max-speed",&configured))speed=configured;
	int r=EINVAL;
	if(!qca_get_baudrate_value(speed))goto done;
	if((r=pinctrl_apply_default(dev)))goto done;
	d->power=pwrseq_get(dev,"bluetooth");
	if(!d->power){r=errno;goto done;}
	if(of_is_compatible(&dev->of,"qcom,peach-bt")){
		int node=qca_legacy_controller(of_node_get_fdt(&dev->of));
		if(node<0){r=ENODEV;pwrseq_put(d->power);d->power=NULL;goto done;}
		of_node controller={.fdt=dev->of.fdt,.node=node};
		d->serdev=serdev_device_get_from_node(dev,&controller);
	}else d->serdev=serdev_device_get(dev);
	if(!d->serdev){r=errno;pwrseq_put(d->power);d->power=NULL;goto done;}
	enum qca_btsoc_type type=of_is_compatible(&dev->of,"qcom,wcn7850-bt")?QCA_WCN7850:QCA_WCN7860;
	d->hdev=qca_serdev_register(d->serdev,d->power,type,speed,nvm,patch);
	if(d->hdev){r=0;goto done;}
	r=errno;
	serdev_device_put(d->serdev);d->serdev=NULL;
	pwrseq_put(d->power);d->power=NULL;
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
	if(d->power){
		if((r=pwrseq_put(d->power)))return r;
		d->power=NULL;
	}
	return 0;
}

static const of_match qca_matches[]={
	{"qcom,wcn7860-bt",NULL},
	{"qcom,wcn7850-bt",NULL},
	{"qcom,peach-bt",NULL},
	{NULL,NULL},
};

static driver qca_driver={
	.id="hci-qca",.name="Qualcomm Bluetooth UART",.type=DRIVER_GENERIC,
	.data_size=sizeof(struct qca_device),.of=(of_match*)qca_matches,
	.probe=qca_probe,.remove=qca_remove,
#if IS_ENABLED(QCOM_SOC)
	/* A bound driver without ACPI ops hides the description-only one. */
	.acpi=&qcom_bluetooth_acpi,
#endif
};
REGISTER_DRIVER(qca_driver);
