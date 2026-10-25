/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm APSS CPUCP mailbox, adapted from Linux mainline. */

#define TAG "qcom-cpucp-mbox"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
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

#define CPUCP_CHANNELS          3U
#define CPUCP_MBOX_CMD_OFFSET  0x4U
#define CPUCP_MBOX_CMD(channel) (0x100U+(channel)*8U)
#define CPUCP_RX_MAP           0x4000U
#define CPUCP_RX_STATUS        0x4400U
#define CPUCP_RX_CLEAR         0x4800U
#define CPUCP_RX_ENABLE        0x4c00U
#define CPUCP_RX_REQUIRED_SIZE (CPUCP_RX_ENABLE+sizeof(uint64_t))
#define CPUCP_TX_REQUIRED_SIZE (CPUCP_MBOX_CMD(CPUCP_CHANNELS-1U)+8U)
#define CPUCP_RX_COMMAND_MASK  UINT64_MAX

typedef struct qcom_cpucp_mbox{
	device*dev;
	uint8_t*rx_base;
	uint8_t*tx_base;
	unsigned irq;
	irq_type irq_type;
	spinlock register_lock;
	mbox_chan chans[CPUCP_CHANNELS];
	mbox_controller controller;
	bool irq_registered;
	bool controller_registered;
}qcom_cpucp_mbox;

static qcom_cpucp_mbox*cpucp_from_chan(mbox_chan*chan){
	return chan&&chan->controller?chan->controller->con_priv:NULL;
}

static int qcom_cpucp_startup(mbox_chan*chan){
	qcom_cpucp_mbox*cpucp=cpucp_from_chan(chan);
	uintn_t flags;
	uint64_t enabled;
	if(unlikely(!cpucp||chan->index>=CPUCP_CHANNELS))return EINVAL;
	flags=spinlock_lock_irqsave(&cpucp->register_lock);
	enabled=mmio_read64(cpucp->rx_base+CPUCP_RX_ENABLE);
	mmio_write64(cpucp->rx_base+CPUCP_RX_ENABLE,enabled|BIT(chan->index));
	spinlock_unlock_irqrestore(&cpucp->register_lock,flags);
	return 0;
}

static void qcom_cpucp_shutdown(mbox_chan*chan){
	qcom_cpucp_mbox*cpucp=cpucp_from_chan(chan);
	uintn_t flags;
	uint64_t enabled;
	if(unlikely(!cpucp||chan->index>=CPUCP_CHANNELS))return;
	flags=spinlock_lock_irqsave(&cpucp->register_lock);
	enabled=mmio_read64(cpucp->rx_base+CPUCP_RX_ENABLE);
	mmio_write64(cpucp->rx_base+CPUCP_RX_ENABLE,enabled&~(uint64_t)BIT(chan->index));
	spinlock_unlock_irqrestore(&cpucp->register_lock,flags);
}

static int qcom_cpucp_send(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	qcom_cpucp_mbox*cpucp=cpucp_from_chan(chan);
	uint32_t value=0;
	(void)cookie;
	if(unlikely(!cpucp||chan->index>=CPUCP_CHANNELS||(length&&(!message||length<sizeof(value)))))return EINVAL;
	if(message)memcpy(&value,message,sizeof(value));
	mmio_write32(cpucp->tx_base+CPUCP_MBOX_CMD(chan->index)+CPUCP_MBOX_CMD_OFFSET,value);
	/* CPUCP has no transmit-completion interrupt; the doorbell write is done. */
	(void)mbox_chan_txdone(chan,0);
	return 0;
}

static const mbox_chan_ops qcom_cpucp_ops={
	.startup=qcom_cpucp_startup,
	.shutdown=qcom_cpucp_shutdown,
	.send_data=qcom_cpucp_send,
};

static mbox_chan*qcom_cpucp_xlate(mbox_controller*controller,const uint32_t*args,unsigned count){
	if(unlikely(!controller||!args||count!=1||args[0]>=controller->num_chans))return NULL;
	return &controller->chans[args[0]];
}

static bool qcom_cpucp_irq(unsigned irq,void*arg){
	qcom_cpucp_mbox*cpucp=arg;
	uint64_t pending;
	bool handled=false;
	(void)irq;
	if(unlikely(!cpucp))return false;
	pending=mmio_read64(cpucp->rx_base+CPUCP_RX_STATUS)&
		((UINT64_C(1)<<CPUCP_CHANNELS)-1U);
	for(unsigned i=0;i<CPUCP_CHANNELS;i++)if(pending&BIT(i)){
		uint32_t value=mmio_read32(cpucp->rx_base+CPUCP_MBOX_CMD(i)+CPUCP_MBOX_CMD_OFFSET);
		(void)mbox_chan_received_data(&cpucp->chans[i],&value,sizeof(value));
		mmio_write64(cpucp->rx_base+CPUCP_RX_CLEAR,(uint64_t)BIT(i));
		handled=true;
	}
	return handled;
}

