// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../drivers/connections/spi/qcom-geni-spi/geni-spi.h"
#include<kernel/core/of.h>
#undef TAG
#include "../../drivers/connections/i2c/qcom-geni-i2c/geni-i2c-private.h"
#undef TAG
#define TAG "geni-spi-dma-test"
#include<kernel/tests/selftest.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/handoff.h>

static unsigned passed,failed;
static bool block_unmap;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

typedef struct geni_dma_domain{
	iommu_domain core;
	struct{uint64_t iova,physical;}pages[4];
}geni_dma_domain;

typedef struct geni_dma_fixture{
	fdt tree;
	iommu_provider provider;
	device*devices[3];
	device se;
}geni_dma_fixture;

static iommu_domain*geni_dma_domain_alloc(iommu_provider*provider,device*consumer,
	const iommu_fwspec*specs,unsigned int count){
	geni_dma_domain*d=zalloc(sizeof(*d));
	(void)provider;(void)consumer;(void)specs;(void)count;
	if(!d)return NULL;
	d->core.private=d;
	d->core.aperture_end=UINT64_MAX;
	return &d->core;
}

static void geni_dma_domain_free(iommu_domain*domain){free(domain->private);}
static int geni_dma_attach(iommu_domain*domain,device*dev,const iommu_fwspec*spec,unsigned count){
	(void)domain;(void)dev;
	return count==1&&spec->args_count==1?0:EINVAL;
}
static int geni_dma_detach(iommu_domain*domain,device*dev){(void)domain;(void)dev;return 0;}

static int geni_dma_map(iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot){
	geni_dma_domain*d=domain->private;
	(void)prot;
	if(size!=PAGE_SIZE)return EINVAL;
	for(unsigned i=0;i<ARRAYLEN(d->pages);i++)if(d->pages[i].iova==iova)return EEXIST;
	for(unsigned i=0;i<ARRAYLEN(d->pages);i++)if(!d->pages[i].iova){
		d->pages[i]=(typeof(d->pages[i])){iova,physical};
		return 0;
	}
	return ENOSPC;
}

static size_t geni_dma_unmap(iommu_domain*domain,uint64_t iova,size_t size){
	geni_dma_domain*d=domain->private;
	if(block_unmap||size!=PAGE_SIZE)return 0;
	for(unsigned i=0;i<ARRAYLEN(d->pages);i++)if(d->pages[i].iova==iova){
		memzero(&d->pages[i],sizeof(d->pages[i]));
		return size;
	}
	return 0;
}

static uint64_t geni_dma_translate(iommu_domain*domain,uint64_t iova){
	geni_dma_domain*d=domain->private;
	for(unsigned i=0;i<ARRAYLEN(d->pages);i++)if(d->pages[i].iova&&
		iova>=d->pages[i].iova&&iova-d->pages[i].iova<PAGE_SIZE)
		return d->pages[i].physical+iova-d->pages[i].iova;
	return UINT64_MAX;
}

static const iommu_ops geni_dma_ops={
	.domain_alloc=geni_dma_domain_alloc,.domain_free=geni_dma_domain_free,
	.attach_dev=geni_dma_attach,.detach_dev=geni_dma_detach,
	.map=geni_dma_map,.unmap=geni_dma_unmap,.iova_to_phys=geni_dma_translate,
};

static int geni_dma_probe(device*dev){return iommu_attach_device(dev);}
static int geni_dma_remove(device*dev){return iommu_detach_device(dev);}
static const driver geni_dma_driver={
	.id="geni-dma-fixture",.name="GENI DMA stream fixture",.type=DRIVER_GENERIC,
	.probe=geni_dma_probe,.remove=geni_dma_remove,
};

static int geni_dma_stop(dma_chan*chan){return *(int*)chan->private;}
static const dma_device_ops geni_dma_engine_ops={.terminate_all=geni_dma_stop};

static int geni_handoff_dma_config(dma_chan*chan,const dma_slave_config*config){
	(void)chan;
	return config->direction==DMA_MEM_TO_DEV?0:EINVAL;
}

