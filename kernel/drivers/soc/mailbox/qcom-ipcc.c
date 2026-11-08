/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm Inter-Processor Communication Controller. */

#define TAG "qcom-ipcc"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/mailbox.h>

#define IPCC_REG_CONFIG              0x08U
#define IPCC_REG_SEND_ID             0x0cU
#define IPCC_REG_RECV_ID             0x10U
#define IPCC_REG_RECV_SIGNAL_ENABLE  0x14U
#define IPCC_REG_RECV_SIGNAL_DISABLE 0x18U
#define IPCC_REG_RECV_SIGNAL_CLEAR   0x1cU
#define IPCC_REQUIRED_SIZE           0x3cU
#define IPCC_CLEAR_ON_RECV_RD        BIT(0)
#define IPCC_NO_PENDING_IRQ          UINT32_MAX
#define IPCC_MAX_IRQS_PER_PASS       65536U
#define IPCC_HWIRQ_LIMIT             (UINT64_C(1)<<32)

typedef struct qcom_ipcc_chan_info{
	uint16_t client_id;
	uint16_t signal_id;
}qcom_ipcc_chan_info;

typedef struct qcom_ipcc{
	device*dev;
	uint8_t*base;
	unsigned parent_irq;
	bool parent_irq_registered;
	irq_chip irqchip;
	irq_domain*domain;
	spinlock lock;
	mbox_chan*chans;
	qcom_ipcc_chan_info*chan_info;
	unsigned num_chans;
	mbox_controller controller;
	bool controller_registered;
}qcom_ipcc;

static uint32_t ipcc_hwirq(uint16_t client,uint16_t signal){
	return ((uint32_t)client<<16)|signal;
}

static uint32_t ipcc_read(qcom_ipcc*ipcc,unsigned offset){
	return mmio_read32(ipcc->base+offset);
}

static void ipcc_write(qcom_ipcc*ipcc,unsigned offset,uint32_t value){
	mmio_write32(ipcc->base+offset,value);
}

static void qcom_ipcc_irq_enable(irq_data*data){
	qcom_ipcc*ipcc=data?data->chip_data:NULL;
	if(ipcc)ipcc_write(ipcc,IPCC_REG_RECV_SIGNAL_ENABLE,(uint32_t)data->hwirq);
}

static void qcom_ipcc_irq_disable(irq_data*data){
	qcom_ipcc*ipcc=data?data->chip_data:NULL;
	if(ipcc)ipcc_write(ipcc,IPCC_REG_RECV_SIGNAL_DISABLE,(uint32_t)data->hwirq);
}

static int qcom_ipcc_irq_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING||
		type==IRQ_TYPE_EDGE_BOTH||type==IRQ_TYPE_LEVEL_HIGH||
		type==IRQ_TYPE_LEVEL_LOW?0:EINVAL;
}

static int qcom_ipcc_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=3||spec->param[0]>UINT16_MAX||spec->param[1]>UINT16_MAX))return EINVAL;
	*hwirq=ipcc_hwirq((uint16_t)spec->param[0],(uint16_t)spec->param[1]);
	*type=(irq_type)(spec->param[2]&0xfU);
	return *type==IRQ_TYPE_EDGE_RISING||*type==IRQ_TYPE_EDGE_FALLING||
		*type==IRQ_TYPE_EDGE_BOTH||*type==IRQ_TYPE_LEVEL_HIGH||
		*type==IRQ_TYPE_LEVEL_LOW?0:EINVAL;
}

static int qcom_ipcc_irq_map(irq_domain*domain,irq_data*data){
	qcom_ipcc*ipcc=domain?domain->host_data:NULL;
	if(unlikely(!ipcc||!data||data->hwirq>=IPCC_HWIRQ_LIMIT))return EINVAL;
	data->chip=&ipcc->irqchip,data->chip_data=ipcc;
	return 0;
}

