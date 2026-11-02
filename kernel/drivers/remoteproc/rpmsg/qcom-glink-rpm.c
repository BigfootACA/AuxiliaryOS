#define TAG "qcom-glink-rpm"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/soc/mailbox.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"qcom-glink-rpm.h"
#include"qcom-glink-native/protocol.h"

#define RPM_TOC_SIZE 256U
#define RPM_TOC_MAGIC 0x67727430U
#define RPM_TX_FIFO 0x61703272U
#define RPM_RX_FIFO 0x72326170U
#define RPM_TX_RESERVE 16U

typedef struct glink_rpm{
	device*dev;
	glink_rpm_pipe rx,tx;
	qcom_glink*glink;
	void*mapping;
	void*kick_mapping;
	uint8_t*kick_reg;
	uint32_t kick_mask;
	mbox_client client;
	mbox_chan*mbox;
	unsigned irq;
	bool irq_registered;
	bool stopping;
	completion event;
	task*worker;
}glink_rpm;

static bool rpm_positions(glink_rpm_pipe*pipe,uint32_t*head,uint32_t*tail){
	*head=mmio_read32(pipe->head),*tail=mmio_read32(pipe->tail);
	return *head<pipe->native.length&&*tail<pipe->native.length&&
		!((*head|*tail)&7U);
}

static size_t rpm_rx_avail(qcom_glink_pipe*native){
	glink_rpm_pipe*pipe=container_of(native,glink_rpm_pipe,native);
	uint32_t head,tail;
	if(!rpm_positions(pipe,&head,&tail))return 0;
	mem_barrier();
	return head>=tail?head-tail:native->length-tail+head;
}

static void rpm_rx_peek(qcom_glink_pipe*native,void*data,unsigned offset,size_t count){
	glink_rpm_pipe*pipe=container_of(native,glink_rpm_pipe,native);
	uint32_t head,tail,value;
	if(offset>rpm_rx_avail(native)||
		count>rpm_rx_avail(native)-offset||!rpm_positions(pipe,&head,&tail))return;
	size_t position=(tail+(size_t)offset)%native->length;
	for(size_t index=0;index<count;){
		size_t within=position&3U,chunk=MIN(sizeof(value)-within,count-index);
		value=mmio_read32(pipe->fifo+position-within);
		memcpy((uint8_t*)data+index,(uint8_t*)&value+within,chunk);
		position=(position+chunk)%native->length;
		index+=chunk;
	}
}

static void rpm_rx_advance(qcom_glink_pipe*native,size_t count){
	glink_rpm_pipe*pipe=container_of(native,glink_rpm_pipe,native);
	uint32_t head,tail;
	if((count&7U)||count>rpm_rx_avail(native)||!rpm_positions(pipe,&head,&tail))return;
	mem_barrier();
	mmio_write32(pipe->tail,(uint32_t)((tail+count)%native->length));
}

static bool rpm_tx_reserve(qcom_glink_pipe*native,uint32_t*head,uint32_t*tail,
	size_t*available){
	glink_rpm_pipe*pipe=container_of(native,glink_rpm_pipe,native);
	uint32_t h,t;
	size_t space;
	if(!rpm_positions(pipe,&h,&t))return false;
	space=t<=h?native->length-h+t:t-h;
	if(head)*head=h;
	if(tail)*tail=t;
	if(available)*available=space>=RPM_TX_RESERVE?space-RPM_TX_RESERVE:0;
	return true;
}

static size_t rpm_tx_avail(qcom_glink_pipe*native){
	size_t available;
	return rpm_tx_reserve(native,NULL,NULL,&available)?available:0;
}

static int rpm_tx_write_frame(qcom_glink_pipe*native,const void*header,size_t hlen,const void*data,size_t dlen,bool privileged){
	glink_rpm_pipe*pipe=container_of(native,glink_rpm_pipe,native);
	uint32_t head,tail,value;
	size_t total,aligned,available;
	if((hlen&3U)||hlen>SIZE_MAX-7U||dlen>SIZE_MAX-hlen-7U||
	   !rpm_tx_reserve(native,&head,&tail,&available))return EINVAL;
	total=hlen+dlen,aligned=round_up(total,8U);
	if(total>native->length-8U||(aligned>available&&!privileged))return ENOSPC;
	for(size_t index=0;index<aligned;index+=sizeof(value)){
		value=0;
		if(index<hlen)memcpy(&value,(const uint8_t*)header+index,sizeof(value));
		else if(index<total)memcpy(&value,(const uint8_t*)data+index-hlen,MIN(sizeof(value),total-index));
		mmio_write32(pipe->fifo+head,value);
		head=(head+sizeof(value))%native->length;
	}
	mem_barrier();
	mmio_write32(pipe->head,head);
	return 0;
}