static dma_async_tx_descriptor*geni_handoff_dma_prep(dma_chan*chan,const dma_sg*sg,
	unsigned count,dma_transfer_direction direction,unsigned flags){
	(void)sg;(void)count;(void)direction;(void)flags;
	dma_async_tx_descriptor*desc=chan->private;
	*desc=(dma_async_tx_descriptor){.chan=chan,.cookie=DMA_COOKIE_INVALID};
	return desc;
}

static void geni_handoff_dma_issue(dma_chan*chan){
	dma_async_tx_descriptor*desc=chan->private;
	desc->callback(desc->callback_param);
}

static dma_status geni_handoff_dma_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state){
	dma_async_tx_descriptor*desc=chan->private;
	(void)state;
	return cookie==desc->cookie?DMA_TX_COMPLETE:DMA_TX_UNKNOWN;
}

static const dma_device_ops geni_handoff_dma_ops={
	.config=geni_handoff_dma_config,.prep_slave_sg=geni_handoff_dma_prep,
	.issue_pending=geni_handoff_dma_issue,.tx_status=geni_handoff_dma_status,
};

typedef struct geni_spi_bus_holder{
	mutex*lock;
	completion locked,release,done;
	int lock_result,wait_result;
}geni_spi_bus_holder;

static int geni_spi_bus_holder_task(void*context){
	geni_spi_bus_holder*holder=context;
	if(!(holder->lock_result=mutex_lock(holder->lock))){
		complete(&holder->locked);
		holder->wait_result=wait_for_completion_handoff(&holder->release);
		mutex_unlock(holder->lock);
	}else complete(&holder->locked);
	complete(&holder->done);
	return holder->lock_result;
}

typedef struct geni_spi_drain_call{
	device_handoff_plan*plan;
	completion done;
	int result;
}geni_spi_drain_call;

static int geni_spi_drain_task(void*context){
	geni_spi_drain_call*call=context;
	call->result=device_handoff_drain(call->plan);
	complete(&call->done);
	return 0;
}

