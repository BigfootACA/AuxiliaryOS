/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "geni-i2c-private.h"
#include<kernel/soc/cpu.h>
#include<kernel/task/signal.h>
#include<kernel/soc/iommu.h>

static void geni_i2c_gpi_dump(void*arg){
	geni_i2c*d=arg;
	char line[160];
	if(!d->gpi_diag||!d->gpi_mode||!d->current)return;
	int length=snprintf(line,sizeof(line),"WARN: %s: SE snapshot begin resources %u\n",d->dev->id,d->resources_on);
	if(length>0)geni_i2c_probe_trace(line);
	const unsigned offsets[]={GENI_FW_REVISION_RO,SE_GENI_STATUS,GENI_SER_M_CLK_CFG,
		SE_GENI_CLK_SEL,SE_GENI_DMA_MODE_EN,SE_GSI_EVENT_EN,SE_GENI_M_CMD0,
		SE_GENI_M_IRQ_STATUS,SE_GENI_S_IRQ_STATUS,SE_DMA_TX_IRQ_STAT,SE_DMA_RX_IRQ_STAT};
	for(unsigned i=0;i<ARRAYLEN(offsets);i++){
		length=snprintf(line,sizeof(line),"WARN: %s: SE reg %#x = %#x\n",d->dev->id,offsets[i],geni_i2c_read(d,offsets[i]));
		if(length>0)geni_i2c_probe_trace(line);
	}
}

static void geni_i2c_trace_clock(geni_i2c*d,clk*clock){
	char line[192];
	if(!clock||!clock->hw)return;
	int length=snprintf(line,sizeof(line),"WARN: %s: clock %s refs %u/%u hw refs %u/%u enabled %d rate %"FMT_U64"\n",
		d->dev->id,clock->hw->name,clock->prepare_count,clock->enable_count,
		clock->hw->prepare_count,clock->hw->enable_count,clk_is_enabled(clock),clk_get_rate(clock));
	if(length>0)geni_i2c_probe_trace(line);
}

static void geni_i2c_gpi_trace(geni_i2c*d,const char*phase,int result){
	cpu*c=cpu_get_current();
	task*t=task_current();
	signal_state*s=t?t->signals:NULL;
	bool pending=s&&(__atomic_load_n(&s->pending,__ATOMIC_RELAXED)&
		~__atomic_load_n(&s->blocked,__ATOMIC_RELAXED));
	char line[224];
	int length=snprintf(line,sizeof(line),"WARN: %s: GPI %s result %d CPU %u pid %d irqs %u depth %u block %u signal %u\n",
		d->dev->id,phase,result,c?(unsigned)c->index:UINT_MAX,t?(int)t->pid:-1,
		irq_enabled(),c?c->atomic_depth:0,sched_can_block(),pending);
	if(length>0)geni_i2c_probe_trace(line);
}

static void geni_i2c_gpi_callback(void*arg){
	geni_i2c*d=arg;
	if(d){
		if(d->gpi_diag&&__atomic_load_n(&d->gpi_recovering,__ATOMIC_ACQUIRE))geni_i2c_gpi_trace(d,"callback complete begin",0);
		complete(&d->complete);
		if(d->gpi_diag&&__atomic_load_n(&d->gpi_recovering,__ATOMIC_ACQUIRE))geni_i2c_gpi_trace(d,"callback complete returned",0);
	}
}

static void geni_i2c_gpi_step(geni_i2c*d,const char*phase,int result){
	if(d->gpi_diag&&__atomic_load_n(&d->gpi_recovering,__ATOMIC_ACQUIRE))geni_i2c_gpi_trace(d,phase,result);
}

static int geni_i2c_gpi_stop(geni_i2c*d){
	bool paired=qcom_gpi_channels_paired(d->tx_channel,d->rx_channel);
	int tx,rx=0;
	geni_i2c_gpi_step(d,"terminate TX begin",paired);
	tx=dmaengine_terminate_all(d->tx_channel);
	geni_i2c_gpi_step(d,"terminate TX returned",tx);
	if(!paired){
		geni_i2c_gpi_step(d,"terminate RX begin",0);
		rx=dmaengine_terminate_all(d->rx_channel);
		geni_i2c_gpi_step(d,"terminate RX returned",rx);
	}
	return tx?:rx;
}

