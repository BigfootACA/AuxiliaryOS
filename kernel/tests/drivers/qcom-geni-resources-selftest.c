/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/serial/msm-geni-private.h"
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/mm/mmio.h>
#include<kernel/tty/serial.h>

typedef struct geni_resource_fixture{
	fdt tree;
	device supplier,wrapper_dev,ports[2];
	driver wrapper_driver;
	geni_wrapper wrapper;
	geni_port ports_data[2];
	clk_hw clocks[3];
	clk_hw*clock_slots[3];
	bool clock_registered[3];
	clk_provider clock_provider;
	icc_provider icc_provider;
	void*icc_nodes[6];
	uint32_t icc_average[6],icc_peak[6];
	unsigned clock_fail;
	unsigned icc_fail_after,icc_votes,clock_enables;
	unsigned icc_atomic;
	bool clock_was_failed;
}geni_resource_fixture;

/* An exact multiple of the oversampled 115200 and 230400 baud rates. */
#define RESOURCE_CLOCK_RATE 7372800U

static int resource_clock_enable(clk_hw*hw){
	geni_resource_fixture*test=hw->private;
	unsigned index=(unsigned)(hw-test->clocks);
	if(index==test->clock_fail){
		test->clock_was_failed=true;
		return EIO;
	}
	test->clock_enables++;
	return 0;
}

static void resource_clock_disable(clk_hw*hw){
	geni_resource_fixture*test=hw->private;
	if(test->clock_enables)test->clock_enables--;
}

static int resource_clock_is_enabled(clk_hw*hw){
	return hw->enable_count!=0;
}

static uint64_t resource_clock_rate(clk_hw*hw,uint64_t parent){
	(void)hw;
	(void)parent;
	return RESOURCE_CLOCK_RATE;
}

static int resource_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent){
	(void)hw;
	(void)parent;
	return rate==RESOURCE_CLOCK_RATE?0:EINVAL;
}

static const clk_ops resource_clock_ops={
	.enable=resource_clock_enable,
	.disable=resource_clock_disable,
	.is_enabled=resource_clock_is_enabled,
	.recalc_rate=resource_clock_rate,
	.set_rate=resource_clock_set_rate,
};

static int resource_icc_set(
	icc_provider*provider,const icc_path*path,const icc_endpoint*source,
	const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing
){
	geni_resource_fixture*test=provider->data;
	(void)path;
	(void)destination;
	(void)releasing;
	/* Real providers wait for the RPMh or RPM acknowledgement here. */
	if(!sched_can_block())test->icc_atomic++;
	if((average||peak)&&test->icc_fail_after&&++test->icc_votes==test->icc_fail_after)
		return EIO;
	if(source->args[0]<ARRAY_SIZE(test->icc_average)){
		test->icc_average[source->args[0]]=average;
		test->icc_peak[source->args[0]]=peak;
	}
	return 0;
}

static int resource_property(
	fdt tree,const char*path,const char*name,const void*value,int length
){
	int node=fdt_path_offset(tree,path);
	return node<0?node:fdt_setprop(tree,node,name,value,length);
}

static int resource_property_u32(fdt tree,const char*path,const char*name,uint32_t value){
	fdt32_t encoded=cpu_to_fdt32(value);
	return resource_property(tree,path,name,&encoded,sizeof(encoded));
}

static device*resource_device(geni_resource_fixture*test,const char*path,device*dev){
	int node=fdt_path_offset(test->tree,path);
	if(node<0)return NULL;
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	strlcpy(dev->id,path+1,sizeof(dev->id));
	dev->status=DEVICE_STARTED;
	return dev;
}

static int resource_refresh_devices(geni_resource_fixture*test){
	static const char*paths[]={"/clocks","/wrapper","/wrapper/uart0","/wrapper/uart1"};
	device*devices[]={&test->supplier,&test->wrapper_dev,&test->ports[0],&test->ports[1]};
	for(unsigned i=0;i<ARRAY_SIZE(devices);i++){
		int node=fdt_path_offset(test->tree,paths[i]);
		if(node<0)return node;
		devices[i]->of.node=node;
	}
	return 0;
}