static __attribute__((noinline)) void geni_spi_handoff_frozen_bus_test(
	geni_spi*d,geni_wrapper*wrapper
){
	geni_spi_bus_holder holder={.lock=&d->controller.bus_lock};
	geni_spi_drain_call call={.result=-1};
	task*holder_task=NULL,*drain_task=NULL;
	sched_handoff*scheduler=NULL;
	device_handoff_plan*plan=NULL;
	bool holder_started=false,holder_done=false;
	bool drain_started=false,drain_done=false,scheduler_active=false;
	int r=0,holder_code=0,drain_code=0,cleanup;
	completion_init(&holder.locked,"geni-spi-bus-held");
	completion_init(&holder.release,"geni-spi-bus-release");
	completion_init(&holder.done,"geni-spi-bus-done");
	completion_init(&call.done,"geni-spi-drain-done");
	holder_task=task_create_kernel_ex("geni-spi-bus-holder",geni_spi_bus_holder_task,
		&holder,TASK_PRIORITY_DEFAULT,false);
	check(holder_task!=NULL,"create a GENI SPI bus lock holder");
	if(!holder_task)goto out;
	holder_started=!task_start(holder_task);
	bool bus_held=holder_started&&!wait_for_completion_timeout(&holder.locked,1000);
	check(bus_held,"hold the GENI SPI bus lock before freezing");
	if(!bus_held)goto out;
	scheduler=sched_handoff_prepare();
	plan=device_handoff_prepare();
	check(scheduler&&plan,"prepare the frozen bus lock handoff");
	if(!scheduler||!plan)goto out;
	if((r=sched_handoff_begin(scheduler,1000)))goto begin_failed;
	scheduler_active=true;
	if((r=sched_handoff_freeze(scheduler,1000)))goto freeze_failed;
	check(holder_task->handoff_frozen&&mutex_is_locked(holder.lock),
		"handoff freeze preserves the SPI bus lock owner");
	if((r=sched_handoff_cancel(scheduler)))goto cancel_failed;
	scheduler_active=false;
	call.plan=plan;
	drain_task=task_create_kernel_ex("geni-spi-drain",geni_spi_drain_task,
		&call,TASK_PRIORITY_DEFAULT,false);
	check(drain_task!=NULL,"create the bounded GENI SPI drain caller");
	if(drain_task){
		drain_started=!task_start(drain_task);
		check(drain_started,"start the bounded GENI SPI drain caller");
	}
	if(drain_started){
		drain_done=!wait_for_completion_timeout(&call.done,1000);
		check(drain_done,"frozen SPI drain returns within the one-second test deadline");
	}
	if(!drain_done&&drain_started){
		complete_all(&holder.release);
		drain_done=!wait_for_completion_timeout(&call.done,1000);
	}
	goto out;
begin_failed:
	check(false,"begin the frozen bus lock handoff");
	goto out;
freeze_failed:
	check(false,"freeze the SPI bus lock holder");
cancel_failed:
	check(false,"cancel the machine freeze before the bounded drain");
out:
	if(scheduler){
		if(scheduler_active&&(cleanup=sched_handoff_cancel(scheduler)))
			check(false,"roll back the frozen bus lock handoff");
		if((cleanup=sched_handoff_destroy(scheduler)))
			check(false,"release the frozen bus lock handoff");
	}
	if(holder_started){
		complete_all(&holder.release);
		holder_done=!wait_for_completion_timeout(&holder.done,1000);
		int joined=task_join(holder_task,&holder_code);
		check(holder_done&&!joined&&!holder_code&&!holder.lock_result&&!holder.wait_result,
			"rollback resumes and releases the frozen SPI bus lock holder");
	}else if(holder_task)task_free(holder_task);
	if(drain_started){
		int joined=task_join(drain_task,&drain_code);
		check(drain_done&&!joined&&!drain_code,"join the bounded GENI SPI drain caller");
	}else if(drain_task)task_free(drain_task);
	check(call.result==ETIMEDOUT,"a frozen SPI bus lock holder makes handoff drain time out");
	check(call.result==ETIMEDOUT&&!d->handoff_draining&&(d->gpi_tx||d->gpi_rx)&&
		dma_device_has_mappings(wrapper->dev),
		"a timed-out drain rolls back and retains DMA coverage");
	if(plan&&(cleanup=device_handoff_destroy(plan)))
		check(false,"destroy the frozen bus lock handoff");
}