static void geni_i2c_gpi_free_buffer(geni_i2c*d){
	geni_i2c_gpi_step(d,"buffer unmap begin",0);
	dma_unmap_single(geni_i2c_dma_device(d),d->gpi_address,d->gpi_length,
		d->gpi_read?DMA_FROM_DEVICE:DMA_TO_DEVICE);
	geni_i2c_gpi_step(d,"buffer unmap returned",0);
	geni_i2c_gpi_step(d,"buffer free begin",0);
	mm_mem_free(d->gpi_buffer);
	geni_i2c_gpi_step(d,"buffer free returned",0);
	d->gpi_buffer=NULL;
	d->gpi_length=0;
	geni_i2c_gpi_step(d,"buffer cleared",0);
}

int geni_i2c_gpi_alloc_buffer(geni_i2c*d,size_t length,bool read){
	device*owner=geni_i2c_dma_device(d);
	if(!owner)return ENODEV;
	uint64_t mask=owner->dma_mask?:UINT64_MAX;
	bool translated=iommu_device_is_attached(owner)&&!iommu_device_dma_direct(owner);
	int r=0;
	if(!length||length>SIZE_MAX-(PAGE_SIZE-1U))return EINVAL;
	d->gpi_buffer=translated?mm_mem_alloc_align(PAGE_SIZE,round_up(length,PAGE_SIZE)):
		mm_mem_alloc_align_below(PAGE_SIZE,round_up(length,PAGE_SIZE),(uintn_t)mask);
	if(!d->gpi_buffer)return ENOMEM;
	d->gpi_length=length,d->gpi_read=read;
	d->gpi_address=dma_map_single(owner,d->gpi_buffer,length,
		read?DMA_FROM_DEVICE:DMA_TO_DEVICE);
	if(d->gpi_address==UINT64_MAX){
		mm_mem_free(d->gpi_buffer);
		d->gpi_buffer=NULL;
		return EIO;
	}
	/* Check the DMA owner's page table before hardware can consume the TRE. */
	if(d->gpi_diag&&translated)for(size_t offset=0;offset<length;offset+=PAGE_SIZE){
		uint64_t physical=mm_virt_to_phys((uintptr_t)d->gpi_buffer+offset);
		if(iommu_iova_to_phys_device(owner,d->gpi_address+offset)!=physical){
			r=EFAULT;
			break;
		}
	}
	if(d->gpi_diag&&!d->gpi_wait_trace){
		char line[256];
		device*provider=iommu_device_provider(owner);
		uint64_t physical=mm_virt_to_phys((uintptr_t)d->gpi_buffer);
		int size=snprintf(line,sizeof(line),"WARN: %s: GPI DMA owner %s mask %#"FMT_H64" IOMMU %s translated %u IOVA %#"FMT_H64" phys %#"FMT_H64" walk %#"FMT_H64" verified %u\n",
			d->dev->id,owner->id,mask,provider?provider->id:"none",translated,d->gpi_address,physical,
			translated?iommu_iova_to_phys_device(owner,d->gpi_address):physical,!r);
		if(size>0)geni_i2c_probe_trace(line);
	}
	if(r){
		geni_i2c_gpi_free_buffer(d);
		return r;
	}
	return 0;
}

int geni_i2c_gpi_recover(geni_i2c*d){
	int r;
	if(!d->gpi_buffer)return 0;
	__atomic_store_n(&d->gpi_recovering,true,__ATOMIC_RELEASE);
	geni_i2c_gpi_step(d,"retained buffer recovery begin",0);
	if((r=geni_i2c_gpi_stop(d))!=0)return r;
	geni_i2c_gpi_free_buffer(d);
	geni_i2c_gpi_step(d,"retained buffer recovery returned",0);
	__atomic_store_n(&d->gpi_recovering,false,__ATOMIC_RELEASE);
	return 0;
}

