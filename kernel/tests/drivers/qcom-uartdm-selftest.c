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
};

static device*uartdm_test_device(device*dev,uartdm_port*port){
	memzero(dev,sizeof(*dev));
	strlcpy(dev->id,"msm-uartdm-test",sizeof(dev->id));
	dev->driver=&uartdm_test_driver.driver;
	dev->status=DEVICE_STARTED;
	dev->data=port;
	port->dev=dev;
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
	log_info("=== Qualcomm UARTDM self test: %u passed, %u failed ===",passed,failed);
	#undef run
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_uartdm,"qcom-uartdm",
	"Qualcomm UARTDM registers, RX/TX and console takeover",qcom_uartdm_selftest,
	SELFTEST_DEFAULT);