static __attribute__((noinline)) int geni_spi_handoff_test(geni_wrapper*wrapper,device*dma_dev){
	const driver*drv=driver_find_by_id("qcom-geni-spi");
	if(!drv)return ENODEV;
	uint32_t regs[SE_SPI_DEMUX_SEL/sizeof(uint32_t)+1]={0};
	clk_fixed_rate fixed;
	dma_async_tx_descriptor desc;
	dma_device engine={.dev=dma_dev,.ops=&geni_handoff_dma_ops,.lock=spinlock_initiator};
	dma_chan tx={.device=&engine,.private=&desc,.allocated=true};
	static geni_spi spi;
	device dev={.id="geni-spi-handoff-fixture",.driver=drv,.data=&spi,.status=DEVICE_STARTED,.lock=spinlock_initiator};
	device_handoff_plan*plan=NULL;
	uint8_t payload=0x5a;
	spi_device child={
		.name="geni-spi-handoff-client",.controller=&spi.controller,
		.max_speed_hz=1000000,.mode=SPI_CPHA,.bits_per_word=8,
	};
	spi=(geni_spi){.gpi_mode=true,.gpi_se_data=true,.tx_channel=&tx,.oversampling=1};
	spi.dev=&dev;
	spi.se=(geni_se){.dev=&dev,.wrapper=wrapper,.base=(void*)regs,.num_clk_levels=1,.clk_perf_tbl={1000000}};
	if(!(spi.se.clock=zalloc(sizeof(*spi.se.clock))))return ENOMEM;
	spi.se.clock->hw=clk_fixed_rate_init(&fixed,"geni-spi-handoff-clock",1000000);
	spi.controller=(spi_controller){
		.name="geni-spi-handoff",.bus_num=-1,.num_chipselect=1,.mode_bits=SPI_CPHA,.ops=&geni_spi_ops,.data=&spi,.dev=&dev,
	};
	completion_init(&spi.complete,"geni-spi-handoff");
	int r=spi_register_controller(&spi.controller);
	if(r||(r=geni_spi_register_handoff(&spi))||(r=spi_register_device(&child))){
		log_error("GPI handoff fixture setup failed: %s",strerror(r));
		goto out;
	}
	r=spi_write(&child,&payload,sizeof(payload));
	check(!r&&spi.gpi_tx&&spi.gpi_rx&&dma_device_has_mappings(wrapper->dev),
		"GPI transfer leaves both payloads mapped on the wrapper");
	if(r)goto out;
	geni_spi_handoff_frozen_bus_test(&spi,wrapper);
	plan=device_handoff_prepare();
	check(plan!=NULL,"handoff accepts the wrapper with retained GPI payloads");
	if(!plan){r=errno;goto out;}
	r=device_handoff_drain(plan);
	check(!r&&!spi.gpi_tx&&!spi.gpi_rx&&!dma_device_has_mappings(wrapper->dev),
		"drain retires both retained payloads and their wrapper mappings");
	if(r)goto out;
	geni_spi_write(&spi,SE_SPI_CPHA,0);
	check(spi_write(&child,&payload,sizeof(payload))==ESHUTDOWN,"draining GPI controller rejects a transfer");
	check(!geni_spi_read(&spi,SE_SPI_CPHA),"draining GPI controller rejects a message before programming registers");
	if((r=device_handoff_destroy(plan)))goto out;
	plan=NULL;
	r=spi_write(&child,&payload,sizeof(payload));
	check(!r&&spi.gpi_tx&&spi.gpi_rx,"handoff rollback restores successful GPI transfers");
	if(r)goto out;

	child.probing=true;
	r=driver_call_remove(&dev);
	child.probing=false;
	check(r==EBUSY&&dev.status==DEVICE_STARTED&&spi.controller.registered,
		"busy SPI child keeps its controller started after failed removal");
	plan=device_handoff_prepare();
	check(plan!=NULL,"failed controller removal leaves the wrapper covered for handoff");
	if(plan){
		if((r=device_handoff_destroy(plan)))goto out;
		plan=NULL;
	}
	block_unmap=true;
	r=driver_call_remove(&dev);
	block_unmap=false;
	check(r&&dev.status==DEVICE_STARTED&&dma_device_has_mappings(wrapper->dev),
		"failed DMA retirement leaves live wrapper mappings for retry");
	plan=device_handoff_prepare();
	check(plan!=NULL,"failed DMA retirement leaves the wrapper covered for handoff");
	r=0;
out:
	if(plan){
		int cleanup=device_handoff_destroy(plan);
		if(cleanup)return cleanup;
	}
	int cleanup=driver_call_remove(&dev);
	check(!cleanup&&dev.status==DEVICE_STOPPED&&!spi.handoff.registered&&!dma_device_has_mappings(wrapper->dev),
		"successful remove retires payload mappings and unregisters the participant");
	return r?:cleanup;
}

static void geni_spi_dma_binding(const char*compatible,bool se_data){
	fdt tree=zalloc(1024);
	of_match*match=NULL;
	const driver*drv=NULL;
	if(tree&&!fdt_create_empty_tree(tree,1024)){
		int node=fdt_add_subnode(tree,0,"spi");
		if(node>=0&&!fdt_setprop_string(tree,node,"compatible",compatible))
			drv=driver_find_by_node(tree,node,&match);
	}
	check(drv&&!strcmp(drv->id,"qcom-geni-spi")&&match&&!!match->data==se_data,
		"SPI binding selects its firmware payload stream");
	free(tree);
}

