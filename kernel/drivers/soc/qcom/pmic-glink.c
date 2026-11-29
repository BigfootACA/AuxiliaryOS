/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC GLINK transport core, adapted from Linux pmic_glink.c. */

#define TAG "qcom-pmic-glink"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/task/sync.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/usb/typec.h>
#include<kernel/soc/qcom/pmic-glink.h>

#define PMIC_GLINK_ADSP_CHANNEL  "PMIC_RTR_ADSP_APPS"
#define PMIC_GLINK_SOCCP_CHANNEL "PMIC_RTR_SOCCP_APPS"
#define PMIC_GLINK_SEND_TIMEOUT_MS 5000U

typedef struct pmic_glink_rpmsg_link pmic_glink_rpmsg_link;

struct qcom_pmic_glink_client{
	list node;
	qcom_pmic_glink*glink;
	uint32_t owner;
	qcom_pmic_glink_rx_callback receive;
	qcom_pmic_glink_state_callback state;
	void*private;
	bool registered;
};

struct qcom_pmic_glink{
	device*dev;
	const char*channel_name;
	mutex endpoint_lock;
	mutex client_lock;
	rpmsg_endpoint*endpoint;
	list*clients;
	qcom_pmic_glink_altmode*altmode;
	qcom_pmic_glink_ucsi*ucsi;
	qcom_pmic_glink_mca*mca;
	qcom_pmic_glink_battmgr*battmgr;
	pmic_glink_rpmsg_link*link;
	qcom_pmic_glink*next;
	bool online;
	bool registered;
	bool stopping;
};

struct pmic_glink_rpmsg_link{
	rpmsg_device*rpdev;
	qcom_pmic_glink*glink;
	pmic_glink_rpmsg_link*next;
};

static mutex pmic_glink_global_lock=mutex_initiator("pmic-glink-global");
static qcom_pmic_glink*pmic_glink_devices;
static pmic_glink_rpmsg_link*pmic_glink_links;

static bool pmic_glink_channel_matches(
	const qcom_pmic_glink*glink,const rpmsg_device*rpdev
){
	return glink&&rpdev&&glink->channel_name&&
		strncmp(glink->channel_name,rpdev->id.name,RPMSG_NAME_SIZE)==0;
}

static void pmic_glink_notify_state(qcom_pmic_glink*glink,bool online){
	list*entry;
	if(!glink)return;
	if(mutex_lock_uninterruptible(&glink->client_lock)!=0)return;
	if(glink->online==online){
		mutex_unlock(&glink->client_lock);
		return;
	}
	glink->online=online;
	for(entry=glink->clients;entry;entry=entry->next){
		qcom_pmic_glink_client*client=container_of(entry,qcom_pmic_glink_client,node);
		if(client->registered&&client->state)
			client->state(online,client->private);
	}
	mutex_unlock(&glink->client_lock);
}

static void pmic_glink_detach_locked(pmic_glink_rpmsg_link*link){
	qcom_pmic_glink*glink;
	if(!link||!(glink=link->glink))return;
	if(mutex_lock_uninterruptible(&glink->endpoint_lock)==0){
		glink->endpoint=NULL;
		mutex_unlock(&glink->endpoint_lock);
	}
	link->glink=NULL;
	glink->link=NULL;
	pmic_glink_notify_state(glink,false);
}

static void pmic_glink_attach_locked(
	qcom_pmic_glink*glink,pmic_glink_rpmsg_link*link
){
	if(
		!glink||!link||glink->link||link->glink||
		__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE)||!pmic_glink_channel_matches(glink,link->rpdev)
	)return;
	if(mutex_lock_uninterruptible(&glink->endpoint_lock)!=0)return;
	glink->endpoint=link->rpdev->endpoint;
	mutex_unlock(&glink->endpoint_lock);
	glink->link=link;
	link->glink=glink;
	pmic_glink_notify_state(glink,true);
}

