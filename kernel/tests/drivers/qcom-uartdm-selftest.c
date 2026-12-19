/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/serial/msm-uartdm-private.h"
#include<errno.h>
#include<libfdt.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

static serial_driver uartdm_test_driver={
	.driver={.id="msm-uartdm-test",.type=DRIVER_SERIAL},
	.write=uartdm_write_data,
#ifdef SERIAL_TASK_WRITE_CONTEXT
	.task_write=uartdm_write_data,
#endif
};

static device*uartdm_test_device(device*dev,uartdm_port*port){
	memzero(dev,sizeof(*dev));
	strlcpy(dev->id,"msm-uartdm-test",sizeof(dev->id));
	dev->driver=&uartdm_test_driver.driver;
	dev->status=DEVICE_STARTED;
	dev->data=port;
	port->dev=dev;
	port->resources_on=true;
	return dev;
}

static uartdm_port*uartdm_test_port(uint8_t**mmio){
	uartdm_port*port=zalloc(sizeof(*port));
	if(!port)return NULL;
	if(!(*mmio=zalloc(0x100))){free(port);return NULL;}
	uartdm_port_init(port);
	port->io.ptr=*mmio;
	port->length=0x100;
	port->desc=&uartdm_v1_4;
	port->started=true;
	return port;
}

static uint32_t uartdm_test_pop(uartdm_port*port){
	uint16_t value;
	return serial_ring_get(&port->rx,&value)?value:UINT32_MAX;
}

static void uartdm_test_stale(
	uartdm_port*port,uint32_t snap,uint32_t sr,uint32_t word
){
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,snap);
	uartdm_write(port,UARTDM_SR,sr);
	uartdm_write(port,UARTDM_RF,word);
	uartdm_rx_service(port,UARTDM_IMR_RXSTALE);
}

typedef struct uartdm_wait_context{
	device*dev;
	volatile bool started;
	int result;
}uartdm_wait_context;

static int uartdm_wait_worker(void*arg){
	uartdm_wait_context*context=arg;
	__atomic_store_n(&context->started,true,__ATOMIC_RELEASE);
	context->result=uartdm_rx_event_wait(context->dev,false);
	return 0;
}