static void rpm_tx_write(qcom_glink_pipe*native,const void*header,size_t hlen,const void*data,size_t dlen){
	(void)rpm_tx_write_frame(native,header,hlen,data,dlen,false);
}

static int rpm_tx_write_notify(qcom_glink_pipe*native){
	glink_message message={
		.command=glink_cpu_to_le16(GLINK_CMD_READ_NOTIF),
	};
	return rpm_tx_write_frame(native,&message,sizeof(message),NULL,0U,true);
}

int qcom_glink_rpm_parse_toc(void*memory,size_t size,glink_rpm_pipe*rx,glink_rpm_pipe*tx){
	uint8_t*toc;
	uint32_t count;
	if(!memory||!rx||!tx||size<RPM_TOC_SIZE||(size&3U))return EINVAL;
	memzero(rx,sizeof(*rx)),memzero(tx,sizeof(*tx));
	toc=(uint8_t*)memory+size-RPM_TOC_SIZE;
	if(mmio_read32(toc)!=RPM_TOC_MAGIC)return EINVAL;
	count=mmio_read32(toc+4U);
	if(count>(RPM_TOC_SIZE-8U)/12U)return EINVAL;
	for(unsigned index=0;index<count;index++){
		uint32_t id=mmio_read32(toc+8U+index*12U);
		uint32_t offset=mmio_read32(toc+12U+index*12U);
		uint32_t length=mmio_read32(toc+16U+index*12U);
		glink_rpm_pipe*pipe=id==RPM_RX_FIFO?rx:id==RPM_TX_FIFO?tx:NULL;
		if(!pipe)continue;
		if(pipe->fifo||(offset&3U)||(length&7U)||length<16U||
			offset>size-RPM_TOC_SIZE||size-RPM_TOC_SIZE-offset<8U||
			length>size-RPM_TOC_SIZE-offset-8U)return EINVAL;
		pipe->native.length=length;
		pipe->tail=(uint8_t*)memory+offset;
		pipe->head=pipe->tail+4U;
		pipe->fifo=pipe->tail+8U;
	}
	if(!rx->fifo||!tx->fifo||
		(rx->tail<tx->fifo+tx->native.length&&tx->tail<rx->fifo+rx->native.length))return EINVAL;
	rx->native.avail=rpm_rx_avail;
	rx->native.peek=rpm_rx_peek;
	rx->native.advance=rpm_rx_advance;
	tx->native.avail=rpm_tx_avail;
	tx->native.write=rpm_tx_write;
	tx->native.write_notify=rpm_tx_write_notify;
	return 0;
}

static void rpm_kick(qcom_glink_pipe*native){
	glink_rpm*rpm=container_of(native,glink_rpm,tx.native);
	mem_barrier();
	if(rpm->kick_reg)mmio_write32(rpm->kick_reg,rpm->kick_mask);
	else if(rpm->mbox){
		int r=mbox_send_message(rpm->mbox,NULL,0);
		if(r>=0)(void)mbox_chan_txdone(rpm->mbox,0);
		else dev_warn(rpm->dev,"mailbox kick failed: %s",strerror(-r));
	}
}

static int rpm_rx_worker(void*argument){
	glink_rpm*rpm=argument;
	for(;;){
		int r=wait_for_completion_handoff(&rpm->event);
		if(r==EINTR)continue;
		if(r)return r;
		if(__atomic_load_n(&rpm->stopping,__ATOMIC_ACQUIRE))return 0;
		qcom_glink_native_rx(rpm->glink);
		if(!__atomic_load_n(&rpm->stopping,__ATOMIC_ACQUIRE))irq_enable(rpm->irq);
	}
}

static bool rpm_irq(unsigned irq,void*argument){
	glink_rpm*rpm=argument;
	if(!rpm||__atomic_load_n(&rpm->stopping,__ATOMIC_ACQUIRE))return false;
	irq_disable(irq);
	complete(&rpm->event);
	return true;
}

static int rpm_cleanup(glink_rpm*rpm){
	int r;
	__atomic_store_n(&rpm->stopping,true,__ATOMIC_RELEASE);
	if(rpm->irq_registered){
		irq_disable(rpm->irq);
		r=irq_unregister_handler(rpm->irq,rpm_irq,rpm);
		if(r&&r!=ENOENT)return r;
		rpm->irq_registered=false;
	}
	if(rpm->worker){
		complete_all(&rpm->event);
		do{r=task_join(rpm->worker,NULL);}while(r==EINTR);
		if(r)return r;
		rpm->worker=NULL;
	}
	if(rpm->glink){
		if((r=qcom_glink_native_remove(rpm->glink))!=0)return r;
		rpm->glink=NULL;
	}
	if(rpm->mbox)mbox_free_channel(rpm->mbox),rpm->mbox=NULL;
	if(rpm->kick_mapping)vfree(rpm->kick_mapping),rpm->kick_mapping=NULL;
	if(rpm->mapping)vfree(rpm->mapping),rpm->mapping=NULL;
	return 0;
}