static void pmic_glink_match_locked(void){
	qcom_pmic_glink*glink;
	pmic_glink_rpmsg_link*link;
	for(glink=pmic_glink_devices;glink;glink=glink->next){
		if(glink->link||!glink->registered||__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE))continue;
		for(link=pmic_glink_links;link;link=link->next)
			if(!link->glink&&pmic_glink_channel_matches(glink,link->rpdev)){
				pmic_glink_attach_locked(glink,link);
				break;
			}
	}
}

qcom_pmic_glink_client*qcom_pmic_glink_client_register(
	qcom_pmic_glink*glink,uint32_t owner,qcom_pmic_glink_rx_callback receive,
	qcom_pmic_glink_state_callback state,void*private
){
	qcom_pmic_glink_client*client;
	bool online;
	int r;
	if(unlikely(!glink||!owner||(!receive&&!state)||__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE)))
		return PSETERR(EINVAL);
	if(!(client=zalloc(sizeof(*client))))return NULL;
	client->glink=glink;
	client->owner=owner;
	client->receive=receive;
	client->state=state;
	client->private=private;
	if(mutex_lock_uninterruptible(&glink->client_lock)!=0){
		free(client);
		return NULL;
	}
	if(__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE)){
		mutex_unlock(&glink->client_lock);
		free(client);
		return PSETERR(ENODEV);
	}
	client->registered=true;
	if((r=list_obj_insert(&glink->clients,&client->node))!=0){
		client->registered=false;
		mutex_unlock(&glink->client_lock);
		free(client);
		errno=r;
		return NULL;
	}
	online=glink->online;
	if(state)state(online,private);
	mutex_unlock(&glink->client_lock);
	errno=0;
	return client;
}

int qcom_pmic_glink_client_unregister(qcom_pmic_glink_client*client){
	qcom_pmic_glink*glink;
	int r;
	if(unlikely(!client||!(glink=client->glink)))return EINVAL;
	if((r=mutex_lock_uninterruptible(&glink->client_lock))!=0)return r;
	if(!client->registered){
		mutex_unlock(&glink->client_lock);
		return ENOENT;
	}
	if((r=list_obj_strip(&glink->clients,&client->node))!=0){
		mutex_unlock(&glink->client_lock);
		return errno?:ENOENT;
	}
	client->registered=false;
	client->glink=NULL;
	mutex_unlock(&glink->client_lock);
	free(client);
	return 0;
}

int qcom_pmic_glink_send(
	qcom_pmic_glink_client*client,const void*data,size_t length
){
	const qcom_pmic_glink_header*header=data;
	qcom_pmic_glink*glink;
	uint64_t deadline=0;
	unsigned attempts=0;
	int r;
	if(unlikely(!client||!(glink=client->glink)||!data||length<sizeof(*header)))return EINVAL;
	if(qcom_pmic_glink_le32_to_cpu(header->owner)!=client->owner)return EPERM;
	if((r=mutex_lock(&glink->endpoint_lock))!=0)return r;
	if(__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE)||!glink->endpoint){
		r=ENOTCONN;
		goto out;
	}
	if(timer_is_initialized()){
		uint64_t now=timer_read_milliseconds();
		deadline=now>UINT64_MAX-PMIC_GLINK_SEND_TIMEOUT_MS?UINT64_MAX:now+PMIC_GLINK_SEND_TIMEOUT_MS;
	}
	for(;;){
		r=rpmsg_send(glink->endpoint,data,length);
		if(r!=EAGAIN)break;
		attempts++;
		if(attempts>=PMIC_GLINK_SEND_TIMEOUT_MS/2U||(deadline&&timer_read_milliseconds()>=deadline)){
			r=ETIMEDOUT;
			break;
		}
		task_msleep(2);
	}
out:
	mutex_unlock(&glink->endpoint_lock);
	return r;
}