static int uartdm_rx_selftest(unsigned*passed,unsigned*failed){
	uartdm_port*port,*waiting_port;
	device dev,wait_dev;
	uint8_t*mmio,*wait_mmio=NULL;
	uartdm_wait_context waiting;
	task*worker=NULL;
	int code=-1;
	bool started=false;
	#define rxcheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM RX self test: %s",message);} \
	}while(0)
	port=uartdm_test_port(&mmio);
	if(!port||!mmio)return ENOMEM;
	uartdm_test_device(&dev,port);
	for(unsigned count=1;count<=4;count++){
		bool good=true;
		port->old_snap_state=0;
		uartdm_test_stale(port,count,UARTDM_SR_RX_READY,0x44332211U);
		for(unsigned i=0;i<count;i++)
			if(uartdm_test_pop(port)!=((0x44332211U>>(i*8U))&0xffU))good=false;
		rxcheck(good&&serial_ring_empty(&port->rx),
			"stale RX returns exactly 1-4 bytes");
	}
	memzero(mmio,0x100);
	port->old_snap_state=0;
	uartdm_write(port,UARTDM_RFWR,4);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_RX_READY);
	uartdm_write(port,UARTDM_RF,0x44332211U);
	uartdm_rx_service(port,UARTDM_IMR_RXLEV);
	bool full=true;
	for(unsigned i=0;i<16;i++)
		if(uartdm_test_pop(port)!=((0x44332211U>>((i%4U)*8U))&0xffU))full=false;
	rxcheck(full&&serial_ring_empty(&port->rx),
		"a full RFWR sample drains 16 bytes");
	port->old_snap_state=0xfffffe;
	uartdm_test_stale(port,2,UARTDM_SR_RX_READY,0x04030201U);
	rxcheck(port->old_snap_state==0&&uartdm_test_pop(port)==1&&
		uartdm_test_pop(port)==2&&uartdm_test_pop(port)==3&&
		uartdm_test_pop(port)==4,"snapshot count wraps modulo 24 bits");
	memzero(mmio,0x100);
	port->old_snap_state=0;
	uartdm_test_stale(port,1,UARTDM_SR_OVERRUN|UARTDM_SR_RX_READY,0x55);
	rxcheck(port->rx_overruns==1&&uartdm_test_pop(port)==0x55,
		"an overrun is counted without losing the byte");
	memzero(mmio,0x100);
	port->old_snap_state=0;
	port->rx_parity_errors=0;
	uartdm_test_stale(port,1,UARTDM_SR_PAR_FRAME|UARTDM_SR_RX_READY,0x66);
	rxcheck(port->rx_parity_errors==1,"a parity error is counted once");
	rxcheck(uartdm_getc(&dev,true,(uint8_t*)&code)==-EIO&&
		serial_ring_empty(&port->rx),
		"getc reports a line error instead of returning it as data");
	memzero(mmio,0x100);
	port->old_snap_state=0;
	port->rx_breaks=0;
	uartdm_write(port,UARTDM_MISR,UARTDM_IMR_RXBREAK_START);
	rxcheck(uartdm_irq(0,port),"the IRQ handler consumes a break start event");
	rxcheck(port->break_detected,"break start marks the next zero byte");
	uartdm_test_stale(port,1,UARTDM_SR_RX_READY,0x00);
	rxcheck(port->rx_breaks==1&&(uartdm_test_pop(port)&UARTDM_RX_BREAK),
		"a break zero byte is flagged and counted");
	waiting_port=uartdm_test_port(&wait_mmio);
	if(!waiting_port){free(mmio);free(port);return ENOMEM;}
	uartdm_test_device(&wait_dev,waiting_port);
	waiting_port->irq_running=true;
	waiting=(uartdm_wait_context){.dev=&wait_dev};
	worker=task_create_kernel_ex("uartdm-rx",uartdm_wait_worker,&waiting,
		TASK_PRIORITY_DEFAULT,false);
	started=worker&&task_start(worker)==0;
	for(unsigned i=0;i<1000&&!__atomic_load_n(&waiting.started,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	uartdm_rx_event_cancel(&wait_dev);
	if(started)started=task_join(worker,&code)==0&&!code;
	rxcheck(started&&waiting.result==ECANCELED,
		"RX wait cancellation wakes its waiter");
	free(wait_mmio);
	free(waiting_port);
	free(mmio);
	free(port);
	return 0;
	#undef rxcheck
}

static int uartdm_tx_selftest(unsigned*passed,unsigned*failed){
	uartdm_port*port;
	device dev;
	uint8_t*mmio;
	#define txcheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM TX self test: %s",message);} \
	}while(0)
	port=uartdm_test_port(&mmio);
	if(!port||!mmio)return ENOMEM;
	uartdm_test_device(&dev,port);
	port->irq_claimed=true;
	port->irq_running=true;
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_READY|UARTDM_SR_TX_EMPTY);
	for(unsigned i=0;i<4;i++)serial_ring_put(&port->tx,0x40+i);
	uartdm_tx_service(port);
	txcheck(uartdm_read(port,UARTDM_NCF_TX)==4&&
		uartdm_read(port,UARTDM_TF)==0x43424140U,
		"four queued bytes are packed into one FIFO word");
	txcheck(serial_ring_empty(&port->tx)&&!(port->imr&UARTDM_IMR_TXLEV),
		"an empty TX ring drops TXLEV");
	txcheck(uartdm_putc(&dev,true,0x7a)==1&&
		uartdm_read(port,UARTDM_TF)==0x7a,
		"putc reaches the FIFO on an idle port");
	uartdm_write(port,UARTDM_SR,0);
	for(unsigned i=0;i<SERIAL_RING_SIZE;i++)serial_ring_put(&port->tx,0xa5);
	txcheck(uartdm_putc(&dev,true,1)==-EAGAIN&&uartdm_tx_wait(&dev,true)==EAGAIN,
		"a full ring returns EAGAIN instead of dropping output");
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_READY|UARTDM_SR_TX_EMPTY);
	txcheck(uartdm_tx_drain(&dev)==0&&serial_ring_empty(&port->tx),
		"drain flushes every queued byte");
	txcheck(!(uartdm_read(port,UARTDM_IMR)&UARTDM_IMR_TXLEV),
		"drain leaves TX interrupts disabled");
	free(mmio);
	free(port);
	return 0;
	#undef txcheck
}