static const irq_domain_ops qcom_ipcc_irq_ops={
	.translate=qcom_ipcc_irq_translate,
	.map=qcom_ipcc_irq_map,
};

static bool qcom_ipcc_irq(unsigned irq,void*arg){
	qcom_ipcc*ipcc=arg;
	bool handled=false;
	(void)irq;
	if(unlikely(!ipcc||!ipcc->domain))return false;
	for(unsigned count=0;count<IPCC_MAX_IRQS_PER_PASS;count++){
		uint32_t hwirq=ipcc_read(ipcc,IPCC_REG_RECV_ID);
		if(hwirq==IPCC_NO_PENDING_IRQ)return true;
		ipcc_write(ipcc,IPCC_REG_RECV_SIGNAL_CLEAR,hwirq);
		(void)irq_dispatch_domain(ipcc->domain,hwirq,hwirq);
		handled=true;
	}
	dev_err(ipcc->dev,"interrupt queue did not drain");
	return handled;
}

static qcom_ipcc*qcom_ipcc_from_chan(mbox_chan*chan){
	return chan&&chan->controller?chan->controller->con_priv:NULL;
}

static int qcom_ipcc_mbox_send(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	qcom_ipcc*ipcc=qcom_ipcc_from_chan(chan);
	qcom_ipcc_chan_info*info=chan?chan->con_priv:NULL;
	(void)message,(void)length,(void)cookie;
	if(unlikely(!ipcc||!info))return EINVAL;
	ipcc_write(ipcc,IPCC_REG_SEND_ID,ipcc_hwirq(info->client_id,info->signal_id));
	(void)mbox_chan_txdone(chan,0);
	return 0;
}

static void qcom_ipcc_mbox_shutdown(mbox_chan*chan){
	qcom_ipcc*ipcc=qcom_ipcc_from_chan(chan);
	uintn_t flags;
	if(!ipcc||!chan)return;
	flags=spinlock_lock_irqsave(&ipcc->lock);
	chan->con_priv=NULL;
	spinlock_unlock_irqrestore(&ipcc->lock,flags);
}

static const mbox_chan_ops qcom_ipcc_mbox_ops={
	.send_data=qcom_ipcc_mbox_send,
	.shutdown=qcom_ipcc_mbox_shutdown,
};

static mbox_chan*qcom_ipcc_mbox_xlate(mbox_controller*controller,const uint32_t*args,unsigned count){
	qcom_ipcc*ipcc=controller?controller->con_priv:NULL;
	mbox_chan*free_chan=NULL;
	uintn_t flags;
	if(unlikely(!ipcc||!args||count!=2||args[0]>UINT16_MAX||args[1]>UINT16_MAX))return NULL;
	flags=spinlock_lock_irqsave(&ipcc->lock);
	for(unsigned i=0;i<ipcc->num_chans;i++){
		qcom_ipcc_chan_info*info=ipcc->chans[i].con_priv;
		if(!info){
			if(!free_chan)free_chan=&ipcc->chans[i];
			continue;
		}
		if(info->client_id==args[0]&&info->signal_id==args[1]){
			spinlock_unlock_irqrestore(&ipcc->lock,flags);
			return &ipcc->chans[i];
		}
	}
	if(free_chan){
		unsigned index=(unsigned)(free_chan-ipcc->chans);
		ipcc->chan_info[index]=(qcom_ipcc_chan_info){
			.client_id=(uint16_t)args[0],
			.signal_id=(uint16_t)args[1],
		};
		free_chan->con_priv=&ipcc->chan_info[index];
	}
	spinlock_unlock_irqrestore(&ipcc->lock,flags);
	return free_chan;
}

