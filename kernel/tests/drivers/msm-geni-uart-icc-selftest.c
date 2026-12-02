/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The GENI UART votes its QUP interconnect paths before any clock and drops
 * the vote after them, as Linux geni_se_resources_on/off(): after a kexec the
 * previous OS may have removed the votes, and an SE register reached over an
 * unvoted path resets the SoC.
 */
#define TAG "msm-geni-uart-icc-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/soc/interconnect.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/serial/msm-geni-private.h"

#ifdef CONFIG_FULL_SELFTEST
extern int msm_geni_uart_test_enable(geni_port*port);
extern void msm_geni_uart_test_disable(geni_port*port);

struct icc_fixture{
	fdt tree;
	device supplier,consumer;
	icc_provider icc;
	void*nodes[1];
	geni_port port;
	geni_wrapper wrapper;
	clk_hw clock_hw;
	clk clock;
	char events[32];
	unsigned count;
	bool voted;
	bool clock_before_vote;
	bool vote_dropped_early;
	bool clock_on;
};

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static void event(struct icc_fixture*f,char value){
	if(f->count+1U<sizeof(f->events)){
		f->events[f->count++]=value;
		f->events[f->count]=0;
	}
}

static int vote_set(icc_provider*p,const icc_path*request,const icc_endpoint*source,
	const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing){
	struct icc_fixture*f=p->data;
	(void)request;
	(void)source;
	(void)destination;
	(void)releasing;
	f->voted=average||peak;
	if(!f->voted&&f->clock_on)f->vote_dropped_early=true;
	event(f,f->voted?'I':'i');
	return 0;
}

static int clock_on(clk_hw*hw){
	struct icc_fixture*f=hw->private;
	if(!f->voted)f->clock_before_vote=true;
	f->clock_on=true;
	event(f,'C');
	return 0;
}

static void clock_off(clk_hw*hw){
	struct icc_fixture*f=hw->private;
	f->clock_on=false;
	event(f,'c');
}

static const clk_ops clock_ops={.enable=clock_on,.disable=clock_off};

static int fixture_init(struct icc_fixture*f){
	fdt32_t paths[]={cpu_to_fdt32(1),0,cpu_to_fdt32(1),0};
	int n,r;
	f->tree=zalloc(4096);
	if(!f->tree)return ENOMEM;
	if((r=fdt_create_empty_tree(f->tree,4096)))return -r;
	n=fdt_add_subnode(f->tree,0,"supplier");
	if(n<0)return -n;
	if((r=fdt_setprop_u32(f->tree,n,"phandle",1))||
		(r=fdt_setprop_u32(f->tree,n,"#interconnect-cells",1)))return -r;
	n=fdt_add_subnode(f->tree,0,"consumer");
	if(n<0)return -n;
	if((r=fdt_setprop(f->tree,n,"interconnects",paths,sizeof(paths))))return -r;
	f->consumer.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/consumer")};
	f->supplier.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/supplier")};
	f->supplier.status=DEVICE_STARTED;
	f->nodes[0]=f;
	f->icc=(icc_provider){.dev=&f->supplier,.cells=1,.nodes=f->nodes,.num_nodes=1,
		.xlate=icc_provider_onecell_xlate,.set=vote_set,.data=f,
		.of_fdt=f->tree,.of_node=f->supplier.of.node,.of_node_valid=true};
	if((r=icc_provider_register(&f->icc)))return r;
	f->clock_hw=(clk_hw){.name="geni-uart-icc-test-se",.ops=&clock_ops,.private=f};
	f->clock=(clk){.hw=&f->clock_hw,.consumer=&f->consumer};
	f->port.se.dev=&f->consumer;
	f->port.se.wrapper=&f->wrapper;
	f->port.se.clock=&f->clock;
	f->port.se.icc_paths[1]=icc_get(&f->consumer,NULL);
	if(!f->port.se.icc_paths[1])return errno?:EIO;
	f->port.se.icc_average[1]=f->port.se.icc_peak[1]=1;
	f->port.icc_ready=true;
	return 0;
}

static int msm_geni_uart_icc_selftest(void){
	struct icc_fixture*f=zalloc(sizeof(*f));
	int r;
	passed=failed=0;
	if(!f)return ENOMEM;
	r=fixture_init(f);
	check(!r,"build a UART with a QUP config path and an SE clock");
	if(!r){
		check(!msm_geni_uart_test_enable(&f->port)&&f->voted&&f->clock_on&&!f->clock_before_vote,
			"the UART votes its QUP path before it enables any clock");
		msm_geni_uart_test_disable(&f->port);
		check(!f->voted&&!f->clock_on&&!f->vote_dropped_early,
			"the UART drops the vote only after its clocks are off");
		log_debug("UART resource events: %s",f->events);
	}
	if(f->port.se.icc_paths[1])icc_put(f->port.se.icc_paths[1]);
	if(f->icc.registered)(void)icc_provider_unregister(&f->icc);
	free(f->tree);
	free(f);
	log_info("GENI UART interconnect self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(msm_geni_uart_icc,"msm-geni-uart-icc","GENI UART interconnect vote ordering",
	msm_geni_uart_icc_selftest,SELFTEST_DEFAULT);
#endif
