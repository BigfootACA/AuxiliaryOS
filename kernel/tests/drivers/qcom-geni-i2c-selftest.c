/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/connections/i2c/qcom-geni-i2c/geni-i2c-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/signal.h>

typedef struct geni_i2c_stop_test{
	int result;
	unsigned calls;
}geni_i2c_stop_test;

static int geni_i2c_test_stop(dma_chan*chan){
	geni_i2c_stop_test*test=chan->private;
	test->calls++;
	return test->result;
}

static dma_status geni_i2c_test_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state){
	geni_i2c_stop_test*test=chan->private;
	(void)cookie;
	if(state)state->error=test->result;
	return DMA_TX_ERROR;
}

static int geni_i2c_test_supplier(unsigned cells,bool enabled,bool known){
	fdt tree=zalloc(2048);
	if(!tree)return ENOMEM;
	int r=EINVAL,node;
	if(fdt_create_empty_tree(tree,2048))goto out;
	if(fdt_add_subnode(tree,0,"i2c")<0)goto out;
	node=fdt_add_subnode(tree,0,"dma");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||fdt_setprop_u32(tree,node,"#dma-cells",cells)||
		fdt_setprop_string(tree,node,"compatible",known?(cells==3?"qcom,sdm845-gpi-dma":"qcom,gpi-dma"):"selftest,unbound-dma")||
		fdt_setprop_string(tree,node,"status",enabled?"okay":"disabled"))goto out;
	fdt32_t args[12]={0};
	for(unsigned i=0;i<2;i++){
		unsigned at=i*(cells+1);
		args[at]=cpu_to_fdt32(1);
		args[at+1]=cpu_to_fdt32(i);
		args[at+2]=cpu_to_fdt32(6);
		args[at+3]=cpu_to_fdt32(3);
		if(cells==5)args[at+4]=cpu_to_fdt32(64);
	}
	node=fdt_path_offset(tree,"/i2c");
	static const char names[]="tx\0rx";
	if(fdt_setprop(tree,node,"dmas",args,2*(cells+1)*sizeof(*args))||
		fdt_setprop(tree,node,"dma-names",names,sizeof(names)))goto out;
	device dev={.of={.fdt=&tree,.node=fdt_path_offset(tree,"/i2c")}};
	r=geni_i2c_probe_check(&dev);
out:
	free(tree);
	return r;
}