static int uartdm_control_selftest(unsigned*passed,unsigned*failed){
	uartdm_port*port;
	device dev;
	uint8_t*mmio;
	serial_configuration requested,actual;
	uint32_t control=0;
	#define ccheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM control self test: %s",message);} \
	}while(0)
	port=uartdm_test_port(&mmio);
	if(!port||!mmio)return ENOMEM;
	uartdm_test_device(&dev,port);
	port->core_rate=1843200;
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_EMPTY);
	ccheck(uartdm_set_baud(port,115200)==0&&port->baud_rate==115200&&
		uartdm_read(port,UARTDM_CSR)==0xff,
		"115200 baud selects the 1x divisor on a 1.8432 MHz clock");
	ccheck(uartdm_set_baud(port,9600)==0&&port->baud_rate==9600&&
		uartdm_read(port,UARTDM_CSR)==0x99,
		"9600 baud selects the 12x divisor");
	ccheck(uartdm_set_baud(port,100)==ERANGE,
		"reject an out-of-range baud rate");
	requested=(serial_configuration){
		.baud_rate=115200,.data_bits=7,.parity=SERIAL_PARITY_EVEN,
		.stop_bits=SERIAL_STOP_TWO,
	};
	ccheck(uartdm_set_configuration(&dev,&requested,&actual)==0&&
		actual.data_bits==7&&actual.parity==SERIAL_PARITY_EVEN&&
		actual.stop_bits==SERIAL_STOP_TWO,"apply and read back 7E2");
	requested.stop_bits=SERIAL_STOP_ONE_HALF;
	ccheck(uartdm_set_configuration(&dev,&requested,&actual)==ENOTSUP,
		"do not claim one-and-a-half stop bits");
	requested.stop_bits=SERIAL_STOP_ONE;
	requested.parity=SERIAL_PARITY_MARK;
	ccheck(uartdm_set_configuration(&dev,&requested,&actual)==ENOTSUP,
		"do not claim mark parity");
	ccheck(uartdm_get_configuration(&dev,&actual)==0&&actual.receive_fifo_depth==64,
		"report the real receive FIFO depth");
	ccheck(uartdm_get_control(&dev,&control)==0&&
		(actual.control_mask&(SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_FLOW))==
		(SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_FLOW),
		"advertise only RTS and hardware flow control as writable");
	ccheck(uartdm_set_control(&dev,SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_FLOW)==0&&
		(uartdm_read(port,UARTDM_MR1)&(UARTDM_MR1_RX_RDY_CTL|UARTDM_MR1_CTS_CTL))==
		(UARTDM_MR1_RX_RDY_CTL|UARTDM_MR1_CTS_CTL),
		"program RTS and CTS flow control");
	ccheck(uartdm_get_control(&dev,&control)==0&&
		(control&SERIAL_CONTROL_RTS)&&(control&SERIAL_CONTROL_HARDWARE_FLOW),
		"read back RTS and CTS flow control");
	ccheck(uartdm_set_control(&dev,SERIAL_CONTROL_DTR)==EINVAL,
		"reject a modem signal the UART does not implement");
	ccheck(!(actual.control_mask&SERIAL_CONTROL_CTS),
		"never advertise an unreadable CTS input");
	ccheck(uartdm_dma_allowed(port),"ordinary v1.4 ports may select DMA");
	uartdm_write(port,UARTDM_MR1,UARTDM_MR1_CTS_CTL);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_EMPTY);
	port->resources_on=true;
	ccheck(uartdm_startup(port)==0&&
		(uartdm_read(port,UARTDM_MR1)&UARTDM_MR1_CTS_CTL)&&
		(uartdm_read(port,UARTDM_MR1)&UARTDM_MR1_AUTO_RFR_LEVEL0)==52,
		"startup keeps CTS control and sets the auto-RFR level");
	free(mmio);
	free(port);
	return 0;
	#undef ccheck
}

static int uartdm_console_selftest(unsigned*passed,unsigned*failed){
	uartdm_port*port;
	device dev;
	uint8_t*mmio;
	uint32_t cr,mr2,csr,dmrx;
	#define concheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM console self test: %s",message);} \
	}while(0)
	port=uartdm_test_port(&mmio);
	if(!port||!mmio)return ENOMEM;
	uartdm_test_device(&dev,port);
	port->console_owned=true;
	port->early_configured=true;
	port->resources_on=true;
	port->irq_claimed=true;
	uartdm_write(port,UARTDM_CR,0x5);
	uartdm_write(port,UARTDM_MR2,0x8c);
	uartdm_write(port,UARTDM_CSR,0x99);
	uartdm_write(port,UARTDM_DMRX,0xabcdef);
	uartdm_write(port,UARTDM_TF,0x5a);
	concheck(uartdm_console_start(port)==0,"take over an early console");
	cr=uartdm_read(port,UARTDM_CR),mr2=uartdm_read(port,UARTDM_MR2);
	csr=uartdm_read(port,UARTDM_CSR),dmrx=uartdm_read(port,UARTDM_DMRX);
	concheck(cr==0x5&&mr2==0x8c&&csr==0x99&&dmrx==0xabcdef,
		"console takeover neither resets nor reprograms the port");
	concheck(uartdm_read(port,UARTDM_TF)==0x5a,
		"console takeover leaves pending FIFO output intact");
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_EMPTY|UARTDM_SR_TX_READY);
	concheck(uartdm_putc(&dev,true,0x58)==1&&
		uartdm_read(port,UARTDM_TF)==0x58&&
		uartdm_read(port,UARTDM_NCF_TX)==1,
		"console putc writes the FIFO synchronously");
	concheck(serial_ring_empty(&port->tx)&&
		!(uartdm_read(port,UARTDM_IMR)&UARTDM_IMR_TXLEV),
		"console output never enters the TX ring or arms TXLEV");
	concheck(!uartdm_dma_allowed(port),"a console port never selects DMA");
	free(mmio);
	free(port);
	return 0;
	#undef concheck
}