static void pmic_glink_dispatch(
	qcom_pmic_glink*glink,const void*data,size_t length
){
	const qcom_pmic_glink_header*header=data;
	uint32_t owner;
	list*entry;
	if(length<sizeof(*header)){
		dev_warn(glink->dev,"ignoring truncated PMIC GLINK message");
		return;
	}
	owner=qcom_pmic_glink_le32_to_cpu(header->owner);
	if(mutex_lock_uninterruptible(&glink->client_lock)!=0)return;
	for(entry=glink->clients;entry;entry=entry->next){
		qcom_pmic_glink_client*client=container_of(entry,qcom_pmic_glink_client,node);
		if(client->registered&&client->owner==owner&&client->receive)
			client->receive(data,length,client->private);
	}
	mutex_unlock(&glink->client_lock);
}

static int pmic_glink_rpmsg_callback(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,uint32_t source
){
	pmic_glink_rpmsg_link*link;
	(void)private;
	(void)source;
	if(unlikely(!rpdev||!data))return EINVAL;
	if(mutex_lock_uninterruptible(&pmic_glink_global_lock)!=0)return EBUSY;
	for(link=pmic_glink_links;link&&link->rpdev!=rpdev;link=link->next);
	if(link&&link->glink&&!__atomic_load_n(&link->glink->stopping,__ATOMIC_ACQUIRE))
		pmic_glink_dispatch(link->glink,data,length);
	mutex_unlock(&pmic_glink_global_lock);
	return 0;
}

static int pmic_glink_rpmsg_probe(rpmsg_device*rpdev){
	pmic_glink_rpmsg_link*link;
	if(unlikely(!rpdev||!rpdev->endpoint))return EINVAL;
	if(!(link=zalloc(sizeof(*link))))return ENOMEM;
	link->rpdev=rpdev;
	if(mutex_lock_uninterruptible(&pmic_glink_global_lock)!=0){
		free(link);
		return EBUSY;
	}
	for(pmic_glink_rpmsg_link*entry=pmic_glink_links;entry;entry=entry->next)if(entry->rpdev==rpdev){
		mutex_unlock(&pmic_glink_global_lock);
		free(link);
		return EEXIST;
	}
	link->next=pmic_glink_links;
	pmic_glink_links=link;
	pmic_glink_match_locked();
	mutex_unlock(&pmic_glink_global_lock);
	return 0;
}

static void pmic_glink_rpmsg_remove(rpmsg_device*rpdev){
	pmic_glink_rpmsg_link**at,*link;
	if(!rpdev||mutex_lock_uninterruptible(&pmic_glink_global_lock)!=0)return;
	for(at=&pmic_glink_links;*at&&(*at)->rpdev!=rpdev;at=&(*at)->next);
	if(!(link=*at)){
		mutex_unlock(&pmic_glink_global_lock);
		return;
	}
	*at=link->next;
	link->next=NULL;
	pmic_glink_detach_locked(link);
	mutex_unlock(&pmic_glink_global_lock);
	free(link);
}

static const rpmsg_device_id pmic_glink_rpmsg_ids[]={
	{PMIC_GLINK_ADSP_CHANNEL},
	{PMIC_GLINK_SOCCP_CHANNEL},
	{{0}},
};

static rpmsg_driver pmic_glink_rpmsg_driver={
	.name="qcom-pmic-glink",
	.id_table=pmic_glink_rpmsg_ids,
	.probe=pmic_glink_rpmsg_probe,
	.remove=pmic_glink_rpmsg_remove,
	.callback=pmic_glink_rpmsg_callback,
};

static bool pmic_glink_has_child(device*dev,const char*compatible){
	fdt tree=of_node_get_fdt(&dev->of);
	int child;
	if(!tree)return false;
	fdt_for_each_subnode(child,tree,dev->of.node)
		if(fdt_is_enabled(tree,child)&&!fdt_node_check_compatible(tree,child,compatible))return true;
	return false;
}

static bool pmic_glink_is_ucsi(fdt tree,int node){
	return node>=0&&fdt_is_enabled(tree,node)&&
		!fdt_node_check_compatible(tree,node,"qcom,ucsi-glink");
}