static int qcom_ipcc_count_channels(qcom_ipcc*ipcc,unsigned*count_out){
	fdt tree=of_node_get_fdt(&ipcc->dev->of);
	unsigned count=0;
	int node=-1;
	if(unlikely(!tree||!count_out))return EINVAL;
	while((node=fdt_next_node(tree,node,NULL))>=0){
		of_node consumer={.fdt=ipcc->dev->of.fdt,.node=node};
		int entries;
		if(!fdt_is_enabled(tree,node)||(entries=of_count_phandle_with_args(&consumer,"mboxes","#mbox-cells"))<=0)continue;
		for(int i=0;i<entries;i++){
			of_phandle_args args;
			if(of_parse_phandle_with_args(&consumer,"mboxes","#mbox-cells",i,&args)!=0)continue;
			if(args.node.node!=ipcc->dev->of.node||of_node_get_fdt(&args.node)!=tree)continue;
			if(count==UINT_MAX)return EOVERFLOW;
			count++;
		}
	}
	*count_out=count;
	return 0;
}

static int qcom_ipcc_register_mbox(qcom_ipcc*ipcc){
	int r;
	if((r=qcom_ipcc_count_channels(ipcc,&ipcc->num_chans))!=0)return r;
	if(!ipcc->num_chans)return 0;
	if((size_t)ipcc->num_chans>SIZE_MAX/sizeof(*ipcc->chans)||
		(size_t)ipcc->num_chans>SIZE_MAX/sizeof(*ipcc->chan_info))return EOVERFLOW;
	ipcc->chans=zalloc((size_t)ipcc->num_chans*sizeof(*ipcc->chans));
	ipcc->chan_info=zalloc((size_t)ipcc->num_chans*sizeof(*ipcc->chan_info));
	if(!ipcc->chans||!ipcc->chan_info)return ENOMEM;
	for(unsigned i=0;i<ipcc->num_chans;i++)
		ipcc->chans[i]=(mbox_chan){.dev=ipcc->dev,.name=ipcc->dev->id};
	ipcc->controller=(mbox_controller){
		.name=ipcc->dev->id,
		.dev=ipcc->dev,
		.chans=ipcc->chans,
		.num_chans=ipcc->num_chans,
		.ops=&qcom_ipcc_mbox_ops,
		.of_xlate=qcom_ipcc_mbox_xlate,
		.con_priv=ipcc,
	};
	if((r=mbox_controller_register(&ipcc->controller))!=0)return r;
	ipcc->controller_registered=true;
	return 0;
}

static int qcom_ipcc_cleanup(qcom_ipcc*ipcc){
	int r;
	if(!ipcc)return EINVAL;
	if(ipcc->controller_registered){
		if((r=mbox_controller_unregister(&ipcc->controller))!=0)return r;
		ipcc->controller_registered=false;
	}
	if(ipcc->parent_irq_registered){
		irq_disable(ipcc->parent_irq);
		if((r=irq_unregister_handler(ipcc->parent_irq,qcom_ipcc_irq,ipcc))!=0)return r;
		ipcc->parent_irq_registered=false;
	}
	if(ipcc->domain){
		if((r=irq_domain_dispose_mappings(ipcc->domain))!=0)return r;
		if((r=irq_domain_remove(ipcc->domain))!=0)return r;
		ipcc->domain=NULL;
	}
	free(ipcc->chan_info),ipcc->chan_info=NULL;
	free(ipcc->chans),ipcc->chans=NULL,ipcc->num_chans=0;
	return 0;
}