typedef struct uartdm_clock_fixture{
	fdt tree;
	device supplier,port_dev,defer_dev;
	uartdm_port port,defer_port;
	clk_hw clocks[2];
	clk_hw*slots[2];
	bool clock_registered[2];
	clk_provider provider;
	unsigned fail_index,enables;
}uartdm_clock_fixture;

static int clock_property(
	fdt tree,const char*path,const char*name,const void*value,int length
){
	int node=fdt_path_offset(tree,path);
	return node<0?node:fdt_setprop(tree,node,name,value,length);
}

static int clock_property_u32(fdt tree,const char*path,const char*name,uint32_t value){
	fdt32_t encoded=cpu_to_fdt32(value);
	return clock_property(tree,path,name,&encoded,sizeof(encoded));
}

static device*clock_device(uartdm_clock_fixture*test,const char*path,device*dev){
	int node=fdt_path_offset(test->tree,path);
	if(node<0)return NULL;
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	strlcpy(dev->id,path+1,sizeof(dev->id));
	dev->status=DEVICE_STARTED;
	return dev;
}

static int test_clock_enable(clk_hw*hw){
	uartdm_clock_fixture*test=hw->private;
	unsigned index=(unsigned)(hw-test->clocks);
	if(index==test->fail_index)return EIO;
	test->enables++;
	return 0;
}

static void test_clock_disable(clk_hw*hw){
	uartdm_clock_fixture*test=hw->private;
	if(test->enables)test->enables--;
}

static int test_clock_is_enabled(clk_hw*hw){
	return hw->enable_count!=0;
}

static uint64_t test_clock_rate(clk_hw*hw,uint64_t parent){
	(void)hw;
	(void)parent;
	return 1843200;
}

static int test_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent){
	(void)hw;
	(void)parent;
	return rate==1843200?0:EINVAL;
}

static const clk_ops clock_ops={
	.enable=test_clock_enable,
	.disable=test_clock_disable,
	.is_enabled=test_clock_is_enabled,
	.recalc_rate=test_clock_rate,
	.set_rate=test_clock_set_rate,
};

static int uartdm_clock_init(uartdm_clock_fixture*test){
	static const char names[]="core\0iface\0";
	fdt32_t clocks[4];
	memzero(test,sizeof(*test));
	if(!(test->tree=malloc(8192)))return ENOMEM;
	if(fdt_create_empty_tree(test->tree,8192))return EINVAL;
	if(fdt_add_subnode(test->tree,0,"clocks")<0||
		fdt_add_subnode(test->tree,0,"uart")<0||
		fdt_add_subnode(test->tree,0,"defer")<0)return EINVAL;
	clocks[0]=cpu_to_fdt32(1),clocks[1]=cpu_to_fdt32(0);
	clocks[2]=cpu_to_fdt32(1),clocks[3]=cpu_to_fdt32(1);
	if(clock_property_u32(test->tree,"/clocks","phandle",1)||
		clock_property_u32(test->tree,"/clocks","#clock-cells",1)||
		clock_property(test->tree,"/uart","clocks",clocks,sizeof(clocks))||
		clock_property(test->tree,"/uart","clock-names",names,sizeof(names)))
		return EINVAL;
	if(!clock_device(test,"/clocks",&test->supplier)||
		!clock_device(test,"/uart",&test->port_dev)||
		!clock_device(test,"/defer",&test->defer_dev))return EINVAL;
	for(unsigned i=0;i<2;i++){
		test->clocks[i]=(clk_hw){
			.name=i?"iface":"core",.ops=&clock_ops,.private=test,
		};
		test->slots[i]=&test->clocks[i];
		if(clk_hw_register(&test->clocks[i]))return EINVAL;
		test->clock_registered[i]=true;
	}
	test->provider=(clk_provider){
		.dev=&test->supplier,.of_fdt=test->tree,
		.of_node=fdt_path_offset(test->tree,"/clocks"),
		.clocks=test->slots,.num_clocks=2,.clock_cells=1,
		.xlate=clk_provider_simple_xlate,.of_node_valid=true,
	};
	if(clk_provider_register(&test->provider))return EINVAL;
	uartdm_port_init(&test->port);
	test->port.dev=&test->port_dev,test->port.desc=&uartdm_v1_4;
	test->port.started=true;
	uartdm_port_init(&test->defer_port);
	test->defer_port.dev=&test->defer_dev,test->defer_port.desc=&uartdm_v1_4;
	test->defer_port.started=true;
	test->fail_index=UINT_MAX;
	return 0;
}