int pmic_glink_parse_ports(device*dev,of_node*ports){
	fdt tree=of_node_get_fdt(&dev->of);
	int child,ucsi=-1;
	bool described=false;
	if(!tree)return ENODEV;
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={.fdt=dev->of.fdt,.node=child};
		uint32_t index;
		if(pmic_glink_is_ucsi(tree,child))ucsi=child;
		if(!of_is_enabled(&node)||!of_is_compatible(&node,"usb-c-connector"))continue;
		described=true;
		if(of_read_u32(&node,"reg",&index)!=0)return EINVAL;
		if(index>=PMIC_GLINK_MAX_PORTS)continue;
		if(ports[index].fdt)return EEXIST;
		ports[index]=node;
	}
	if(described||ucsi<0)return 0;
	fdt_for_each_subnode(child,tree,ucsi){
		of_node node={.fdt=dev->of.fdt,.node=child};
		const char*name=fdt_get_name(tree,child,NULL);
		uint32_t index=0;
		if(!of_is_enabled(&node)||!name||strncmp(name,"connector",9)||
		   (name[9]&&name[9]!='@'))continue;
		if((name[9]||fdt_getprop(tree,child,"reg",NULL))&&
		   of_read_u32(&node,"reg",&index)!=0)return EINVAL;
		if(index>=PMIC_GLINK_MAX_PORTS)continue;
		if(ports[index].fdt)return EEXIST;
		ports[index]=node;
	}
	return 0;
}

static bool pmic_glink_is_dwc3(of_node*node){
	return of_is_compatible(node,"snps,dwc3")||
		of_is_compatible(node,"synopsys,dwc3");
}

bool pmic_glink_legacy_usb(const of_node*connector,of_node*usb){
	fdt tree=of_node_get_fdt((of_node*)connector);
	of_node endpoint,previous;
	bool have_previous=false;
	if(!tree||!pmic_glink_is_ucsi(tree,fdt_parent_offset(tree,connector->node)))return false;
	while(!of_graph_get_next_endpoint((of_node*)connector,have_previous?&previous:NULL,&endpoint)){
		previous=endpoint;
		have_previous=true;
		if(of_graph_get_remote_port_parent(&endpoint,usb)||!of_is_enabled(usb))continue;
		if(of_is_compatible(usb,"qcom,dwc-usb3-msm")||pmic_glink_is_dwc3(usb))return true;
	}
	return false;
}

typec_switch*pmic_glink_get_switch(device*dev,const of_node*connector){
	of_phandle_args phy;
	of_node usb,core;
	fdt tree=of_node_get_fdt((of_node*)connector);
	typec_switch*sw=typec_switch_get_node(connector);
	int child,r;
	(void)dev;
	if(sw||errno||!pmic_glink_legacy_usb(connector,&usb))return sw;
	core=usb;
	if(!pmic_glink_is_dwc3(&core)){
		fdt_for_each_subnode(child,tree,usb.node){
			of_node node={.fdt=usb.fdt,.node=child};
			if(of_is_enabled(&node)&&pmic_glink_is_dwc3(&node)){
				core=node;
				break;
			}
		}
	}
	r=of_parse_phandle_with_args_by_name(&core,"phys","#phy-cells","phy-names","usb3-phy",&phy);
	if(r==ENOENT)r=of_parse_phandle_with_fixed_args(&core,"usb-phy",0,1,&phy);
	if(r){
		errno=r==ENOENT?0:r;
		return NULL;
	}
	sw=typec_switch_get_provider(&phy.node);
	if(!sw&&errno==ENODEV){
		const char*name=fdt_get_name(tree,phy.node.node,NULL);
		if(name&&!strncmp(name,"usb3-phy",8)&&(!name[8]||name[8]=='@')){
			phy.node.node=fdt_parent_offset(tree,phy.node.node);
			sw=typec_switch_get_provider(&phy.node);
		}
	}
	if(!sw&&errno==ENODEV){
		of_match*match=NULL;
		const driver*supplier=driver_find_by_node(tree,phy.node.node,&match);
		device*provider=device_find_by_node(tree,phy.node.node);
		if(supplier&&!strcmp(supplier->id,"qcom-qmp-combo-phy")&&
		   (!provider||provider->status!=DEVICE_STARTED)){
			errno=EPROBE_DEFER;
		}else errno=0;
	}
	return sw;
}