static void geni_spi_test_free_channel(dma_chan *chan)
{
	unsigned int *released = chan->private;
	(*released)++;
}

static const dma_device_ops geni_spi_test_engine_ops = {
	.free_chan_resources = geni_spi_test_free_channel,
};

static int geni_spi_gpi_mode_error(device *consumer, device *provider)
{
	unsigned int released = 0;
	dma_chan channels[] = {
		{ .private = &released },
		{ .private = &released },
	};
	dma_device engine = {
		.dev = provider,
		.name = "geni-spi-test-engine",
		.ops = &geni_spi_test_engine_ops,
		.channels = channels,
		.channel_count = ARRAYLEN(channels),
	};
	geni_spi spi = { .dev = consumer, .se = { .dev = consumer } };
	uint32_t *regs = zalloc(SE_DMA_GENERAL_CFG + sizeof(*regs));
	int r;
	if (!regs)
		return ENOMEM;
	r = dma_register_device(&engine);
	if (r)
		goto free_regs;
	check(geni_spi_setup_gpi(&spi) == EINVAL,
		"SPI reports GPI mode selection failure");
	check(released == 2 && !channels[0].allocated && !channels[1].allocated &&
		!spi.tx_channel && !spi.rx_channel && !spi.gpi_mode,
		"SPI releases both channels after mode selection fails");
	spi.se.base=(uint8_t*)regs;
	regs[SE_GENI_DMA_MODE_EN/sizeof(*regs)]=GENI_DMA_MODE_EN;
	regs[SE_GSI_EVENT_EN/sizeof(*regs)]=UINT32_MAX;
	check(!geni_se_select_mode(&spi.se,GENI_SE_FIFO)&&
		!regs[SE_GENI_DMA_MODE_EN/sizeof(*regs)]&&
		!regs[SE_GSI_EVENT_EN/sizeof(*regs)]&&
		(regs[SE_GENI_M_IRQ_EN/sizeof(*regs)]&M_TX_FIFO_WATERMARK_EN),
		"SPI can select FIFO mode after failed GPI setup");
	r=dma_unregister_device(&engine);
free_regs:
	free(regs);
	return r;
}