static int resource_clock_properties(fdt tree,const char*path,bool generic){
	static const char names[]="m-ahb\0s-ahb\0se";
	fdt32_t clocks[6];
	for(unsigned i=0;i<3;i++){
		clocks[i*2]=cpu_to_fdt32(1);
		clocks[i*2+1]=cpu_to_fdt32(i);
	}
	int r=resource_property(tree,path,"clocks",clocks,sizeof(clocks));
	if(!r)r=resource_property(tree,path,"clock-names",names,sizeof(names));
	if(!r&&generic)return resource_property(tree,path,"operating-points-v2",NULL,0);
	return r;
}

static int resource_interconnects(fdt tree,const char*path,unsigned paths){
	fdt32_t links[24]={0};
	static const char names[]="qup-core\0qup-config\0qup-memory";
	static const char two_names[]="qup-core\0qup-config";
	if(paths>ARRAY_SIZE(links)/6)return EINVAL;
	for(unsigned i=0;i<paths;i++){
		unsigned at=i*6;
		links[at]=cpu_to_fdt32(2),links[at+1]=cpu_to_fdt32(i*2);
		links[at+2]=0,links[at+3]=cpu_to_fdt32(2);
		links[at+4]=cpu_to_fdt32(i*2+1),links[at+5]=0;
	}
	int r=resource_property(tree,path,"interconnects",links,paths*6*sizeof(*links));
	if(!r){
		unsigned length=paths==1?sizeof("qup-core"):paths==2?sizeof(two_names):sizeof(names);
		r=resource_property(tree,path,"interconnect-names",names,length);
	}
	return r;
}

static void resource_free(geni_resource_fixture*test){
	for(unsigned i=0;i<2;i++)msm_geni_uart_release_resources(&test->ports_data[i]);
	for(unsigned i=0;i<ARRAY_SIZE(test->wrapper.clocks);i++)clk_put(test->wrapper.clocks[i]);
	if(test->clock_provider.registered)(void)clk_provider_unregister(&test->clock_provider);
	if(test->icc_provider.registered)(void)icc_provider_unregister(&test->icc_provider);
	for(unsigned i=0;i<ARRAY_SIZE(test->clocks);i++)if(test->clock_registered[i])
		(void)clk_hw_unregister(&test->clocks[i]);
	free(test->tree);
}