static int qcom_cpucp_cleanup(qcom_cpucp_mbox*cpucp){
	int r;
	if(!cpucp)return EINVAL;
	if(cpucp->controller_registered){
		if((r=mbox_controller_unregister(&cpucp->controller))!=0)return r;
		cpucp->controller_registered=false;
	}
	if(cpucp->irq_registered){
		if(cpucp->rx_base){
			mmio_write64(cpucp->rx_base+CPUCP_RX_ENABLE,0);
			mmio_write64(cpucp->rx_base+CPUCP_RX_MAP,0);
			mmio_write64(cpucp->rx_base+CPUCP_RX_CLEAR,CPUCP_RX_COMMAND_MASK);
		}
		irq_disable(cpucp->irq);
		if((r=irq_unregister_handler(cpucp->irq,qcom_cpucp_irq,cpucp))!=0)return r;
		cpucp->irq_registered=false;
	}
	return 0;
}

static int qcom_cpucp_probe(device*dev){
	qcom_cpucp_mbox*cpucp;
	device_mem*rx,*tx;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(cpucp=dev->data)))return ENODEV;
	rx=dev->res;
	if(unlikely(!rx))return ENODEV;
	tx=rx->next;
	if(unlikely(!tx||tx->next||rx->length<CPUCP_RX_REQUIRED_SIZE||tx->length<CPUCP_TX_REQUIRED_SIZE))return ENODEV;
	if(of_read_u32(&dev->of,"#mbox-cells",&cells)!=0||cells!=1)
		return EINVAL;
	if((r=of_irq_get(&dev->of,0,&cpucp->irq,&cpucp->irq_type))!=0)return r;
	cpucp->dev=dev,cpucp->rx_base=(uint8_t*)(uintptr_t)rx->base;
	cpucp->tx_base=(uint8_t*)(uintptr_t)tx->base;
	spinlock_init(&cpucp->register_lock);
	mmio_write64(cpucp->rx_base+CPUCP_RX_ENABLE,0);
	mmio_write64(cpucp->rx_base+CPUCP_RX_CLEAR,CPUCP_RX_COMMAND_MASK);
	mmio_write64(cpucp->rx_base+CPUCP_RX_MAP,0);
	if((r=irq_register(cpucp->irq,qcom_cpucp_irq,cpucp,"qcom-cpucp-mbox"))!=0)goto fail;
	cpucp->irq_registered=true;
	if(cpucp->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(cpucp->irq,cpucp->irq_type))!=0)goto fail;
	mmio_write64(cpucp->rx_base+CPUCP_RX_MAP,CPUCP_RX_COMMAND_MASK);
	for(unsigned i=0;i<ARRAY_SIZE(cpucp->chans);i++)
		cpucp->chans[i]=(mbox_chan){.dev=dev,.name=dev->id,.index=i};
	cpucp->controller=(mbox_controller){
		.name=dev->id,
		.dev=dev,
		.chans=cpucp->chans,
		.num_chans=ARRAY_SIZE(cpucp->chans),
		.ops=&qcom_cpucp_ops,
		.of_xlate=qcom_cpucp_xlate,
		.con_priv=cpucp,
	};
	if((r=mbox_controller_register(&cpucp->controller))!=0)goto fail;
	cpucp->controller_registered=true;
	irq_enable(cpucp->irq);
	dev_info(dev,"Qualcomm CPUCP mailbox on IRQ %u",cpucp->irq);
	return 0;
fail:
	if(qcom_cpucp_cleanup(cpucp)!=0)dev->remove_pending=true;
	return r;
}

static int qcom_cpucp_remove(device*dev){
	qcom_cpucp_mbox*cpucp=dev?dev->data:NULL;
	int r;
	if(unlikely(!cpucp))return EINVAL;
	if((r=qcom_cpucp_cleanup(cpucp))!=0)return r;
	cpucp->dev=NULL,cpucp->rx_base=NULL,cpucp->tx_base=NULL;
	return 0;
}

#endif
static of_match qcom_cpucp_matches[]={
	{"qcom,sm8750-cpucp-mbox",NULL},
	{"qcom,x1e80100-cpucp-mbox",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_cpucp_acpi,qcom_cpucp_matches,false);
#else
extern const struct driver_acpi_ops qcom_cpucp_acpi;

static driver qcom_cpucp_driver={
	.acpi=&qcom_cpucp_acpi,
	.id="qcom-cpucp-mbox",
	.name="Qualcomm APSS CPUCP Mailbox",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_cpucp_mbox),
	.probe=qcom_cpucp_probe,
	.remove=qcom_cpucp_remove,
	.of=qcom_cpucp_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_cpucp_driver);
#endif