int geni_i2c_wait_gpi(geni_i2c*d,dma_cookie_t cookie){
	dma_status status;
	dma_tx_state state={0};
	bool trace=d->gpi_diag&&!d->gpi_wait_trace;
	int r;
	d->gpi_wait_trace=true;
	if(trace)geni_i2c_gpi_trace(d,"wait enter",0);
	/* A pending signal stays pending until this syscall returns. */
	r=sched_can_block()?wait_for_completion_timeout(
		&d->complete,d->adapter.timeout_ms?:GENI_I2C_TIMEOUT_MS
	):EAGAIN;
	if(trace)geni_i2c_gpi_trace(d,"wait returned",r);
	if(r)return r;
	status=dmaengine_tx_status(
		(d->current->flags&I2C_M_RD)?d->rx_channel:d->tx_channel,cookie,&state
	);
	if(status==DMA_TX_ERROR)return state.error?:EIO;
	if(status==DMA_TX_UNKNOWN)return EIO;
	return 0;
}

static int geni_i2c_gpi_one(geni_i2c*d,i2c_msg*msg,bool first,bool last){
	dma_slave_config config={0};
	gpi_i2c_config peripheral={0};
	dma_async_tx_descriptor*tx=NULL,*rx=NULL;
	dma_sg tx_sg={0},rx_sg={0};
	dma_addr_t mapped=UINT64_MAX;
	dma_cookie_t tx_cookie=DMA_COOKIE_INVALID,rx_cookie=DMA_COOKIE_INVALID;
	bool read=msg->flags&I2C_M_RD;
	device*dma_dev=geni_i2c_dma_device(d);
	bool retain=false;
	bool trace=d->gpi_diag&&!d->gpi_trace;
	int r;
	if(!dma_dev)return ENODEV;
	if(!msg->len)return ENOTSUP;
	if(trace){
		char line[160];
		int length=snprintf(line,sizeof(line),"WARN: %s: first GPI transfer prepare addr %#x len %u read %u\n",
			d->dev->id,msg->addr,msg->len,read);
		d->gpi_trace=true;
		if(length>0)geni_i2c_probe_trace(line);
	}
	if((r=geni_i2c_gpi_recover(d))!=0)return r;
	completion_reinit(&d->complete);
	peripheral.set_config=true;
	peripheral.pack_enable=3U;
	peripheral.cycle_count=d->timing->cycle;
	peripheral.high_count=d->timing->high;
	peripheral.low_count=d->timing->low;
	peripheral.clk_div=d->timing->divider;
	peripheral.addr=(uint8_t)msg->addr;
	peripheral.stretch=!last;
	peripheral.rx_len=msg->len;
	config.peripheral_config=&peripheral;
	config.peripheral_size=sizeof(peripheral);
	if((r=geni_i2c_gpi_alloc_buffer(d,msg->len,read))!=0)return r;
	mapped=d->gpi_address;
	if(!read)memcpy(d->gpi_buffer,msg->buf,msg->len);
	dma_sync_single_for_device(dma_dev,mapped,msg->len,read?DMA_FROM_DEVICE:DMA_TO_DEVICE);
	if(read){
		peripheral.set_config=false,peripheral.op=I2C_READ;
		config.direction=DMA_DEV_TO_MEM;
		if((r=dmaengine_slave_config(d->rx_channel,&config))!=0)goto out;
		rx_sg=(dma_sg){.addr=mapped,.len=msg->len};
		rx=dmaengine_prep_slave_sg(
			d->rx_channel,&rx_sg,1,DMA_DEV_TO_MEM,
			DMA_PREP_INTERRUPT|DMA_CTRL_ACK
		);
		if(!rx){
			r=EIO;
			goto out;
		}
		peripheral.set_config=true,peripheral.op=I2C_WRITE;
		peripheral.multi_msg=true;
		peripheral.lock_bus=d->shared&&first;
		peripheral.unlock_bus=d->shared&&last;
		config.direction=DMA_MEM_TO_DEV;
		if((r=dmaengine_slave_config(d->tx_channel,&config))!=0)goto out;
		tx_sg=(dma_sg){.addr=0,.len=msg->len};
		tx=dmaengine_prep_slave_sg(d->tx_channel,&tx_sg,1,DMA_MEM_TO_DEV,DMA_CTRL_ACK);
		if(!tx){
			r=EIO;
			goto out;
		}
		rx->callback=geni_i2c_gpi_callback,rx->callback_param=d;
	}else{
		peripheral.op=I2C_WRITE,peripheral.multi_msg=false;
		peripheral.lock_bus=d->shared&&first;
		peripheral.unlock_bus=d->shared&&last;
		config.direction=DMA_MEM_TO_DEV;
		if((r=dmaengine_slave_config(d->tx_channel,&config))!=0)goto out;
		tx_sg=(dma_sg){.addr=mapped,.len=msg->len};
		tx=dmaengine_prep_slave_sg(
			d->tx_channel,&tx_sg,1,DMA_MEM_TO_DEV,
			DMA_PREP_INTERRUPT|DMA_CTRL_ACK
		);
		if(!tx){
			r=EIO;
			goto out;
		}
		tx->callback=geni_i2c_gpi_callback,tx->callback_param=d;
	}
	if(rx)rx_cookie=dmaengine_submit(rx);
	if(rx&&rx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	tx_cookie=dmaengine_submit(tx);
	if(tx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	d->current=msg,d->tx_cookie=tx_cookie,d->rx_cookie=rx_cookie;
	if(trace){
		char line[224];
		uint32_t master=UINT32_MAX,slave=UINT32_MAX;
		(void)of_read_u32(&d->se.wrapper->dev->of,"qcom,bus-mas-id",&master);
		(void)of_read_u32(&d->se.wrapper->dev->of,"qcom,bus-slv-id",&slave);
		int length=snprintf(line,sizeof(line),"WARN: %s: ICC declared %u legacy master/slave %u/%u, bandwidth %s refs %u memory %u/%u kB/s max_set_bw_ms %"FMT_U64"\n",
			d->dev->id,geni_i2c_has_property(d,"interconnects"),master,slave,
			d->se.icc_paths[2]?"managed":"unmanaged",d->se.icc_refs,
			d->se.icc_average[2],d->se.icc_peak[2],d->se.icc_max_set_bw_ms);
		if(length>0)geni_i2c_probe_trace(line);
		geni_i2c_trace_clock(d,d->se.clock);
		for(unsigned i=0;i<GENI_MAX_WRAPPER_CLOCKS;i++)geni_i2c_trace_clock(d,d->se.bus_clocks[i]);
		for(unsigned i=0;i<d->se.wrapper->num_clocks;i++)geni_i2c_trace_clock(d,d->se.wrapper->clocks[i]);
		geni_i2c_gpi_dump(d);
	}
	if(rx)dma_async_issue_pending(d->rx_channel);
	dma_async_issue_pending(d->tx_channel);
	if(trace)geni_i2c_gpi_trace(d,"issue caller returned",0);
	r=geni_i2c_wait_gpi(d,read?rx_cookie:tx_cookie);
stop:
	if(r)__atomic_store_n(&d->gpi_recovering,true,__ATOMIC_RELEASE);
	geni_i2c_gpi_step(d,"transfer cleanup begin",r);
	if(r){
		int stopped;
		dev_error(d->dev,"GPI transfer failed: %s, DMA owner %s address %#"FMT_H64,
			r==ENXIO?"NACK":strerror(r),dma_dev->id,mapped);
		stopped=geni_i2c_gpi_stop(d);
		retain=stopped!=0;
		if(retain)dev_error(d->dev,"GPI DMA did not stop (%d), retaining buffer %#"FMT_H64,
			stopped,mapped);
	}
out:
	if(r)__atomic_store_n(&d->gpi_recovering,true,__ATOMIC_RELEASE);
	geni_i2c_gpi_step(d,"clear current begin",r);
	d->current=NULL;
	geni_i2c_gpi_step(d,"clear current returned",r);
	if(tx&&tx_cookie==DMA_COOKIE_INVALID){
		geni_i2c_gpi_step(d,"unsubmitted TX free begin",0);
		int freed=dmaengine_desc_free(tx);
		geni_i2c_gpi_step(d,"unsubmitted TX free returned",freed);
	}
	if(rx&&rx_cookie==DMA_COOKIE_INVALID){
		geni_i2c_gpi_step(d,"unsubmitted RX free begin",0);
		int freed=dmaengine_desc_free(rx);
		geni_i2c_gpi_step(d,"unsubmitted RX free returned",freed);
	}
	if(!retain){
		geni_i2c_gpi_step(d,"buffer sync CPU begin",read);
		dma_sync_single_for_cpu(dma_dev,mapped,msg->len,read?DMA_FROM_DEVICE:DMA_TO_DEVICE);
		geni_i2c_gpi_step(d,"buffer sync CPU returned",0);
		if(!r&&read){
			geni_i2c_gpi_step(d,"RX copy begin",0);
			memcpy(msg->buf,d->gpi_buffer,msg->len);
			geni_i2c_gpi_step(d,"RX copy returned",0);
		}
		geni_i2c_gpi_free_buffer(d);
		if(r&&d->gpi_diag)dev_info(d->dev,"GPI recovery completed and DMA buffer released");
	}
	geni_i2c_gpi_step(d,"transfer cleanup returned",r);
	__atomic_store_n(&d->gpi_recovering,false,__ATOMIC_RELEASE);
	return r;
}

static int geni_i2c_gpi_xfer(geni_i2c*d,i2c_msg*msgs,int count,int*done){
	int r;
	if(!sched_can_block())
		return EAGAIN;
	for(int i=0;i<count;i++){
		if((r=geni_i2c_gpi_one(d,&msgs[i],i==0,i+1==count))!=0)return r;
		*done=i+1;
	}
	return 0;
}

static int geni_i2c_validate(i2c_msg*msgs,int count){
	const uint16_t unsupported=I2C_M_TEN|I2C_M_RECV_LEN|I2C_M_NO_RD_ACK|
		I2C_M_REV_DIR_ADDR|I2C_M_NOSTART;
	if(!msgs||count<=0)return EINVAL;
	for(int i=0;i<count;i++)if(
		msgs[i].addr>0x7fU||(msgs[i].len&&!msgs[i].buf)||
		(msgs[i].flags&unsupported)
	)return ENOTSUP;
	return 0;
}

static int geni_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	geni_i2c*d;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	*done=0;
	if((r=geni_i2c_validate(msgs,count))!=0)return r;
	if(d->gpi_mode)return geni_i2c_gpi_xfer(d,msgs,count,done);
	geni_i2c_program_timing(d);
	return geni_i2c_fifo_xfer(d,msgs,count,done);
}

static uint32_t geni_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|(I2C_FUNC_SMBUS_EMUL&~I2C_FUNC_SMBUS_QUICK);
}