static int resource_init(geni_resource_fixture*test){
	static const char*nodes[]={"clocks","icc","wrapper"};
	int wrapper;
	memzero(test,sizeof(*test));
	if(!(test->tree=malloc(8192)))return ENOMEM;
	if(fdt_create_empty_tree(test->tree,8192)){log_error("tree");return EINVAL;}
	for(unsigned i=0;i<ARRAY_SIZE(nodes);i++)
		if(fdt_add_subnode(test->tree,0,nodes[i])<0){log_error("node");return EINVAL;}
	wrapper=fdt_path_offset(test->tree,"/wrapper");
	if(wrapper<0||fdt_add_subnode(test->tree,wrapper,"uart0")<0||
		fdt_add_subnode(test->tree,wrapper,"uart1")<0){log_error("child");return EINVAL;}
	if(resource_property_u32(test->tree,"/clocks","phandle",1)||
		resource_property_u32(test->tree,"/clocks","#clock-cells",1)||
		resource_property_u32(test->tree,"/icc","phandle",2)||
		resource_property_u32(test->tree,"/icc","#interconnect-cells",2)||
		resource_property_u32(test->tree,"/wrapper","phandle",3)){log_error("props");return EINVAL;}
	if(!resource_device(test,"/clocks",&test->supplier)){log_error("supplier");return EINVAL;}
	if(!resource_device(test,"/wrapper",&test->wrapper_dev)){log_error("wrapper");return EINVAL;}
	for(unsigned i=0;i<2;i++){
		char path[32];
		snprintf(path,sizeof(path),"/wrapper/uart%u",i);
		if(!resource_device(test,path,&test->ports[i])){log_error("port");return EINVAL;}
		if(resource_clock_properties(test->tree,path,false)||
			resource_interconnects(test->tree,path,2)){log_error("port props");return EINVAL;}
		test->ports[i].parent=&test->wrapper_dev;
		test->ports_data[i].se.dev=&test->ports[i];
	}
	if(resource_clock_properties(test->tree,"/wrapper",false)){log_error("wrapper props");return EINVAL;}
	static const char*clock_names[]={"m-ahb","s-ahb","se"};
	for(unsigned i=0;i<ARRAY_SIZE(test->clocks);i++){
		test->clocks[i]=(clk_hw){
			.name=clock_names[i],.ops=&resource_clock_ops,.private=test,
		};
		test->clock_slots[i]=&test->clocks[i];
		if(clk_hw_register(&test->clocks[i])){log_error("hw");return EINVAL;}
		test->clock_registered[i]=true;
	}
	test->clock_provider=(clk_provider){
		.dev=&test->supplier,.of_fdt=test->tree,.of_node=fdt_path_offset(test->tree,"/clocks"),
		.clocks=test->clock_slots,.num_clocks=ARRAY_SIZE(test->clock_slots),.clock_cells=1,
		.xlate=clk_provider_simple_xlate,.of_node_valid=true,
	};
	if(clk_provider_register(&test->clock_provider)){log_error("clock provider");return EINVAL;}
	for(unsigned i=0;i<ARRAY_SIZE(test->icc_nodes);i++)test->icc_nodes[i]=(void*)(uintptr_t)(i+1);
	test->icc_provider=(icc_provider){
		.dev=&test->wrapper_dev,.of_fdt=test->tree,.of_node=fdt_path_offset(test->tree,"/icc"),
		.cells=2,.xlate=icc_provider_onecell_xlate,.set=resource_icc_set,
		.nodes=test->icc_nodes,.num_nodes=ARRAY_SIZE(test->icc_nodes),.data=test,
		.of_node_valid=true,
	};
	if(icc_provider_register(&test->icc_provider)){log_error("icc provider");return EINVAL;}
	strlcpy(test->wrapper_driver.id,"qcom-geni-se",sizeof(test->wrapper_driver.id));
	test->wrapper_dev.driver=&test->wrapper_driver;
	test->wrapper.dev=&test->wrapper_dev;
	for(unsigned i=0;i<2;i++)if(!(test->wrapper.clocks[i]=clk_get(&test->wrapper_dev,i?"s-ahb":"m-ahb"))){log_error("wrapper clock %u",i);return EINVAL;}
	test->wrapper.num_clocks=2;
	test->wrapper_dev.data=&test->wrapper;
	test->clock_fail=UINT_MAX;
	return resource_refresh_devices(test);
}