static __attribute__((noinline)) int geni_i2c_dma_stream_test(void){
	static unsigned serial;
	/* Device tombstones retain the fixture's OF storage. */
	geni_dma_fixture*f=zalloc(sizeof(*f));
	dma_addr_t ring_dma=UINT64_MAX;
	void*ring=NULL;
	geni_i2c i2c={.gpi_mode=true};
	geni_wrapper wrapper={0};
	int tx_stop=0,rx_stop=0;
	dma_device engine={.ops=&geni_dma_engine_ops};
	dma_chan tx={.device=&engine,.private=&tx_stop};
	dma_chan rx={.device=&engine,.private=&rx_stop};
	geni_spi spi={.gpi_mode=true,.gpi_se_data=true,.tx_channel=&tx,.rx_channel=&rx};
	int r=ENOMEM;
	if(!f)return r;
	f->tree=zalloc(4096);
	if(!f->tree)return r;
	if(fdt_create_empty_tree(f->tree,4096))return EINVAL;
	for(unsigned i=0;i<3;i++){
		char name[24];
		snprintf(name,sizeof(name),"stream-%u",i);
		int node=fdt_add_subnode(f->tree,0,name);
		if(node<0)return EINVAL;
		if(!i){
			if(fdt_setprop_u32(f->tree,node,"phandle",1)||
				fdt_setprop_u32(f->tree,node,"#iommu-cells",1))return EINVAL;
		}else{
			fdt32_t spec[]={cpu_to_fdt32(1),cpu_to_fdt32(i)};
			fdt32_t geometry[]={cpu_to_fdt32(i==1?0x40000000:0x100000),cpu_to_fdt32(0x100000)};
			if(fdt_setprop(f->tree,node,"iommus",spec,sizeof(spec))||
				fdt_setprop(f->tree,node,"qcom,iommu-geometry",geometry,sizeof(geometry)))return EINVAL;
		}
	}
	int dma_node = fdt_path_offset(f->tree, "/stream-2");
	fdt32_t dmas[] = { cpu_to_fdt32(2), cpu_to_fdt32(0),
			  cpu_to_fdt32(2), cpu_to_fdt32(1) };
	if (dma_node < 0 || fdt_setprop_u32(f->tree, dma_node, "phandle", 2) ||
	    fdt_setprop_u32(f->tree, dma_node, "#dma-cells", 1))
		return EINVAL;
	int spi_node = fdt_add_subnode(f->tree, 0, "spi-dma-consumer");

	if (spi_node < 0 || fdt_setprop(f->tree, spi_node, "dmas", dmas, sizeof(dmas)) ||
	    fdt_setprop(f->tree, spi_node, "dma-names", "tx\0rx", sizeof("tx\0rx")))
		return EINVAL;
	f->se.of.fdt = &f->tree;
	f->se.of.node = spi_node;

	for(unsigned i=0;i<3;i++){
		char path[24];
		snprintf(path,sizeof(path),"/stream-%u",i);
		device*dev=f->devices[i]=device_create_by_driver(&geni_dma_driver);
		if(!dev)goto out;
		snprintf(dev->id,sizeof(dev->id),"geni-dma-stream-%u",serial++);
		dev->of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,path)};
		if((r=device_register(drv_system,dev))||(r=driver_call_probe(dev)))goto out;
		if(!i){
			f->provider=(iommu_provider){.dev=dev,.ops=&geni_dma_ops,.iommu_cells=1};
			if((r=iommu_provider_register(&f->provider)))goto out;
		}
	}
	wrapper.dev=f->devices[1];engine.dev=f->devices[2];
	f->se.parent=wrapper.dev;
	i2c.dev=&f->se;i2c.se.dev=&f->se;i2c.se.wrapper=&wrapper;i2c.tx_channel=&tx;i2c.rx_channel=&rx;
	spi.se=i2c.se;
	ring=dma_alloc_coherent(engine.dev,PAGE_SIZE,&ring_dma);
	if(!ring){r=ENOMEM;goto out;}
	check(ring_dma>=0x100000&&ring_dma<0x200000,
		"GPI descriptor ring uses the provider aperture");
	for(unsigned read=0;read<2;read++){
		if((r=geni_i2c_gpi_alloc_buffer(&i2c,16,read)))goto out;
		uint64_t physical=mm_virt_to_phys((uintptr_t)i2c.gpi_buffer);
		check(i2c.gpi_address>=0x40000000&&i2c.gpi_address<0x40100000,
			"I2C payload allocation obeys the SE aperture");
		check(iommu_iova_to_phys_device(wrapper.dev,i2c.gpi_address)==physical,
			"I2C GPI payload is reachable through the SE stream");
		check(iommu_iova_to_phys_device(engine.dev,i2c.gpi_address)==UINT64_MAX,
			"I2C payload does not alias the GPI descriptor domain");
		check(!dma_sync_coherent(wrapper.dev,i2c.gpi_buffer,i2c.gpi_address,16),
			"I2C payload uses the owned coherent ownership contract");
		void*i2c_buffer=i2c.gpi_buffer;
		dma_addr_t i2c_address=i2c.gpi_address;
		block_unmap=true;
		check(geni_i2c_gpi_recover(&i2c)==EIO&&i2c.gpi_buffer==i2c_buffer&&
			i2c.gpi_address==i2c_address&&i2c.gpi_length==16,
			"I2C retains its coherent handle when IOMMU retirement fails");
		check(!i2c.gpi_recovering,
			"I2C clears the recovery latch after IOMMU retirement fails");
		check(geni_i2c_gpi_alloc_buffer(&i2c,16,read)==EBUSY,
			"I2C cannot overwrite a retained coherent allocation");
		block_unmap=false;
		if((r=geni_i2c_gpi_recover(&i2c)))goto out;
		uint8_t payload[16];
		memset(payload,0x5a,sizeof(payload));
		spi_transfer transfer={.len=sizeof(payload),.tx_buf=read?NULL:payload,.rx_buf=read?payload:NULL};
		if((r=geni_spi_gpi_alloc_buffers(&spi,&transfer)))goto out;
		check(!memcmp(spi.gpi_tx,read?(uint8_t[16]){0}:payload,sizeof(payload)),
			"SPI owns a TX copy or zeroed dummy clocks for RX");
		check(!dma_sync_coherent(wrapper.dev,spi.gpi_tx,spi.tx_dma,sizeof(payload))&&
			(!spi.gpi_rx||!dma_sync_coherent(wrapper.dev,spi.gpi_rx,spi.rx_dma,sizeof(payload))),
			"SPI payloads use the owned coherent ownership contract");
		void*buffer=read?spi.gpi_rx:spi.gpi_tx;
		dma_addr_t address=read?spi.rx_dma:spi.tx_dma;
		check(address>=0x40000000&&address<0x40100000&&
			iommu_iova_to_phys_device(wrapper.dev,address)==mm_virt_to_phys((uintptr_t)buffer)&&
			iommu_iova_to_phys_device(engine.dev,address)==UINT64_MAX,
			"SPI payload uses its SE aperture in both directions");
		tx_stop=EIO;
		check(geni_spi_gpi_recover(&spi)==EIO&&(read?spi.gpi_rx:spi.gpi_tx)==buffer,
			"SPI retains its payload when TX cannot stop");
		tx_stop=0;rx_stop=EIO;
		check(geni_spi_gpi_recover(&spi)==EIO&&(read?spi.gpi_rx:spi.gpi_tx)==buffer,
			"SPI retains its payload when RX cannot stop");
		rx_stop=0;
		check(geni_spi_gpi_alloc_buffers(&spi,&transfer)==EBUSY,
			"SPI cannot reuse a payload while DMA may still own it");
		check(!geni_spi_gpi_recover(&spi)&&!spi.gpi_active&&spi.gpi_tx&&spi.gpi_rx&&
			spi.gpi_length==GENI_SPI_GPI_MIN_BUFFER&&
			iommu_iova_to_phys_device(wrapper.dev,address)==mm_virt_to_phys((uintptr_t)buffer),
			"SPI recovery stops DMA and keeps both payloads mapped for reuse");
		if((r=geni_spi_gpi_alloc_buffers(&spi,&transfer)))goto out;
		check(spi.gpi_active&&(read?spi.gpi_rx:spi.gpi_tx)==buffer&&(read?spi.rx_dma:spi.tx_dma)==address,
			"SPI reuses its payloads for the next transfer");
		if((r=geni_spi_gpi_recover(&spi)))goto out;
		block_unmap=true;
		check(geni_spi_gpi_free_buffers(&spi)&&spi.gpi_length==GENI_SPI_GPI_MIN_BUFFER&&
			iommu_iova_to_phys_device(wrapper.dev,address)==mm_virt_to_phys((uintptr_t)buffer),
			"SPI retains its coherent handle when IOMMU retirement fails");
		block_unmap=false;
		check(!geni_spi_gpi_free_buffers(&spi)&&!spi.gpi_tx&&!spi.gpi_rx&&!spi.gpi_length,
			"SPI release retires both owned buffers after DMA stops");
	}
	check(iommu_iova_to_phys_device(engine.dev,ring_dma)==mm_virt_to_phys((uintptr_t)ring),
		"payload retirement preserves the live GPI ring mapping");
	dma_free_coherent(engine.dev,PAGE_SIZE,ring,ring_dma);
	ring=NULL;
	r=geni_spi_handoff_test(&wrapper,engine.dev);
	if(!r)r=geni_spi_gpi_mode_error(&f->se,engine.dev);