static void uartdm_clock_free(uartdm_clock_fixture*test){
	uartdm_release_resources(&test->port);
	uartdm_release_resources(&test->defer_port);
	if(test->provider.registered)(void)clk_provider_unregister(&test->provider);
	for(unsigned i=0;i<2;i++)if(test->clock_registered[i])
		(void)clk_hw_unregister(&test->clocks[i]);
	free(test->tree);
}

static int uartdm_resource_selftest(unsigned*passed,unsigned*failed){
	uartdm_clock_fixture*test;
	int r;
	#define rcheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM resource self test: %s",message);} \
	}while(0)
	if(!(test=zalloc(sizeof(*test)))){
		(*failed)++;
		log_error("UARTDM resource self test: fixture allocation failed");
		return ENOMEM;
	}
	if((r=uartdm_clock_init(test))){
		(*failed)++;
		log_error("UARTDM resource self test: fixture initialization failed");
		goto out;
	}
	rcheck(uartdm_prepare_resources(&test->port)==0&&
		test->port.core_clock&&test->port.iface_clock&&
		test->port.resources_on&&test->port.core_rate==1843200,
		"prepare core and iface clocks with the real core rate");
	rcheck(test->clocks[0].enable_count==1&&test->clocks[1].enable_count==1&&
		test->port.core_clock_on&&test->port.iface_clock_on,
		"enable iface before core and record both");
	uartdm_release_resources(&test->port);
	rcheck(!test->port.core_clock&&!test->port.iface_clock&&
		!test->port.resources_on&&!test->port.core_clock_on&&
		!test->port.iface_clock_on&&!test->clocks[0].enable_count&&
		!test->clocks[1].enable_count,"release clocks and clear their state");
	test->fail_index=0;
	rcheck(uartdm_prepare_resources(&test->port)==EIO,
		"propagate a core clock enable failure");
	rcheck(!test->port.core_clock&&!test->port.iface_clock&&
		!test->port.resources_on&&!test->enables,
		"roll back the iface clock and both references after failure");
	test->fail_index=UINT_MAX;
	rcheck(uartdm_prepare_resources(&test->defer_port)==EPROBE_DEFER,
		"defer a port whose clocks are not described yet");
	rcheck(!test->defer_port.core_clock&&!test->defer_port.iface_clock&&
		!test->defer_port.resources_on,"leave a deferred port untouched");
out:
	uartdm_clock_free(test);
	free(test);
	return r;
	#undef rcheck
}

typedef struct uartdm_dma_sim{
	device_mem mem;
	dma_async_tx_descriptor rx_desc,tx_desc;
	dma_chan*rx_chan,*tx_chan;
	uint8_t tx[256];
	uint8_t emitted[256];
	size_t tx_len,emitted_len,residue,partial_tx;
	unsigned allocs,frees,maps,unmaps,preps,submits,issues,terminations;
	unsigned configs,desc_frees,status;
	dma_status timeout_status;
	bool fail_alloc,fail_config,fail_prep,fail_map,defer_tx;
}uartdm_dma_sim;

static void*uartdm_fake_alloc(
	uartdm_port*port,size_t size,dma_addr_t*addr
){
	uartdm_dma_sim*sim=port->dma_data;
	void*cpu;
	sim->allocs++;
	if(sim->fail_alloc)return NULL;
	if(!(cpu=zalloc(size)))return NULL;
	*addr=0x100000U+sim->allocs*0x1000U;
	return cpu;
}

static void uartdm_fake_free(
	uartdm_port*port,size_t size,void*cpu,dma_addr_t addr
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)size;
	(void)addr;
	sim->frees++;
	free(cpu);
}

static dma_addr_t uartdm_fake_map(
	uartdm_port*port,void*cpu,size_t len,dma_direction dir
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)len;
	(void)dir;
	sim->maps++;
	if(sim->fail_map)return UINT64_MAX;
	return (dma_addr_t)(uintptr_t)cpu;
}

static void uartdm_fake_unmap(
	uartdm_port*port,dma_addr_t addr,size_t len,dma_direction dir
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)addr;
	(void)len;
	(void)dir;
	sim->unmaps++;
}

static dma_async_tx_descriptor*uartdm_fake_prep(
	uartdm_port*port,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)chan;
	(void)flags;
	sim->preps++;
	if(sim->fail_prep)return NULL;
	if(direction==DMA_DEV_TO_MEM)return &sim->rx_desc;
	for(unsigned i=0;i<count;i++){
		const uint8_t*buf=(const uint8_t*)(uintptr_t)sg[i].addr;
		for(size_t j=0;j<sg[i].len;j++)
			if(sim->tx_len<sizeof(sim->tx))
				sim->tx[sim->tx_len++]=buf[j];
	}
	return &sim->tx_desc;
}