static int qcom_ipcc_probe(device*dev){
	qcom_ipcc*ipcc;
	irq_data*parent_data;
	irq_type parent_type;
	uint32_t cells,config;
	int r;
	if(unlikely(!dev||!(ipcc=dev->data)||!dev->res||dev->res->length<IPCC_REQUIRED_SIZE))return ENODEV;
	if(of_read_u32(&dev->of,"#interrupt-cells",&cells)!=0||cells!=3)return EINVAL;
	if(of_read_u32(&dev->of,"#mbox-cells",&cells)!=0||cells!=2)return EINVAL;
	ipcc->dev=dev,ipcc->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&ipcc->lock);
	config=ipcc_read(ipcc,IPCC_REG_CONFIG);
	if(config&IPCC_CLEAR_ON_RECV_RD)
		ipcc_write(ipcc,IPCC_REG_CONFIG,config&~IPCC_CLEAR_ON_RECV_RD);
	if((r=of_irq_get(&dev->of,0,&ipcc->parent_irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(ipcc->parent_irq))||!parent_data->domain)
		return EPROBE_DEFER;
	ipcc->irqchip=(irq_chip){
		.name="qcom-ipcc",
		.data=ipcc,
		.enable=qcom_ipcc_irq_enable,
		.disable=qcom_ipcc_irq_disable,
		.set_type=qcom_ipcc_irq_set_type,
	};
	ipcc->domain=irq_domain_create(
		"qcom-ipcc",
		of_node_get_fdt(&dev->of),
		dev->of.node,
		IPCC_HWIRQ_LIMIT,
		&ipcc->irqchip,
		&qcom_ipcc_irq_ops,
		ipcc,
		parent_data->domain,
		0
	);
	if(!ipcc->domain)return errno?:ENOMEM;
	if((r=qcom_ipcc_register_mbox(ipcc))!=0)goto fail;
	if((r=irq_register(ipcc->parent_irq,qcom_ipcc_irq,ipcc,"qcom-ipcc"))!=0)goto fail;
	ipcc->parent_irq_registered=true;
	if(parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(ipcc->parent_irq,parent_type))!=0)goto fail;
	irq_enable(ipcc->parent_irq);
	dev_info(dev,"Qualcomm IPCC on IRQ %u with %u mailbox channels",ipcc->parent_irq,ipcc->num_chans);
	return 0;
fail:
	if(qcom_ipcc_cleanup(ipcc)!=0)dev->remove_pending=true;
	return r;
}

static int qcom_ipcc_remove(device*dev){
	qcom_ipcc*ipcc=dev?dev->data:NULL;
	int r;
	if(unlikely(!ipcc))return EINVAL;
	if((r=qcom_ipcc_cleanup(ipcc))!=0)return r;
	ipcc->dev=NULL,ipcc->base=NULL;
	return 0;
}

#endif
static of_match qcom_ipcc_matches[]={
	{"qcom,eliza-ipcc",NULL},{"qcom,glymur-ipcc",NULL},
	{"qcom,kaanapali-ipcc",NULL},{"qcom,milos-ipcc",NULL},
	{"qcom,qcs8300-ipcc",NULL},{"qcom,qdu1000-ipcc",NULL},
	{"qcom,sa8255p-ipcc",NULL},{"qcom,sa8775p-ipcc",NULL},
	{"qcom,sar2130p-ipcc",NULL},{"qcom,sc7280-ipcc",NULL},
	{"qcom,sc8280xp-ipcc",NULL},{"qcom,sdx75-ipcc",NULL},
	{"qcom,sm6350-ipcc",NULL},{"qcom,sm6375-ipcc",NULL},
	{"qcom,sm8250-ipcc",NULL},{"qcom,sm8350-ipcc",NULL},
	{"qcom,sm8450-ipcc",NULL},{"qcom,sm8550-ipcc",NULL},
	{"qcom,sm8650-ipcc",NULL},{"qcom,sm8750-ipcc",NULL},
	{"qcom,x1e80100-ipcc",NULL},{"qcom,ipcc",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_ipcc_acpi,qcom_ipcc_matches,false);
#else
extern const struct driver_acpi_ops qcom_ipcc_acpi;

static driver qcom_ipcc_driver={
	.acpi=&qcom_ipcc_acpi,
	.id="qcom-ipcc",
	.name="Qualcomm IPCC",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_ipcc),
	.probe=qcom_ipcc_probe,
	.remove=qcom_ipcc_remove,
	.of=qcom_ipcc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_ipcc_driver);
#endif