static int qcom_geni_i2c_selftest(void){
	const dma_device_ops ops={.terminate_all=geni_i2c_test_stop,.tx_status=geni_i2c_test_status};
	dma_device engine={.ops=&ops};
	geni_i2c_stop_test tx_stop={.result=EIO},rx_stop={0};
	device wrapper={0},provider={0},se={.parent=&wrapper};
	engine.dev=&provider;
	dma_chan tx={.dev=&provider,.device=&engine,.private=&tx_stop};
	dma_chan rx={.dev=&provider,.device=&engine,.private=&rx_stop};
	geni_wrapper wrapper_data={.dev=&wrapper};
	geni_i2c i2c={.dev=&se,.se={.dev=&se,.wrapper=&wrapper_data},.tx_channel=&tx,.rx_channel=&rx};
	unsigned passed=0,failed=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GENI I2C self test: %s",message);} \
	}while(0)
	const geni_i2c_clock*timing=NULL;
	check(!geni_i2c_timing_lookup(19200000U,100000U,&timing)&&timing&&
		timing->divider==7U&&timing->high==10U&&timing->low==12U&&timing->cycle==26U,
		"19.2 MHz standard mode timing matches the mainline table");
	check(!geni_i2c_timing_lookup(19200000U,400000U,&timing)&&timing&&
		timing->divider==2U&&timing->high==5U&&timing->low==11U&&timing->cycle==22U,
		"19.2 MHz fast mode timing matches the mainline table");
	check(!geni_i2c_timing_lookup(19200000U,1000000U,&timing)&&timing&&
		timing->divider==1U&&timing->high==2U&&timing->low==8U&&timing->cycle==18U,
		"19.2 MHz fast-plus timing matches the mainline table");
	check(!geni_i2c_timing_lookup(32000000U,100000U,&timing)&&timing&&
		timing->divider==12U&&timing->high==9U&&timing->low==10U&&timing->cycle==26U,
		"32 MHz standard mode uses the mainline counters, not the legacy row");
	check(!geni_i2c_timing_lookup(32000000U,400000U,&timing)&&timing&&
		timing->divider==4U&&timing->high==3U&&timing->low==9U&&timing->cycle==19U,
		"32 MHz fast mode timing matches the mainline table");
	check(!geni_i2c_timing_lookup(32000000U,1000000U,&timing)&&timing&&
		timing->divider==2U&&timing->high==3U&&timing->low==5U&&timing->cycle==15U,
		"32 MHz fast-plus timing matches the mainline table");
	check(geni_i2c_timing_lookup(19200000U,123456U,&timing)==EINVAL,
		"unsupported bus frequency is rejected");
	i2c_msg msgs[3]={{.addr=0x50},{.addr=0x51},{.addr=0x52}};
	uint32_t first=geni_i2c_msg_params(&msgs[0],false);
	uint32_t middle=geni_i2c_msg_params(&msgs[1],false);
	uint32_t last=geni_i2c_msg_params(&msgs[2],true);
	check((first&GENI_I2C_STOP_STRETCH)&&(middle&GENI_I2C_STOP_STRETCH)&&
		!(last&GENI_I2C_STOP_STRETCH),
		"only the last message releases the bus, giving repeated starts between messages");
	check((first&GENI_I2C_SLV_ADDR_MASK)==((0x50U<<GENI_I2C_SLV_ADDR_SHIFT)&GENI_I2C_SLV_ADDR_MASK),
		"message parameters carry the 7-bit slave address");
	msgs[0].flags=I2C_M_IGNORE_NAK;
	msgs[0].len=msgs[1].len=2;
	check(geni_i2c_msg_params(&msgs[0],true)&GENI_I2C_IGNORE_ADDR_NACK,
		"ignore-NACK is propagated into the command parameters");
	check(geni_i2c_msg_opcode(&msgs[0])==GENI_I2C_WRITE,"write opcode is selected");
	msgs[1].flags=I2C_M_RD;
	check(geni_i2c_msg_opcode(&msgs[1])==GENI_I2C_READ,"read opcode is selected");
	msgs[2].len=0;
	check(geni_i2c_msg_opcode(&msgs[2])==GENI_I2C_ADDR_ONLY,
		"zero-length message becomes an address-only command");
	check(geni_i2c_status_error(M_GP_IRQ_1_EN,0,false)==ENXIO,
		"an address NACK is reported as ENXIO");
	check(geni_i2c_status_error(M_GP_IRQ_1_EN,4,false)==EIO,
		"a write data NACK is distinct from an address NACK");
	check(!geni_i2c_status_error(M_GP_IRQ_1_EN,4,true),
		"a read data NACK follows the mainline completion path");
	check(geni_i2c_status_error(M_GP_IRQ_4_EN,0,false)==EAGAIN,
		"lost arbitration is retryable");
	check(geni_i2c_status_error(M_GP_IRQ_3_EN,0,false)==EPROTO,
		"bus protocol errors are reported as EPROTO");
	check(geni_i2c_status_error(M_GP_IRQ_0_EN,0,false)==EIO&&
		!geni_i2c_status_error(0,0,false),
		"unknown and absent error bits are classified correctly");
	check(geni_i2c_master_hub.master_hub&&geni_i2c_master_hub.no_internal_dma&&
		geni_i2c_master_hub.fallback_tx_depth==16U,
		"the master hub profile has no internal DMA profile and a fixed FIFO depth");
	for(unsigned cells=3;cells<=5;cells+=2){
		check(geni_i2c_test_supplier(cells,true,true)==EPROBE_DEFER,"wait for a declared DMA supplier before acquiring powered resources");
		check(!geni_i2c_test_supplier(cells,false,true),"a disabled optional DMA supplier does not block FIFO probing");
		check(!geni_i2c_test_supplier(cells,true,false),"an unsupported optional DMA supplier does not block FIFO probing");
	}
	check(geni_i2c_dma_device(&i2c)==&wrapper,"SE DMA uses its wrapper stream");
	i2c.gpi_mode=true;
	check(geni_i2c_dma_device(&i2c)==&wrapper,"GPI I2C data uses its SE wrapper stream");
	se.parent=NULL;
	check(geni_i2c_dma_device(&i2c)==&wrapper,"the explicit SE wrapper survives different DT nesting");
	i2c.gpi_mode=false;
	i2c.se.wrapper=NULL;
	check(geni_i2c_dma_device(&i2c)==&se,"standalone SE DMA preserves its own stream");
	i2c.gpi_mode=true;
	i2c.se.wrapper=&wrapper_data;
	wrapper.dma_mask=UINT32_MAX;
	provider.dma_mask=0xffff;
	if(geni_i2c_gpi_alloc_buffer(&i2c,16,false)!=0)return ENOMEM;
	void*buffer=i2c.gpi_buffer;
	check(i2c.gpi_address<=UINT32_MAX-15U,"coherent allocation obeys the SE wrapper's mask");
	check(!((uintptr_t)buffer&(PAGE_SIZE-1U)),"DMA read cache lines cannot overlap another heap object");
	memset(buffer,0x5a,16);
	check(geni_i2c_gpi_recover(&i2c)==EIO&&i2c.gpi_buffer&&
		i2c.gpi_buffer==buffer&&i2c.gpi_length==16&&*(uint8_t*)buffer==0x5a,
		"retain DMA memory and its mapping when termination fails");
	tx_stop.result=0;
	check(!geni_i2c_gpi_recover(&i2c)&&!i2c.gpi_buffer&&tx_stop.calls==2&&rx_stop.calls==2,
		"free the retained buffer only after both channels terminate");
	check(!geni_i2c_gpi_recover(&i2c)&&tx_stop.calls==2&&rx_stop.calls==2,
		"clean transfers require no redundant recovery");
	completion_init(&i2c.complete,"geni-i2c-test-wait");
	i2c.adapter.timeout_ms=10;
	i2c.gpi_wait_trace=true;
	uintn_t flags=irq_save();
	int r=geni_i2c_wait_gpi(&i2c,1);
	check(r==EAGAIN&&!irq_enabled(),"reject a completion wait inside an atomic section");
	irq_restore(flags);
	task*current=task_current();
	signal_state*saved=current->signals;
	signal_state*signals=signal_state_new();
	if(!signals)return ENOMEM;
	signals->pending=sigmask(SIGUSR1);
	current->signals=signals;
	/* Match syscall masking without opening an irq_save() atomic section. */
	flags=arm_read_daif();
	arm_disable_irq();
	r=geni_i2c_wait_gpi(&i2c,1);
	bool masked=!irq_enabled();
	arm_write_daif(flags);
	current->signals=saved;
	signal_state_free(signals);
	check(r==EINTR&&masked,
		"a pending signal returns once from a syscall-masked DMA wait");
	flags=arm_read_daif();
	arm_disable_irq();
	r=geni_i2c_wait_gpi(&i2c,1);
	masked=!irq_enabled();
	arm_write_daif(flags);
	check(r==ETIMEDOUT&&masked&&sched_can_block(),
		"a syscall-masked DMA wait sleeps and reaches its original deadline");
	i2c_msg msg={0};
	i2c.current=&msg;
	tx_stop.result=ENXIO;
	complete(&i2c.complete);
	check(geni_i2c_wait_gpi(&i2c,1)==ENXIO,"preserve a DMA NACK in the I2C result");
	tx_stop.result=EPROTO;
	complete(&i2c.complete);
	check(geni_i2c_wait_gpi(&i2c,1)==EPROTO,"preserve a DMA protocol error separately");
	log_info("=== Qualcomm GENI I2C self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_geni_i2c,"qcom-geni-i2c","Qualcomm GENI I2C self test",qcom_geni_i2c_selftest,SELFTEST_DEFAULT);