static dma_cookie_t uartdm_fake_submit(
	uartdm_port*port,dma_async_tx_descriptor*desc
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)desc;
	return ++sim->submits;
}

static void uartdm_fake_issue(uartdm_port*port,dma_chan*chan){
	uartdm_dma_sim*sim=port->dma_data;
	sim->issues++;
	if(chan!=port->tx_channel)return;
	if(sim->defer_tx){
		size_t count=MIN(sim->partial_tx,sim->tx_len);
		memcpy(sim->emitted,sim->tx,count);
		sim->emitted_len=count;
		return;
	}
	if(sim->tx_desc.callback)
		sim->tx_desc.callback(sim->tx_desc.callback_param);
}

static int uartdm_fake_terminate(uartdm_port*port,dma_chan*chan){
	uartdm_dma_sim*sim=port->dma_data;
	(void)chan;
	sim->terminations++;
	return 0;
}

static int uartdm_fake_config(
	uartdm_port*port,dma_chan*chan,const dma_slave_config*configuration
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)chan;
	(void)configuration;
	sim->configs++;
	return sim->fail_config?EIO:0;
}

static int uartdm_fake_free_desc(
	uartdm_port*port,dma_async_tx_descriptor*desc
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)desc;
	sim->desc_frees++;
	return 0;
}

static int uartdm_fake_status(
	uartdm_port*port,dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
){
	uartdm_dma_sim*sim=port->dma_data;
	(void)chan;
	(void)cookie;
	sim->status++;
	state->residue=sim->residue;
	if(sim->defer_tx&&sim->terminations)return sim->timeout_status;
	return DMA_TX_COMPLETE;
}

static const uartdm_dma_ops uartdm_fake_ops={
	.alloc=uartdm_fake_alloc,
	.free=uartdm_fake_free,
	.map=uartdm_fake_map,
	.unmap=uartdm_fake_unmap,
	.prep=uartdm_fake_prep,
	.submit=uartdm_fake_submit,
	.issue=uartdm_fake_issue,
	.terminate=uartdm_fake_terminate,
	.config=uartdm_fake_config,
	.free_desc=uartdm_fake_free_desc,
	.status=uartdm_fake_status,
};

static void uartdm_fake_init(
	uartdm_port*port,device*dev,uartdm_dma_sim*sim
){
	static dma_chan tx_chan,rx_chan;
	memzero(sim,sizeof(*sim));
	memzero(dev,sizeof(*dev));
	strlcpy(dev->id,"msm-uartdm-dma-test",sizeof(dev->id));
	dev->driver=&uartdm_test_driver.driver;
	dev->status=DEVICE_STARTED;
	dev->data=port;
	dev->res=&sim->mem;
	spinlock_init(&dev->lock);
	spinlock_init(&dev->tx_lock);
	sim->mem=(device_mem){.base=0x1000,.real=0x1000,.length=0x1000};
	sim->tx_chan=&tx_chan;
	sim->rx_chan=&rx_chan;
	port->dev=dev;
	port->resources_on=true;
	port->length=0x1000;
	port->dma_ops=&uartdm_fake_ops;
	port->dma_data=sim;
	port->tx_channel=sim->tx_chan;
	port->rx_channel=sim->rx_chan;
	port->irq_claimed=true;
	port->irq_running=true;
	port->dma_timeout_ms=5;
	sim->timeout_status=DMA_TX_UNKNOWN;
}

static bool uartdm_dma_wait_for(uartdm_port*port,uint64_t bytes){
	uintn_t flags;
	uint64_t stored;
	bool active;
	for(unsigned i=0;i<2000;i++){
		flags=spinlock_lock_irqsave(&port->rx_lock);
		stored=port->rx_dma_bytes;
		active=port->rx_dma_active;
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		if(stored>=bytes&&active)return true;
		task_msleep(1);
	}
	return false;
}

static void uartdm_dma_fill(uartdm_port*port,uint8_t first,size_t count){
	for(size_t i=0;i<count;i++)port->rx_dma_cpu[i]=(uint8_t)(first+i);
}