static void*rpm_map(of_node*node,int index,void**mapping,size_t*span){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t physical,length;
	uintn_t aligned,offset;
	size_t size;
	if(of_address_to_resource(node,index,&physical,&length)||!length||
		physical>UINTN_MAX||length>SIZE_MAX||length-1U>UINTN_MAX-physical){errno=ERANGE;return NULL;}
	aligned=round_down((uintn_t)physical,PAGE_SIZE),offset=(uintn_t)physical-aligned;
	if(length>SIZE_MAX-offset-(PAGE_SIZE-1U)){errno=ERANGE;return NULL;}
	size=round_up(offset+(size_t)length,PAGE_SIZE);
	*mapping=vmap_phys(aligned,size,MEM_MMIO,flags);
	if(!*mapping)return NULL;
	if(span)*span=(size_t)length;
	return (uint8_t*)*mapping+offset;
}

static int rpm_probe(device*dev){
	glink_rpm*rpm=dev->data;
	of_phandle_args args;
	void*memory;
	size_t size;
	unsigned irq_type;
	int r,cleanup;
	bool legacy=of_is_compatible(&dev->of,"qcom,glink-rpm-native-xprt");
	memzero(rpm,sizeof(*rpm));
	rpm->dev=dev;
	if(legacy)args.node=dev->of;
	else if((r=of_parse_phandle_with_fixed_args(&dev->of,"qcom,rpm-msg-ram",0,0,&args))!=0)return r;
	memory=rpm_map(&args.node,0,&rpm->mapping,&size);
	if(!memory)return errno?:ENOMEM;
	if((r=qcom_glink_rpm_parse_toc(memory,size,&rpm->rx,&rpm->tx))!=0)goto fail;
	if(legacy){
		rpm->kick_reg=rpm_map(&dev->of,1,&rpm->kick_mapping,&size);
		if(!rpm->kick_reg){r=errno?:ENOMEM;goto fail;}
		if(size<sizeof(uint32_t)||of_read_u32(&dev->of,"qcom,irq-mask",&rpm->kick_mask)||!rpm->kick_mask){r=EINVAL;goto fail;}
	}else{
		rpm->client=(mbox_client){.dev=dev,.name="glink-rpm"};
		rpm->mbox=mbox_request_channel(&rpm->client,0);
		if(!rpm->mbox){r=errno?:EPROBE_DEFER;goto fail;}
	}
	if((r=of_irq_get(&dev->of,0,&rpm->irq,&irq_type))!=0)goto fail;
	completion_init(&rpm->event,"glink-rpm-rx");
	rpm->stopping=false;
	rpm->tx.native.kick=rpm_kick;
	mmio_write32(rpm->tx.head,0);
	mmio_write32(rpm->rx.tail,0);
	mem_barrier();
	rpm->glink=qcom_glink_native_probe(dev,&dev->of,0,&rpm->rx.native,&rpm->tx.native,true);
	if(!rpm->glink){r=errno?:EIO;goto fail;}
	rpm->worker=task_create_kernel_ex("glink-rpm-rx",rpm_rx_worker,rpm,TASK_PRIORITY_HIGHEST,false);
	if(!rpm->worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(rpm->worker))!=0){task_free(rpm->worker);rpm->worker=NULL;goto fail;}
	if((r=irq_register(rpm->irq,rpm_irq,rpm,dev->id))!=0)goto fail;
	rpm->irq_registered=true;
	if(irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(rpm->irq,irq_type))!=0)goto fail;
	irq_enable(rpm->irq);
	dev_info(dev,"RPM GLINK message RAM ready, RX %zu TX %zu bytes",rpm->rx.native.length,rpm->tx.native.length);
	return 0;
fail:
	cleanup=rpm_cleanup(rpm);
	if(cleanup){dev->remove_pending=true;return cleanup;}
	return r;
}

static int rpm_remove(device*dev){
	return rpm_cleanup(dev->data);
}

static of_match rpm_matches[]={
	{"qcom,glink-rpm",NULL},
	{"qcom,glink-rpm-native-xprt",NULL},
	{NULL,NULL},
};

static driver rpm_driver={
	.id="qcom-glink-rpm",
	.name="Qualcomm RPM GLINK message RAM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(glink_rpm),
	.probe=rpm_probe,
	.remove=rpm_remove,
	.of=rpm_matches,
	.features={.irq=true},
};
REGISTER_DRIVER(rpm_driver);
