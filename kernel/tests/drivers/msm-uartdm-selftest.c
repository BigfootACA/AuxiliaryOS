#define TAG "msm-uartdm-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>

typedef struct uartdm_fixture{
	uint8_t storage[4096];
	fdt tree;
	clk_hw clocks[2];
	clk_hw*slots[2];
	clk_provider provider;
	device*supplier;
	device*port;
	device_mem resource;
	uint32_t registers[128];
	bool clock_registered[2];
	bool provider_registered;
	bool active[2];
	bool fail_enable;
	bool fail_core_enable;
	bool fail_disable;
}uartdm_fixture;

static const driver uartdm_clock_supplier_driver={
	.id="uartdm-clock-supplier",.type=DRIVER_GENERIC,
};

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int uartdm_clock_enable(clk_hw*clock){
	uartdm_fixture*fixture=clock->private;
	fixture->active[clock==&fixture->clocks[1]]=true;
	return fixture->fail_enable||
		(fixture->fail_core_enable&&clock==&fixture->clocks[0])?EIO:0;
}

static uint64_t clock_rate(clk_hw*clock,uint64_t parent){
	(void)clock;
	(void)parent;
	return 19200000;
}

static int uartdm_clock_disable(clk_hw*clock){
	uartdm_fixture*fixture=clock->private;
	if(fixture->fail_disable)return EBUSY;
	fixture->active[clock==&fixture->clocks[1]]=false;
	return 0;
}

static int uartdm_clock_quiesced(clk_hw*clock,bool*quiesced){
	uartdm_fixture*fixture=clock->private;
	*quiesced=!fixture->active[clock==&fixture->clocks[1]];
	return 0;
}

static const clk_ops clock_operations={
	.enable=uartdm_clock_enable,.disable_checked=uartdm_clock_disable,
	.recalc_rate=clock_rate,.is_quiesced=uartdm_clock_quiesced,
};

static int fixture_init(uartdm_fixture*fixture){
	static const char names[]="core\0iface";
	fdt32_t clocks[]={cpu_to_fdt32(7),0,cpu_to_fdt32(7),cpu_to_fdt32(1)};
	of_match*match=NULL;
	int provider,node,error;
	fixture->tree=fixture->storage;
	if(fdt_create_empty_tree(fixture->tree,sizeof(fixture->storage))||
	   (provider=fdt_add_subnode(fixture->tree,0,"clock-provider"))<0||
	   fdt_setprop_u32(fixture->tree,provider,"phandle",7)||
	   fdt_setprop_u32(fixture->tree,provider,"#clock-cells",1)||
	   (node=fdt_add_subnode(fixture->tree,0,"serial"))<0||
	   fdt_setprop_string(fixture->tree,node,"compatible","qcom,msm-uartdm-v1.4")||
	   fdt_setprop(fixture->tree,node,"clocks",clocks,sizeof(clocks))||
	   fdt_setprop(fixture->tree,node,"clock-names",names,sizeof(names)))return EINVAL;
	for(unsigned index=0;index<2;index++){
		fixture->clocks[index]=(clk_hw){
			.name=index?"uartdm-model-iface":"uartdm-model-core",
			.ops=&clock_operations,.private=fixture,
		};
		fixture->slots[index]=&fixture->clocks[index];
		if((error=clk_hw_register(&fixture->clocks[index])))return error;
		fixture->clock_registered[index]=true;
	}
	if(!(fixture->supplier=device_create_by_driver(&uartdm_clock_supplier_driver)))return ENOMEM;
	strlcpy(fixture->supplier->id,"uartdm-clock-supplier",sizeof(fixture->supplier->id));
	fixture->supplier->of=(of_node){
		.fdt=&fixture->tree,
		.node=of_path_offset(fixture->tree,"/clock-provider"),
	};
	if((error=device_register(drv_system,fixture->supplier)))return error;
	if((error=driver_call_probe(fixture->supplier)))return error;
	fixture->provider=(clk_provider){
		.dev=fixture->supplier,.of_fdt=fixture->tree,
		.of_node=of_path_offset(fixture->tree,"/clock-provider"),
		.of_node_valid=true,.clocks=fixture->slots,.num_clocks=2,.clock_cells=1,
	};
	if((error=clk_provider_register(&fixture->provider)))return error;
	fixture->provider_registered=true;
	const driver*driver=driver_find_by_node(fixture->tree,node,&match);
	if(!driver||!(fixture->port=device_create_by_driver(driver)))return ENODEV;
	fixture->port->of=(of_node){.fdt=&fixture->tree,.node=node,.match=match};
	fixture->port->status=DEVICE_PROBING;
	strlcpy(fixture->port->id,"uartdm-model",sizeof(fixture->port->id));
	fixture->resource=(device_mem){
		.base=(uintn_t)fixture->registers,.length=sizeof(fixture->registers),
	};
	fixture->port->res=&fixture->resource;
	return 0;
}