static const i2c_algorithm geni_i2c_algorithm={
	.master_xfer=geni_i2c_xfer,
	.functionality=geni_i2c_functionality,
};

static int geni_i2c_setup_gpi(geni_i2c*d){
	int r;
	if((r=geni_se_select_mode(&d->se,GENI_GPI_DMA))!=0)return r;
	if(!(d->tx_channel=dma_request_chan(d->dev,"tx")))return EPROBE_DEFER;
	if(!(d->rx_channel=dma_request_chan(d->dev,"rx"))){
		dma_release_chan(d->tx_channel);
		d->tx_channel=NULL;
		return EPROBE_DEFER;
	}
	if(!d->tx_channel->device||!d->tx_channel->device->dev||!d->rx_channel->device||
		d->rx_channel->device->dev!=d->tx_channel->device->dev)return EINVAL;
	d->gpi_mode=true;
	return 0;
}

static int geni_i2c_release(geni_i2c*d){
	int first=0,r;
	if(!d)return 0;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if((r=geni_i2c_gpi_recover(d))!=0)return r;
	if(d->irq_claimed){
		geni_i2c_disarm_irq(d);
		if((r=irq_unregister_handler(d->irq,geni_i2c_irq_handler,d))!=0&&r!=ENOENT)return r;
		d->irq_claimed=false;
	}
	if(d->rx_channel){
		dma_release_chan(d->rx_channel);
		d->rx_channel=NULL;
	}
	if(d->tx_channel){
		dma_release_chan(d->tx_channel);
		d->tx_channel=NULL;
	}
	if(d->resources_on){
		r=geni_se_resources_off(&d->se);
		d->resources_on=false;
		if(r&&!first)first=r;
	}
	if(d->core_clock){
		if(d->core_clock_on)clk_disable_unprepare(d->core_clock);
		clk_put(d->core_clock);
		d->core_clock=NULL;
		d->core_clock_on=false;
	}
	geni_se_resources_put(&d->se);
	d->gpi_mode=false;
	return first;
}