static int uartdm_dma_selftest(unsigned*passed,unsigned*failed){
	uartdm_port *port,*bad,*console;
	static uartdm_dma_sim sim,bad_sim,console_sim;
	device dev,bad_dev,console_dev;
	uint8_t*mmio,*bad_mmio,*console_mmio;
	uint8_t data[80],text[200];
	size_t completed=0;
	bool good;
	int r;
	#define dcheck(expr,message) do{ \
		if(expr)(*passed)++; \
		else{(*failed)++;log_error("UARTDM DMA self test: %s",message);} \
	}while(0)
	port=uartdm_test_port(&mmio);
	if(!port||!mmio)return ENOMEM;
	uartdm_fake_init(port,&dev,&sim);
	dcheck(uartdm_dma_setup(port)==0&&port->dma_enabled&&sim.allocs==1&&
		sim.configs==2&&port->rx_dma_cpu,
		"allocate an RX buffer and configure both DMA channels");
	dcheck(uartdm_dma_rx_start(port)&&port->rx_dma_active&&sim.submits==1&&
		(uartdm_read(port,UARTDM_DMEN)&UARTDM_DMEN_RX_BAM_ENABLE),
		"start a continuous RX transfer and enable the RX BAM path");
	uartdm_dma_fill(port,1,128);
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,128);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_RX_READY);
	uartdm_dma_rx_stale(port);
	dcheck(uartdm_dma_wait_for(port,128),
		"a full RX descriptor completes and restarts");
	uartdm_dma_fill(port,129,128);
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,128);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_RX_READY);
	uartdm_dma_rx_stale(port);
	dcheck(uartdm_dma_wait_for(port,256)&&port->rx_dma_bytes==256,
		"a second descriptor extends the byte count without duplication");
	good=true;
	for(unsigned i=0;i<256;i++)
		if(uartdm_test_pop(port)!=
			(uint8_t)((i<128?1U:129U)+(i<128?i:i-128)))
			good=false;
	dcheck(good&&serial_ring_empty(&port->rx),
		"RX data crosses the ring wrap boundary in order");
	uartdm_dma_fill(port,0xa0,128);
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,5);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_RX_READY);
	uartdm_dma_rx_stale(port);
	dcheck(uartdm_dma_wait_for(port,261),
		"a stale short transfer completes and restarts RX");
	good=uartdm_test_pop(port)==0xa0;
	for(unsigned i=1;i<5;i++)if(uartdm_test_pop(port)!=0xa0+i)good=false;
	dcheck(good&&serial_ring_empty(&port->rx)&&port->rx_dma_bytes==261,
		"a stale partial transfer delivers exactly its snapshot bytes");
	uartdm_dma_fill(port,0x77,128);
	uartdm_write(port,UARTDM_MISR,UARTDM_IMR_RXLEV);
	dcheck(uartdm_irq(0,port)&&port->rx_dma_bytes==261&&
		serial_ring_empty(&port->rx),"a DMA RX level IRQ never drains the FIFO");
	memzero(&port->rx,sizeof(port->rx));
	uartdm_dma_fill(port,0x30,20);
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,20);
	uartdm_write(port,UARTDM_SR,UARTDM_SR_RX_READY);
	uartdm_dma_rx_stop(port,false);
	good=uartdm_test_pop(port)==0x30;
	for(unsigned i=1;i<20;i++)if(uartdm_test_pop(port)!=0x30+i)good=false;
	dcheck(good&&serial_ring_empty(&port->rx)&&!port->rx_dma_active,
		"a configuration stop reconciles pending RX bytes");
	dcheck(uartdm_dma_rx_start(port),"RX restarts after a configuration change");
	uartdm_write(port,UARTDM_RX_TOTAL_SNAP,0);
	uartdm_write(port,UARTDM_SR,0);
	if(sim.rx_desc.callback)
		sim.rx_desc.callback(sim.rx_desc.callback_param);
	uartdm_dma_rx_stop(port,false);
	dcheck(!port->rx_dma_active,
		"an RX completion racing a configuration stop leaves RX idle");
	dcheck(port->rx_dma_bytes==281,
		"an RX completion racing a configuration stop delivers no duplicate");
	dcheck(uartdm_dma_rx_start(port),"RX restarts after the race");
	sim.tx_len=0;
	sim.residue=6;
	for(unsigned i=0;i<70;i++)data[i]=(uint8_t)i;
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_EMPTY|UARTDM_SR_TX_READY);
	r=(int)serial_call_write_flags(&dev,false,data,70,0);
	dcheck(r==70&&sim.tx_len==70&&port->tx_dma_bytes==64&&
		port->tx_pio_bytes==6,
		"serial task-context writes use BAM and send residue through PIO");
	good=true;
		good=serial_ring_empty(&port->tx)&&
			uartdm_read(port,UARTDM_NCF_TX)==1U&&
			uartdm_read(port,UARTDM_TF)==69U&&
			port->tx_dma_bytes==64&&port->tx_pio_bytes==6;
		dcheck(good,
		"the PIO tail carries the bytes after the DMA residue");
	sim.defer_tx=true;
	sim.partial_tx=16;
	sim.timeout_status=DMA_TX_IN_PROGRESS;
	sim.residue=48;
	sim.emitted_len=0;
	memzero(&port->tx,sizeof(port->tx));
	port->tx_pio_bytes=0;
	uartdm_write(port,UARTDM_SR,UARTDM_SR_TX_EMPTY);
	r=(int)uartdm_write_data(&dev,false,data,64,0);
	good=r==16&&sim.emitted_len==16&&serial_ring_empty(&port->tx)&&
		!port->tx_pio_bytes;
	for(size_t i=0;i<sim.emitted_len;i++)if(sim.emitted[i]!=data[i])good=false;
	dcheck(good,
		"a partial DMA timeout reports progress without replaying emitted bytes");
	while(!serial_ring_empty(&port->tx)){
		uint16_t value;
		if(!serial_ring_get(&port->tx,&value))break;
		if(sim.emitted_len<sizeof(sim.emitted))
			sim.emitted[sim.emitted_len++]=(uint8_t)value;
	}
	good=sim.emitted_len==16;
	for(size_t i=0;i<sim.emitted_len;i++)
		for(size_t j=0;j<i;j++)if(sim.emitted[i]==sim.emitted[j])good=false;
	dcheck(good,"the serial caller never emits a byte twice after a DMA timeout");
	sim.defer_tx=true;
	sim.partial_tx=0;
	sim.timeout_status=DMA_TX_UNKNOWN;
	sim.residue=0;
	memzero(data,64);
	r=uartdm_dma_tx(port,data,64,&completed);
	dcheck(r==ETIMEDOUT&&completed==0&&sim.terminations>0,
		"a TX timeout terminates the channel and reports no progress");
	for(unsigned i=0;i<8;i++){
		r=uartdm_dma_tx(port,data,64,&completed);
		if(r!=ETIMEDOUT||completed)break;
	}
	dcheck(!port->tx_waits,"repeated TX failures retain no wait objects");
	sim.defer_tx=false;
	uartdm_dma_release(port);
	dcheck(!port->dma_enabled&&!port->rx_dma_cpu&&sim.frees==1,
		"release stops DMA, frees retired waits and the RX buffer");
	free(mmio);
	free(port);
	bad=uartdm_test_port(&bad_mmio);
	if(!bad||!bad_mmio)return ENOMEM;
	uartdm_fake_init(bad,&bad_dev,&bad_sim);
	bad_sim.fail_config=true;
	dcheck(uartdm_dma_setup(bad)==EIO&&!bad->dma_enabled&&
		!bad->rx_dma_cpu&&bad_sim.frees==1,
		"a slave configuration failure rolls back the RX allocation");
	free(bad_mmio);
	free(bad);
	bad=uartdm_test_port(&bad_mmio);
	if(!bad||!bad_mmio)return ENOMEM;
	uartdm_fake_init(bad,&bad_dev,&bad_sim);
	bad_sim.fail_alloc=true;
	dcheck(uartdm_dma_setup(bad)==ENOMEM&&!bad->dma_enabled&&!bad->rx_dma_cpu,
		"an RX allocation failure leaves the port on the FIFO path");
	free(bad_mmio);
	free(bad);
	console=uartdm_test_port(&console_mmio);
	if(!console||!console_mmio)return ENOMEM;
	uartdm_fake_init(console,&console_dev,&console_sim);
	console->console_owned=true;
	console->dma_enabled=true;
	uartdm_write(console,UARTDM_SR,UARTDM_SR_TX_EMPTY|UARTDM_SR_TX_READY);
	memset(text,'x',sizeof(text));
	r=uartdm_write_data(&console_dev,true,text,sizeof(text),0);
	dcheck(r==(int)sizeof(text)&&console_sim.preps==0,
		"the console write path never prepares a DMA transfer");
	free(console_mmio);
	free(console);
	return 0;
	#undef dcheck
}

static int qcom_uartdm_selftest(void){
	unsigned passed=0,failed=0;
	int r=0,ret;
	#define run(fn) do{ \
		if((ret=fn(&passed,&failed)))r=ret; \
	}while(0)
	run(uartdm_rx_selftest);
	run(uartdm_tx_selftest);
	run(uartdm_control_selftest);
	run(uartdm_console_selftest);
	run(uartdm_resource_selftest);
	run(uartdm_dma_selftest);
	log_info("=== Qualcomm UARTDM self test: %u passed, %u failed ===",passed,failed);
	#undef run
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_uartdm,"qcom-uartdm",
	"Qualcomm UARTDM registers, RX/TX and console takeover",qcom_uartdm_selftest,
	SELFTEST_DEFAULT);
