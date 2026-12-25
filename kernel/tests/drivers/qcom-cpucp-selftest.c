/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "cpucp-test"
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/irq.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/mailbox.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<platform.h>
#include<stdlib.h>
#include<string.h>

static char test_dtb[128];
REGISTER_CMDLINE(cpucp_test_dtb){
	.key="cpucp_test_dtb=",.type=cmd_cb_str,.target.ptr=test_dtb,.val_len=sizeof(test_dtb),
};

static unsigned passed,failed;
static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

typedef struct cpucp_fixture{
	device dev;
	device_mem res[2];
	const driver*drv;
	fdt tree;
	irq_domain*domain;
	irq_chip chip;
	uint64_t rx[0x4c08/8],tx[0x300/8];
	uint64_t received;
	size_t length;
	unsigned hits;
	bool probed;
}cpucp_fixture;

static int translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(spec->param_count!=3||spec->param[0])return EINVAL;
	*hwirq=spec->param[1]+32U;
	*type=(irq_type)spec->param[2];
	return 0;
}

static int set_type(irq_data*data,irq_type type){(void)data;(void)type;return 0;}
static void mask_irq(irq_data*data){(void)data;}
static void received(mbox_client*client,const void*data,size_t length){
	cpucp_fixture*f=client->con_priv;
	f->hits++;
	f->length=length;
	f->received=0;
	memcpy(&f->received,data,MIN(length,sizeof(f->received)));
}

#if defined(__aarch64__)
#define RECEIVE_TEST_SGI 5U

typedef struct receive_race{
	mbox_chan*chan;
	unsigned received;
	bool stop;
}receive_race;

/* As a controller reports data from its own interrupt. */
static bool receive_irq(unsigned irq,void*arg){
	receive_race*r=arg;
	uint32_t value=1;
	(void)irq;
	if(!mbox_chan_received_data(r->chan,&value,sizeof(value)))
		__atomic_add_fetch(&r->received,1,__ATOMIC_RELAXED);
	return true;
}

static int receive_raise(void*arg){
	receive_race*r=arg;
	while(!__atomic_load_n(&r->stop,__ATOMIC_ACQUIRE)){
		(void)irq_send_ipi(RECEIVE_TEST_SGI,1);
		for(unsigned i=0;i<200;i++)cpu_relax();
	}
	return 0;
}

/* On the CPU that uses the channel: with interrupts on under its lock, that CPU waits for itself. */
static void receive_while_sending(mbox_chan*chan){
	receive_race r={.chan=chan};
	uint32_t doorbell=1;
	bool sent=true;
	int binding;
	if(!cpus_virt_map[1]||cpus_virt_map[1]->status!=CPU_RUNNING)return;
	if(task_get_cpu_binding(task_current(),&binding)||task_bind_cpu(task_current(),0))return;
	task_yield();
	if(irq_register(RECEIVE_TEST_SGI,receive_irq,&r,"mailbox-receive-test")){
		(void)task_bind_cpu(task_current(),binding);
		return;
	}
	irq_enable(RECEIVE_TEST_SGI);
	task*raise=task_create_kernel_ex("mailbox-receive",receive_raise,&r,TASK_PRIORITY_DEFAULT,false);
	bool started=raise&&!task_bind_cpu(raise,1)&&!task_start(raise);
	uint64_t until=timer_read_milliseconds()+300U;
	while(started&&sent&&timer_read_milliseconds()<until)
		sent=!mbox_send_message_wait(chan,&doorbell,sizeof(doorbell),100);
	__atomic_store_n(&r.stop,true,__ATOMIC_RELEASE);
	if(started)(void)selftest_task_join(raise,NULL);
	(void)irq_unregister(RECEIVE_TEST_SGI);
	(void)task_bind_cpu(task_current(),binding);
	check(started&&sent&&r.received>100U,"data comes in from the interrupt while messages go out");
}
#else
static void receive_while_sending(mbox_chan*chan){(void)chan;}
#endif