int geni_i2c_probe_check(device*dev){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	const char*names[]={"tx","rx"};
	if(!tree||!fdt_getprop(tree,dev->of.node,"dmas",NULL))return 0;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		of_phandle_args args;
		int r=of_parse_phandle_with_args_by_name(&dev->of,"dmas","#dma-cells","dma-names",names[i],&args);
		if(r)return r>0?r:EINVAL;
		if(!fdt_is_enabled(tree,args.node.node)||!driver_find_by_node(tree,args.node.node,NULL))continue;
		device*provider=device_find_by_node(tree,args.node.node);
		if(!provider||provider->status!=DEVICE_STARTED)return EPROBE_DEFER;
	}
	return 0;
}

static int geni_i2c_probe(device*dev){
	geni_i2c*d;
	unsigned irq,tx_depth;
	irq_type type;
	uint32_t proto;
	bool force_gpi,fifo_disabled;
	int cleanup,r;
	if(
		!dev||!(d=dev->data)||!dev->of.match||
		!(d->desc=dev->of.match->data)||!dev->res||dev->res->next||
		dev->res->length<SE_DMA_GENERAL_CFG+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev,d->desc=dev->of.match->data,d->irq=IRQ_SPURIOUS;
	d->dma_address=UINT64_MAX;
	d->se=(geni_se){
		.dev=dev,
		.base=(uint8_t*)(uintptr_t)dev->res->base,
	};
	/* Downstream marks the I2C hub with a property instead of a compatible. */
	if(d->desc==&geni_i2c_downstream&&geni_i2c_has_property(d,"qcom,i2c-hub"))d->desc=&geni_i2c_downstream_hub;
	if((r=geni_se_resources_get(&d->se))!=0)return r;
	if(d->desc->master_hub){
		d->core_clock=clk_get(dev,"core");
		if(!d->core_clock&&d->desc==&geni_i2c_downstream_hub)d->core_clock=clk_get(dev,"core-clk");
		if(!d->core_clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=clk_prepare_enable(d->core_clock))!=0)goto fail;
		d->core_clock_on=true;
	}
	if((r=geni_i2c_select_timing(d))!=0)goto fail;
	/* Legacy I2C requests 960 B/s average and 19.2 MHz * 4 B peak. */
	uint32_t average=d->se.icc_legacy?1U:d->timing->bus_hz/1000U;
	uint32_t peak=d->se.icc_legacy?76800U:average;
	if((r=geni_se_icc_set_bw(&d->se,2,average,peak))!=0)goto fail;
	if((r=geni_se_resources_on(&d->se))!=0)goto fail;
	d->resources_on=true;
	/*
	 * Another execution environment drives this engine too; only GSI can
	 * take its lock, and the timing then travels in each config element.
	 */
	d->shared=geni_i2c_has_property(d,"qcom,shared");
	if(!d->shared)geni_i2c_program_timing(d);
	proto=geni_se_read_proto(&d->se);
	if(proto==GENI_SE_INVALID_PROTO){
		/* Boot firmware left this engine empty; load the I2C image as Linux does. */
		r=geni_se_load_firmware(
			&d->se,GENI_SE_I2C,
			geni_i2c_has_property(d,"qcom,enable-gsi-dma")?GENI_GPI_DMA:GENI_SE_FIFO
		);
		if(r)goto fail;
		proto=geni_se_read_proto(&d->se);
	}
	if(proto!=GENI_SE_I2C){
		dev_error(dev,"serial engine protocol is %u, expected I2C",proto);
		r=proto==GENI_SE_INVALID_PROTO?ENOTSUP:ENXIO;
		goto fail;
	}
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"qcom-geni-i2c");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,geni_i2c_irq_handler,d,"qcom-geni-i2c"))!=0)
		goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	force_gpi=geni_i2c_has_property(d,"qcom,enable-gsi-dma");
	fifo_disabled=!!(geni_i2c_read(d,GENI_IF_DISABLE_RO)&FIFO_IF_DISABLE);
	if(geni_i2c_probe_fifo_requested(dev)){
		if(fifo_disabled||d->shared){
			dev_error(dev,"FIFO probe unavailable: IF_DISABLE_RO %u shared %u",fifo_disabled,d->shared);
			r=ENOTSUP;
			goto fail;
		}
		force_gpi=false;
	}
	if(d->shared&&d->desc->no_internal_dma){
		r=ENOTSUP;
		goto fail;
	}
	if((force_gpi||fifo_disabled||d->shared)&&!d->desc->no_internal_dma){
		if((r=geni_i2c_setup_gpi(d))!=0)goto fail;
	}else{
		tx_depth=geni_se_get_tx_fifo_depth(&d->se);
		if(!tx_depth)tx_depth=d->desc->fallback_tx_depth;
		if(tx_depth<2U||tx_depth>256U){
			r=EINVAL;
			goto fail;
		}
		d->tx_watermark=tx_depth-1U;
		r=geni_se_init(&d->se,MIN(d->tx_watermark,63U),MIN(tx_depth,63U));
		if(r)goto fail;
		mmio_write32(d->se.base+SE_GENI_M_IRQ_EN_SET,GENI_I2C_GP_ERROR_IRQS);
		r=geni_se_config_packing(&d->se,8U,4U,true,true,true);
		if(r)goto fail;
		if((r=geni_se_select_mode(&d->se,GENI_SE_FIFO))!=0)goto fail;
	}
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=geni_i2c_alias_id(&dev->of);
	d->adapter.algo=&geni_i2c_algorithm,d->adapter.algo_data=d;
	d->adapter.dev=dev,d->adapter.of_node=&dev->of;
	d->adapter.retries=3,d->adapter.timeout_ms=GENI_I2C_TIMEOUT_MS;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(
		dev,"GENI I2C i2c-%d at 0x%"FMT_H64" (%u Hz, %s mode%s)",
		d->adapter.nr,dev->res->real,d->timing->bus_hz,d->gpi_mode?"GPI DMA":"FIFO/SE DMA",
		d->shared?", shared":""
	);
	return 0;
fail:
	cleanup=geni_i2c_release(d);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int geni_i2c_remove(device*dev){
	geni_i2c*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return geni_i2c_release(d);
}

#endif
static const of_match geni_i2c_of_match[]={
	OF_MATCH("qcom,geni-i2c",&geni_i2c_standard),
	OF_MATCH("qcom,i2c-geni",&geni_i2c_downstream),
	OF_MATCH("qcom,geni-i2c-master-hub",&geni_i2c_master_hub),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_geni_i2c_acpi,geni_i2c_of_match,false);
#else
extern const struct driver_acpi_ops qcom_geni_i2c_acpi;

static driver geni_i2c_driver={
	.acpi=&qcom_geni_i2c_acpi,
	.id="qcom-geni-i2c",
	.name="Qualcomm GENI I2C controller",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(geni_i2c),
	.probe=geni_i2c_probe,
	.probe_check=geni_i2c_probe_check,
	.remove=geni_i2c_remove,
	.of=(of_match*)geni_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(geni_i2c_driver);
#endif