static int qcom_geni_resources_selftest(void){
	geni_resource_fixture*test;
	geni_se generic;
	uint8_t*registers=NULL,*snapshot=NULL;
	unsigned passed=0,failed=0;
	int r=0;
	#define check(test_expr,message) do{ \
		if(test_expr)passed++; \
		else{failed++;log_error("GENI resource self test: %s",message);} \
	}while(0)
	#define require(test_expr,message) do{ \
		if(!(test_expr)){failed++;log_error("GENI resource self test: %s",message);r=EIO;goto out;} \
	}while(0)
	if(!(test=zalloc(sizeof(*test))))return ENOMEM;
	r=resource_init(test);
	if(r){
		failed++;
		log_error("GENI resource self test: fixture initialization failed");
		goto out;
	}
	registers=zalloc(0x2000);
	snapshot=malloc(0x2000);
	require(registers&&snapshot,"allocate console handoff registers");
	of_match*match=NULL;
	const driver*uart=driver_find_by_compatible("qcom,geni-uart",
		sizeof("qcom,geni-uart")-1,&match);
	require(uart&&match,"resolve the production ordinary UART match");
	geni_port*port=&test->ports_data[0];
	device*dev=&test->ports[0];
	device_mem resource={.base=(uintptr_t)registers,.length=0x2000};
	dev->driver=uart,dev->of.match=match,dev->data=port,dev->res=&resource;
	dev->features.early=true;
	mmio_write32(registers+GENI_FW_REVISION_RO,GENI_SE_UART<<FW_REV_PROTOCOL_SHFT);
	require(!uart->probe(dev),"probe the early console using the ordinary UART binding");
	check(port->early_configured&&!port->dma_mode&&!port->rx_dma_buf&&
		dev->features.console&&!mmio_read32(registers+SE_GENI_DMA_MODE_EN),
		"early probing selects FIFO even on a DMA-capable binding");
	(void)serial_ring_put(&port->rx,'R');
	mmio_write32(registers+SE_GENI_RX_FIFO_STATUS,1);
	memcpy(snapshot,registers,0x2000);
	dev->features.early=false;
	require(!msm_geni_uart_prepare_runtime(dev,port),"acquire early console runtime resources");
	check(port->runtime_ready&&port->resources_on&&!port->dma_mode&&
		!port->rx_dma_buf&&!memcmp(snapshot,registers,0x2000)&&
		!serial_ring_empty(&port->rx),
		"handoff acquires clocks and ICC without resetting FIFO or dropping pending RX");
	uint8_t line[80];
	memset(line,'x',sizeof(line));
	line[sizeof(line)-1]='\n';
	mmio_write32(registers+SE_GENI_M_IRQ_STATUS,M_TX_FIFO_WATERMARK_EN|M_CMD_DONE_EN);
		ssize_t written=serial_call_write_flags(
			dev,false,line,sizeof(line),SERIAL_WRITE_ONLCR
		);
	check(written==(ssize_t)sizeof(line)&&!port->tx_dma_active&&!port->rx_dma_buf&&
		!mmio_read32(registers+SE_DMA_TX_LEN)&&
		mmio_read32(registers+0x270U)==sizeof(line)+1&&
		!(mmio_read32(registers+SE_GENI_M_IRQ_EN)&M_TX_FIFO_WATERMARK_EN),
		"a complete console line uses synchronous FIFO TX after handoff");
	msm_geni_uart_release_resources(port);
	port->early_configured=false;
	dev->features.console=false;
	dev->features.logger=false;
	require(sched_can_block(),"run the runtime setup checks in a context that may block");
	test->icc_atomic=0;
	require(!msm_geni_uart_prepare_runtime(dev,port),"set up an ordinary UART at runtime");
	check(port->runtime_ready&&port->baud_rate==115200&&
		test->icc_average[0]==9600&&test->icc_average[2]==116,
		"runtime setup votes the QUP paths for the default baud rate");
	check(!test->icc_atomic,"runtime setup votes the QUP paths without a spinlock held");
	test->icc_atomic=0;
	require(!msm_geni_uart_set_baud(port,230400),"change the baud rate");
	check(port->baud_rate==230400&&test->icc_average[0]==25000&&test->icc_average[2]==231,
		"a baud rate change updates the QUP votes");
	check(!msm_geni_uart_stop_io(port)&&port->resources_on,"stopping I/O keeps the QUP votes");
	msm_geni_uart_release_resources(port);
	check(!port->runtime_ready&&!test->icc_average[0]&&!test->icc_average[2],
		"release drops the QUP votes");
	check(!test->icc_atomic,"baud rate changes and release vote without a spinlock held");
	port->se.base=NULL;
	dev->res=NULL;
	r=msm_geni_uart_prepare_resources(&test->ports_data[0]);
	require(!r,"prepare UART resources");
	check(test->ports_data[0].se.icc_paths[0]&&test->ports_data[0].se.icc_paths[1]&&
		!test->ports_data[0].se.icc_paths[2],"two-cell UART keeps qup-memory optional");
	check(test->ports_data[0].se.icc_refs==1&&test->clocks[2].enable_count==1,
		"enable ICC and the serial-engine clock as one runtime resource");
	msm_geni_uart_release_resources(&test->ports_data[0]);
	check(!test->ports_data[0].se.icc_paths[0]&&!test->ports_data[0].se.clock&&
		!test->clocks[2].enable_count,"release ICC paths and clock references");
	msm_geni_uart_release_resources(&test->ports_data[0]);
	check(test->clock_enables==0,"repeated release does not underflow a shared clock");

	require(!msm_geni_uart_prepare_resources(&test->ports_data[0])&&
		!msm_geni_uart_prepare_resources(&test->ports_data[1]),"prepare two engines sharing a wrapper");
	msm_geni_uart_release_resources(&test->ports_data[0]);
	check(test->clocks[0].enable_count&&test->clocks[1].enable_count,
		"releasing one engine preserves wrapper clocks for the peer");
	msm_geni_uart_release_resources(&test->ports_data[1]);
	check(!test->clocks[0].enable_count&&!test->clocks[1].enable_count,
		"the last engine releases shared wrapper clocks");

	for(unsigned fail=0;fail<3;fail++){
		test->clock_fail=fail,test->clock_was_failed=false;
		check(msm_geni_uart_prepare_resources(&test->ports_data[0])==EIO&&test->clock_was_failed,
			"propagate each clock enable failure");
		check(!test->ports_data[0].se.icc_paths[0]&&!test->ports_data[0].se.clock&&
			test->clock_enables==0,"roll back ICC and clocks after an enable failure");
	}
	test->clock_fail=UINT_MAX;
	test->icc_fail_after=2;
	check(msm_geni_uart_prepare_resources(&test->ports_data[0])==EIO,
		"propagate a failed second ICC vote");
	check(!test->ports_data[0].se.icc_paths[0]&&!test->ports_data[0].se.icc_paths[1]&&
		!test->ports_data[0].se.icc_refs,"roll back every ICC path after a vote failure");
	test->icc_fail_after=0;

	require(!resource_interconnects(test->tree,"/wrapper/uart0",1),"shrink to two ICC names");
	test->ports_data[0].se.wrapper=&test->wrapper;
	check(geni_se_icc_get(&test->ports_data[0].se)==EINVAL&&
		!test->ports_data[0].se.icc_paths[0],"a native binding with one path is invalid");
	test->ports_data[0].se.wrapper=NULL;
	require(!resource_interconnects(test->tree,"/wrapper/uart0",2),"restore two ICC names");

	require(!resource_interconnects(test->tree,"/wrapper/uart0",3),"expose three ICC names");
	generic=(geni_se){.dev=&test->ports[0],.wrapper=&test->wrapper};
	require(!geni_se_icc_get(&generic),"acquire three interconnect paths");
	check(generic.icc_paths[0]&&generic.icc_paths[1]&&generic.icc_paths[2],
		"resolve core, config and memory paths from the shared helper");
	require(!geni_se_icc_set_bw(&generic,1,115,115),"vote a generic interconnect path");
	require(!geni_se_icc_enable(&generic),"enable generic interconnect resources");
	check(generic.icc_refs==1,"retain the generic interconnect request");
	check(!geni_se_icc_disable(&generic),"disable generic interconnect resources");
	geni_se_resources_put(&generic);
	check(!generic.icc_paths[0]&&!generic.wrapper,"generic put releases all references");
	require(!resource_interconnects(test->tree,"/wrapper/uart0",2),"restore two ICC names");

out:
	resource_free(test);
	free(snapshot);
	free(registers);
	free(test);
	log_info("=== Qualcomm GENI resource self test: %u passed, %u failed ===",passed,failed);
	#undef require
	#undef check
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_geni_resources,"qcom-geni-resources",
	"Qualcomm GENI resource lifetime self test",qcom_geni_resources_selftest,
	SELFTEST_DEFAULT);