static int run_node(fdt tree,int node){
	static const irq_domain_ops ops={.translate=translate};
	cpucp_fixture*f=zalloc(sizeof(*f));
	mbox_client client={.rx_callback=received,.con_priv=f};
	mbox_chan*chan=NULL;
	mbox_controller*controller;
	of_node parent;
	uint64_t base,size,rx_mask,value=UINT64_C(0x8877665544332211);
	uint64_t keep=BIT(60);
	uint32_t mask=0,doorbell=0x12345678;
	unsigned channel,channels;
	int r=EINVAL,cleanup=0;
	bool downstream;
	if(!f)return ENOMEM;
	f->tree=tree;
	f->dev.of=(of_node){.fdt=&f->tree,.node=node};
	f->drv=driver_find_by_node(tree,node,&f->dev.of.match);
	if(!check(f->drv&&!strcmp(f->drv->id,"qcom-cpucp-mbox"),"match CPUCP DT binding"))goto out;
	downstream=of_is_compatible(&f->dev.of,"qcom,cpucp-v2");
	channels=downstream?8:3;
	(void)of_read_u32(&f->dev.of,"qcom,rx-chans",&mask);
	rx_mask=mask?:((UINT64_C(1)<<channels)-1U);
	channel=mask?(unsigned)__builtin_ctz(mask):channels-1;
	strlcpy(f->dev.id,"cpucp-fixture",sizeof(f->dev.id));
	f->dev.status=DEVICE_PROBING;
	f->dev.driver=f->drv;
	f->dev.data=zalloc(f->drv->data_size);
	if(!f->dev.data)goto out;
	for(unsigned i=0;i<2;i++){
		if(of_address_to_resource(&f->dev.of,i,&base,&size))goto out;
		int index=fdt_stringlist_search(tree,node,"reg-names","rx");
		bool rx=index<0?i==0:i==(unsigned)index;
		f->res[i]=(device_mem){.base=(uintptr_t)(rx?f->rx:f->tx),.length=size};
		if(size>(rx?sizeof(f->rx):sizeof(f->tx)))goto out;
	}
	f->res[0].next=&f->res[1];
	f->dev.res=f->res;
	if(of_irq_get_parent(&f->dev.of,&parent))goto out;
	f->chip=(irq_chip){.name="cpucp-fixture",.set_type=set_type,.disable=mask_irq,.enable=mask_irq};
	f->domain=irq_domain_create("cpucp-fixture",tree,parent.node,1024,&f->chip,&ops,f,NULL,0);
	if(!f->domain)goto out;
	mmio_write64(f->rx+0x4c00/8,keep);
	mmio_write64(f->rx+0x4000/8,keep);
	r=f->drv->probe(&f->dev);
	if(!check(!r,"probe real CPUCP driver against RAM resources"))goto out;
	f->probed=true;
	f->dev.status=DEVICE_STARTED;
	controller=mbox_controller_find(f->dev.id);
	if(!check(controller&&controller->num_chans==channels,"publish variant channel count"))goto out;
	check(mmio_read64(f->rx+0x4000/8)==(keep|rx_mask),"map owned RX channels without disturbing other users");
	mbox_spec spec={.controller=controller,.args_count=1,.args={channel}};
	chan=mbox_request_channel_by_spec(&client,&spec);
	if(!check(chan!=NULL,"request highest or masked CPUCP channel"))goto out;
	check(mmio_read64(f->rx+0x4c00/8)==(keep|BIT(channel)),"enable only requested receive channel");
	check(!mbox_send_message_wait(chan,&doorbell,sizeof(doorbell),100)&&
		mmio_read32((uint8_t*)f->tx+0x104+channel*8)==doorbell,"ring the correct channel doorbell and complete TX");
	mmio_write64((uint8_t*)f->rx+0x100+channel*8,value);
	mmio_write64(f->rx+0x4400/8,BIT(channel)|keep);
	check(!irq_dispatch_domain(f->domain,999,999),"unrelated IRQ has no action");
	unsigned irq;
	irq_type type;
	if(of_irq_get(&f->dev.of,0,&irq,&type))goto out;
	irq_data*data=irq_get_data(irq);
	if(!data)goto out;
	check(irq_dispatch_domain(f->domain,data->hwirq,data->hwirq)&&f->hits==1&&
		f->length==(downstream?8U:4U)&&f->received==(downstream?value:value>>32),
		"deliver the variant RX payload width and register offset");
	check(mmio_read64(f->rx+0x4800/8)==BIT(channel),"acknowledge only the handled RX bit");
	mmio_write64(f->rx+0x4400/8,keep);
	check(!irq_dispatch_domain(f->domain,data->hwirq,data->hwirq)&&f->hits==1,
		"ignore pending channels outside the assigned mask");
	receive_while_sending(chan);
	mbox_free_channel(chan);chan=NULL;
	check(mmio_read64(f->rx+0x4c00/8)==keep,"release channel without disabling other users");
	spec.args[0]=channels;
	check(!mbox_request_channel_by_spec(&client,&spec),"reject channels beyond the variant range");
	r=0;
out:
	if(chan)mbox_free_channel(chan);
	if(f->probed){
		cleanup=f->drv->remove(&f->dev);
		check(!cleanup&&mmio_read64(f->rx+0x4000/8)==keep&&
			mmio_read64(f->rx+0x4c00/8)==keep,"remove provider while preserving other RX users");
	}
	if(!cleanup&&f->domain){
		cleanup=irq_domain_dispose_mappings(f->domain);
		if(!cleanup)cleanup=irq_domain_remove(f->domain);
	}
	if(!cleanup){free(f->dev.data);free(f);}
	return cleanup?:r;
}