/* Downstream names the MCA charger protocol by an enabled child instead of a compatible. */
static bool pmic_glink_uses_mca(device*dev){
	return of_is_compatible(&dev->of,"xiaomi,mca-pmic-glink")||pmic_glink_has_child(dev,"mca,adsp_glink");
}

static int pmic_glink_probe(device*dev){
	qcom_pmic_glink*glink;
	fdt tree;
	const char*channel;
	bool downstream;
	int r,length;
	if(unlikely(!dev||!(glink=dev->data)))return EINVAL;
	memzero(glink,sizeof(*glink));
	glink->dev=dev;
	mutex_init(&glink->endpoint_lock,"pmic-glink-endpoint");
	mutex_init(&glink->client_lock,"pmic-glink-clients");
	glink->channel_name=
		of_is_compatible(&dev->of,"qcom,glymur-pmic-glink")||
		of_is_compatible(&dev->of,"qcom,kaanapali-pmic-glink")?
		PMIC_GLINK_SOCCP_CHANNEL:PMIC_GLINK_ADSP_CHANNEL;
	tree=of_node_get_fdt(&dev->of);
	channel=tree?fdt_getprop(tree,dev->of.node,"qcom,pmic-glink-channel",&length):NULL;
	if(channel){
		if(length<=1||strnlen(channel,(size_t)length)!=(size_t)length-1)return EINVAL;
		glink->channel_name=channel;
	}
	/* Downstream lists its clients as children; its log channel carries none of these. */
	downstream=channel||of_is_compatible(&dev->of,"qcom,qti-pmic-glink");
	if(!downstream||pmic_glink_has_child(dev,"qcom,altmode-glink")){
		glink->altmode=qcom_pmic_glink_altmode_register(glink,dev);
		if(!glink->altmode)return errno?:EIO;
	}
	if(!downstream||pmic_glink_has_child(dev,"qcom,ucsi-glink")){
		glink->ucsi=qcom_pmic_glink_ucsi_register(glink,dev);
		if(!glink->ucsi){
			r=errno?:EIO;
			goto fail_altmode;
		}
	}
	if(pmic_glink_uses_mca(dev)){
		glink->mca=qcom_pmic_glink_mca_register(glink,dev);
		if(!glink->mca){
			r=errno?:EIO;
			goto fail_ucsi;
		}
	}else if(!downstream||pmic_glink_has_child(dev,"qcom,battery-charger")){
		glink->battmgr=qcom_pmic_glink_battmgr_register(glink,dev);
		if(!glink->battmgr){
			r=errno?:EIO;
			goto fail_ucsi;
		}
	}
	if((r=mutex_lock_uninterruptible(&pmic_glink_global_lock))!=0)
		goto fail_mca;
	glink->registered=true;
	glink->next=pmic_glink_devices;
	pmic_glink_devices=glink;
	pmic_glink_match_locked();
	mutex_unlock(&pmic_glink_global_lock);
	dev_info(dev,"PMIC GLINK waiting for %s",glink->channel_name);
	return 0;
fail_mca:
	if(glink->battmgr){
		(void)qcom_pmic_glink_battmgr_unregister(glink->battmgr);
		glink->battmgr=NULL;
	}
	if(glink->mca){
		(void)qcom_pmic_glink_mca_unregister(glink->mca);
		glink->mca=NULL;
	}
fail_ucsi:
	if(glink->ucsi)(void)qcom_pmic_glink_ucsi_unregister(glink->ucsi);
	glink->ucsi=NULL;
fail_altmode:
	if(glink->altmode)(void)qcom_pmic_glink_altmode_unregister(glink->altmode);
	glink->altmode=NULL;
	return r;
}