static void fixture_free(uartdm_fixture*fixture){
	if(fixture->port){
		if(fixture->port->driver->remove)(void)fixture->port->driver->remove(fixture->port);
		fixture->port->res=NULL;
		free(fixture->port->data);
		free(fixture->port);
	}
	if(fixture->provider_registered)(void)clk_provider_unregister(&fixture->provider);
	for(unsigned index=0;index<2;index++)if(fixture->clock_registered[index])
		(void)clk_hw_unregister(&fixture->clocks[index]);
	if(fixture->supplier){
		if(fixture->supplier->parent||fixture->supplier->unregistering)
			(void)device_unregister(fixture->supplier);
		if(!(fixture->supplier->parent||fixture->supplier->unregistering)){
			device_mem_free_all(fixture->supplier);
			free(fixture->supplier->data);
			free(fixture->supplier);
		}
	}
	free(fixture);
}

static void test_stuck_tx(bool fifo_ready){
	uartdm_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture){check(false,"allocate UART DM fixture");return;}
	if(fixture_init(fixture)){
		check(false,"initialize UART DM clocks and resources");goto done;
	}
	device*port=fixture->port;
	const serial_driver*driver=(const serial_driver*)port->driver;
	if(port->driver->probe(port)){
		check(false,"probe an enabled UART DM port");goto done;
	}
	if(fifo_ready)fixture->registers[0xa4/4]=4;
	check(driver->tx_wait(port,true)==EAGAIN,
		"nonblocking TX returns without poisoning a busy port");
	check(driver->tx_wait(port,false)==ETIMEDOUT,
		"stuck TX expires instead of spinning indefinitely");
	check(driver->tx_wait(port,true)==EIO,
		"the expired transmitter latches failure for later calls");
	fixture->registers[0xa4/4]=4;
	fixture->registers[0xb4/4]=0x80;
	check(driver->putc(port,false,'x')==-EIO&&fixture->registers[0x70/4]==0,
		"a failed port drops subsequent output without touching TX");
done:
	fixture_free(fixture);
}

static void test_ready_tx(void){
	uartdm_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture){check(false,"allocate ready UART DM fixture");return;}
	if(fixture_init(fixture)){
		check(false,"initialize ready UART DM fixture");goto done;
	}
	device*port=fixture->port;
	const serial_driver*driver=(const serial_driver*)port->driver;
	if(port->driver->probe(port)){
		check(false,"probe a ready UART DM port");goto done;
	}
	fixture->registers[0xa4/4]=12;
	int result=driver->putc(port,false,'x');
	if(result!=1)log_debug("ready TX result=%d status=%#x fifo=%#x count=%#x",
		result,fixture->registers[0xa4/4],fixture->registers[0x70/4],fixture->registers[0x40/4]);
	check(result==1&&fixture->registers[0x70/4]=='x'&&
		fixture->registers[0x40/4]==1,
		"an empty transmitter accepts output without a stale TX interrupt");
done:
	fixture_free(fixture);
}

static void test_disabled_clocks(void){
	uartdm_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture){check(false,"allocate disabled UART DM fixture");return;}
	if(fixture_init(fixture)){
		check(false,"initialize disabled UART DM clocks and resources");goto done;
	}
	fixture->fail_enable=true;
	fixture->registers[0xa4/4]=4;
	fixture->registers[0xb4/4]=0x80;
	device*port=fixture->port;
	const serial_driver*driver=(const serial_driver*)port->driver;
	check(port->driver->probe(port)==EIO,
		"a clock enable failure prevents UART admission");
	check(driver->putc(port,false,'x')==-ENODEV&&fixture->registers[0x70/4]==0,
		"disabled resources cannot receive register writes");
	check(!fixture->clocks[0].enable_count&&!fixture->clocks[1].enable_count,
		"a failed probe releases its clock enables");
done:
	fixture_free(fixture);
}

static void test_failed_cleanup(void){
	uartdm_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture){check(false,"allocate clock rollback fixture");return;}
	if(fixture_init(fixture)){
		check(false,"initialize clock rollback fixture");goto done;
	}
	fixture->fail_core_enable=true;
	fixture->fail_disable=true;
	device*port=fixture->port;
	check(port->driver->probe(port)==EBUSY&&port->remove_pending&&fixture->active[0],
		"failed clock rollback retains ownership for removal");
	fixture->fail_disable=false;
	check(port->driver->remove(port)==0&&!fixture->active[0]&&!fixture->active[1],
		"retained clock resources can be released on retry");
done:
	fixture_free(fixture);
}

static int msm_uartdm_selftest(void){
	passed=failed=0;
	test_disabled_clocks();
	test_failed_cleanup();
	test_stuck_tx(false);
	test_stuck_tx(true);
	test_ready_tx();
	log_info("MSM UART DM self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(msm_uartdm,"msm-uartdm",
	"UART DM resource admission and bounded transmit failures",
	msm_uartdm_selftest,SELFTEST_DEFAULT);