static int make_tree(fdt tree,size_t size,const char*compatible,bool reverse){
	int node;
	fdt32_t reg[]={cpu_to_fdt32(0x16430000),cpu_to_fdt32(0x4c08),
		cpu_to_fdt32(0x17830000),cpu_to_fdt32(0x300)};
	fdt32_t interrupts[]={0,cpu_to_fdt32(26),cpu_to_fdt32(4)};
	if(fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",1)||
		fdt_setprop_u32(tree,0,"#size-cells",1))return EINVAL;
	node=fdt_add_subnode(tree,0,"intc");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||
		fdt_setprop_u32(tree,node,"#interrupt-cells",3))return EINVAL;
	node=fdt_add_subnode(tree,0,"cpucp");
	if(reverse){
		fdt32_t t=reg[0];reg[0]=reg[2];reg[2]=t;
		t=reg[1];reg[1]=reg[3];reg[3]=t;
	}
	if(node<0||fdt_setprop_string(tree,node,"compatible",compatible)||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(tree,node,"reg-names",reverse?"tx\0rx":"rx\0tx",6)||
		fdt_setprop(tree,node,"interrupts",interrupts,sizeof(interrupts))||
		fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		fdt_setprop_u32(tree,node,"#mbox-cells",1))return EINVAL;
	return 0;
}

static int cpucp_selftest(void){
	static uint64_t storage[256];
	static const char*const compatibles[]={"qcom,sm8750-cpucp-mbox","qcom,x1e80100-cpucp-mbox","qcom,cpucp-v2"};
	passed=failed=0;
	for(unsigned i=0;i<ARRAY_SIZE(compatibles);i++){
		if(!check(!make_tree(storage,sizeof(storage),compatibles[i],i==1),"build CPUCP resource fixture"))break;
		check(!run_node(storage,of_path_offset(storage,"/cpucp")),"exercise CPUCP binding");
	}
	if(test_dtb[0]){
		file*handle=NULL;
		void*tree=NULL;
		size_t size,done;
		int r=file_open(NULL,&handle,test_dtb,FILE_READ),node=-1;
		if(!r)r=file_get_size(handle,&size);
		if(!r&&(size<sizeof(struct fdt_header)||size>4U*1024U*1024U))r=EINVAL;
		if(!r){tree=malloc(size);if(!tree)r=ENOMEM;}
		if(!r)r=file_read(handle,tree,size,&done);
		if(!r&&(done!=size||fdt_check_header(tree)||fdt_totalsize(tree)>size))r=EINVAL;
		if(handle)file_close(handle);
		if(check(!r,"load runtime FDT fixture")){
			unsigned nodes=0;
			while((node=of_node_offset_by_compatible(tree,node,"qcom,cpucp-v2"))>=0){
				if(!fdt_is_enabled(tree,node))continue;
				nodes++;
				check(!run_node(tree,node),"exercise unmodified runtime CPUCP node");
			}
			check(nodes>0,"runtime FDT contains CPUCP-v2");
		}
		free(tree);
	}
	log_info("CPUCP mailbox self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_cpucp,"qcom-cpucp","CPUCP mailbox binding and register semantics",cpucp_selftest,SELFTEST_DEFAULT);