static int pmic_glink_remove(device*dev){
	qcom_pmic_glink*glink=dev?dev->data:NULL;
	qcom_pmic_glink**at;
	bool clients_busy;
	int r;
	if(unlikely(!glink))return EINVAL;
	if(glink->registered){
		if((r=mutex_lock_uninterruptible(&pmic_glink_global_lock))!=0)return r;
		__atomic_store_n(&glink->stopping,true,__ATOMIC_RELEASE);
		for(at=&pmic_glink_devices;*at&&*at!=glink;at=&(*at)->next);
		if(!*at){
			__atomic_store_n(&glink->stopping,false,__ATOMIC_RELEASE);
			mutex_unlock(&pmic_glink_global_lock);
			return ENOENT;
		}
		*at=glink->next;
		glink->next=NULL;
		glink->registered=false;
		if(glink->link)pmic_glink_detach_locked(glink->link);
		mutex_unlock(&pmic_glink_global_lock);
	}else if(!__atomic_load_n(&glink->stopping,__ATOMIC_ACQUIRE)){
		return ENOENT;
	}
	if(glink->mca){
		r=qcom_pmic_glink_mca_unregister(glink->mca);
		if(r)return r;
		glink->mca=NULL;
	}
	if(glink->battmgr){
		r=qcom_pmic_glink_battmgr_unregister(glink->battmgr);
		if(r)return r;
		glink->battmgr=NULL;
	}
	if(glink->ucsi){
		r=qcom_pmic_glink_ucsi_unregister(glink->ucsi);
		if(r)return r;
		glink->ucsi=NULL;
	}
	if(glink->altmode){
		r=qcom_pmic_glink_altmode_unregister(glink->altmode);
		if(r)return r;
		glink->altmode=NULL;
	}
	if((r=mutex_lock_uninterruptible(&glink->client_lock))!=0)return r;
	clients_busy=glink->clients!=NULL;
	mutex_unlock(&glink->client_lock);
	if(clients_busy){
		dev_warn(dev,"PMIC GLINK still has registered clients");
		return EBUSY;
	}
	return 0;
}

#endif
static const of_match pmic_glink_matches[]={
	{"qcom,glymur-pmic-glink",NULL},
	{"qcom,kaanapali-pmic-glink",NULL},
	{"qcom,qcm6490-pmic-glink",NULL},
	{"qcom,sc8180x-pmic-glink",NULL},
	{"qcom,sc8280xp-pmic-glink",NULL},
	{"qcom,sm7325-pmic-glink",NULL},
	{"qcom,sm8350-pmic-glink",NULL},
	{"qcom,sm8450-pmic-glink",NULL},
	{"qcom,sm8550-pmic-glink",NULL},
	{"qcom,milos-pmic-glink",NULL},
	{"qcom,sm8650-pmic-glink",NULL},
	{"qcom,sm8750-pmic-glink",NULL},
	{"qcom,x1e80100-pmic-glink",NULL},
	{"qcom,pmic-glink",NULL},
	{"qcom,qti-pmic-glink",NULL},
	{"xiaomi,mca-pmic-glink",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_pmic_glink_acpi,pmic_glink_matches,false);
#else
extern const struct driver_acpi_ops qcom_pmic_glink_acpi;

static driver pmic_glink_driver={
	.acpi=&qcom_pmic_glink_acpi,
	.id="qcom-pmic-glink",
	.name="Qualcomm PMIC GLINK",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pmic_glink),
	.probe=pmic_glink_probe,
	.remove=pmic_glink_remove,
	.of=(of_match*)pmic_glink_matches,
};

REGISTER_DRIVER(pmic_glink_driver);
REGISTER_RPMSG_DRIVER(pmic_glink_rpmsg_driver);
#endif