out:
	block_unmap=false;tx_stop=rx_stop=0;
	if(i2c.gpi_buffer){int cleanup=geni_i2c_gpi_recover(&i2c);if(cleanup)return cleanup;}
	if(spi.gpi_tx||spi.gpi_rx){
		int cleanup=geni_spi_gpi_recover(&spi);
		if(!cleanup)cleanup=geni_spi_gpi_free_buffers(&spi);
		if(cleanup)return cleanup;
	}
	if(ring)dma_free_coherent(engine.dev,PAGE_SIZE,ring,ring_dma);
	for(unsigned i=3;i>1;i--)if(f->devices[i-1]){
		int cleanup=device_unregister(f->devices[i-1]);
		if(cleanup)return cleanup;
	}
	if(f->provider.registered){int cleanup=iommu_provider_unregister(&f->provider);if(cleanup)return cleanup;}
	if(f->devices[0]){int cleanup=device_unregister(f->devices[0]);if(cleanup)return cleanup;}
	return r;
}

static int geni_spi_dma_selftest(void){
	static device wrapper_dev={.id="se-wrapper-fixture"};
	static device engine_dev={.id="dma-provider-fixture"};
	static device se_dev={.id="se-fixture",.parent=&wrapper_dev};
	geni_wrapper wrapper={.dev=&wrapper_dev};
	dma_device engine={.dev=&engine_dev};
	dma_chan tx={.device=&engine};
	static geni_spi spi;
	spi=(geni_spi){.se={.dev=&se_dev,.wrapper=&wrapper},.tx_channel=&tx};
	passed=failed=0;
	geni_spi_dma_binding("qcom,geni-spi",false);
	geni_spi_dma_binding("qcom,spi-geni",true);
	check(geni_spi_dma_device(&spi)==&wrapper_dev,
		"SE DMA maps through its wrapper even when a channel is present");
	spi.gpi_mode=true;
	check(geni_spi_dma_device(&spi)==&engine_dev,
		"GPI maps through the channel provider's distinct IOMMU stream");
	spi.gpi_se_data=true;
	check(geni_spi_dma_device(&spi)==&wrapper_dev,"downstream GPI SPI maps payloads through its wrapper");
	spi.tx_channel=NULL;
	check(!geni_spi_dma_device(&spi),"downstream GPI SPI still requires its DMA channel");
	spi.gpi_se_data=false;
	spi.tx_channel=NULL;
	check(!geni_spi_dma_device(&spi),"missing GPI channel cannot fall back to the SE stream");
	spi.tx_channel=&tx;
	tx.device=NULL;
	check(!geni_spi_dma_device(&spi),"missing DMA engine cannot silently select direct DMA");
	tx.device=&engine;
	engine.dev=NULL;
	check(!geni_spi_dma_device(&spi),"missing provider device is rejected");
	spi.gpi_mode=false;
	check(geni_spi_dma_device(&spi)==&wrapper_dev,
		"returning to SE DMA restores the wrapper's mapping context");
	geni_i2c i2c={.se={.dev=&se_dev,.wrapper=&wrapper},.tx_channel=&tx};
	check(geni_i2c_dma_device(&i2c)==&wrapper_dev,"I2C SE DMA keeps its wrapper");
	engine.dev=&engine_dev;
	i2c.gpi_mode=true;
	check(geni_i2c_dma_device(&i2c)==&wrapper_dev,"I2C GPI payload uses its SE wrapper stream");
	i2c.tx_channel=NULL;
	check(!geni_i2c_dma_device(&i2c),"I2C GPI cannot silently select direct DMA");
	int r=geni_i2c_dma_stream_test();
	check(!r,"distinct I2C payload and GPI descriptor domains clean up");
	log_info("GENI SPI DMA self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(geni_spi_dma,"geni-spi-dma",
	"GENI SPI DMA master selection",geni_spi_dma_selftest,SELFTEST_DEFAULT);
