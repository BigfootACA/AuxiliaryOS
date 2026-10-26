/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/gpu/adreno/platform.h"
#include"../../drivers/gpu/adreno/screen.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed,flushes;
static area flushed;
static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}
static int flush_screen(screen*output,const area*rect){
	(void)output;
	flushes++;flushed=*rect;
	return 0;
}
static void screen_tests(void){
	screen output;
	uint8_t pixels[128],a[128],b[128],replacement[128];
	area left={{0,0},{2,2}},right={{2,0},{4,2}},clipped={{3,1},{9,9}},dirty;
	adreno_screen_update first,second;
	memset(pixels,0xa5,sizeof(pixels));memset(a,0x11,sizeof(a));memset(b,0x22,sizeof(b));
	check(!screen_init(&output,pixels,sizeof(pixels),4U,2U,64U,FORMAT_RGBA8888),"initialize screen fixture");
	output.flush=flush_screen;flushes=0;
	check(!screen_flush(&output)&&!screen_get_dirty(&output,NULL),"clear initial damage through flush");
	check(!adreno_screen_begin(&output,&left,&first)&&!adreno_screen_begin(&output,&right,&second),
		"interleave two GPU transactions before either completes");
	check(!adreno_screen_commit(&first,a,0)&&!adreno_screen_commit(&second,b,0),"publish both disjoint updates");
	bool correct=true;
	for(unsigned y=0;y<2U;y++)for(unsigned x=0;x<64U;x++){
		uint8_t expected=x<8U?0x11U:x<16U?0x22U:0xa5U;
		if(pixels[y*64U+x]!=expected)correct=false;
	}
	check(correct,"second completion preserves earlier drawing and row padding");
	check(screen_get_dirty(&output,&dirty)&&dirty.s.x==0U&&dirty.s.y==0U&&
		dirty.d.x==4U&&dirty.d.y==2U,"merge accelerated damage under the screen lock");
	check(!screen_flush(&output)&&flushes==2U&&flushed.d.x==4U&&!output.dirty_valid,
		"flush accelerated damage after initial dirty state was cleared");
	check(!adreno_screen_begin(&output,&clipped,&first)&&first.rect.d.x==4U&&first.rect.d.y==2U&&
		!adreno_screen_commit(&first,a,0)&&screen_get_dirty(&output,&dirty)&&
		dirty.s.x==3U&&dirty.s.y==1U&&dirty.d.x==4U&&dirty.d.y==2U,"publish only clipped target damage");
	(void)screen_flush(&output);
	memcpy(b,pixels,sizeof(b));
	check(!adreno_screen_begin(&output,&left,&first)&&adreno_screen_commit(&first,a,EIO)==EIO&&
		!memcmp(pixels,b,sizeof(b))&&!output.dirty_valid,"failed GPU execution publishes neither pixels nor damage");
	check(!adreno_screen_begin(&output,&left,&first),"capture descriptor before a mode switch");
	check(!adreno_screen_source(&first,a,pixels,sizeof(pixels))&&!memcmp(a,pixels,sizeof(pixels)),
		"copy from the output screen snapshots source pixels under its lock");
	uintn_t flags=spinlock_lock_irqsave(&output.lock);
	output.buffer=replacement;output.generation++;
	memset(replacement,0x33,sizeof(replacement));
	spinlock_unlock_irqrestore(&output.lock,flags);
	check(adreno_screen_commit(&first,a,0)==ESTALE&&replacement[0]==0x33U&&!output.dirty_valid,
		"mode change rejects stale completion without touching either buffer");
	check(adreno_screen_source(&first,a,pixels,sizeof(pixels))==ESTALE,
		"mode change rejects copying from the retired screen buffer");
	check(!adreno_screen_begin(&output,&left,&first),"capture current mode descriptor");
	output.changing=true;
	check(adreno_screen_begin(&output,&left,&second)==EBUSY&&adreno_screen_commit(&first,a,0)==EBUSY,
		"mode transition rejects both admission and publication");
	output.changing=false;output.flushing=true;
	check(adreno_screen_begin(&output,&left,&second)==EBUSY&&adreno_screen_commit(&first,a,0)==EBUSY&&
		!output.dirty_valid,"flush transaction rejects admission and publication without damage");
	output.flushing=false;
}

typedef struct lifecycle_model{
	adreno_platform gpu;
	unsigned fail,aborts,starts,restores,publishes,bad;
	bool registered,retired,restore_fail;
}lifecycle_model;
static int stop_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	if(m->fail==1U)return ETIMEDOUT;
	if(m->fail==2U){gpu->exec.state=ADRENO_EXEC_FAULT;return EIO;}
	gpu->exec.state=ADRENO_EXEC_STOPPED;gpu->exec.power_on=false;
	return 0;
}
static int abort_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	m->aborts++;gpu->exec.state=ADRENO_EXEC_STOPPED;gpu->exec.power_on=false;
	return 0;
}
static int start_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	if(m->retired||gpu->exec.power_on)m->bad++;
	m->starts++;gpu->exec.state=ADRENO_EXEC_RUNNING;gpu->exec.power_on=true;
	return 0;
}
static int retire_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	m->retired=true;
	return m->fail==3U?EIO:0;
}
static int restore_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	if(gpu->exec.power_on)m->bad++;
	m->restores++;
	if(m->restore_fail)return EIO;
	m->retired=false;
	return 0;
}
static bool registered_gpu(adreno_platform*gpu){return ((lifecycle_model*)gpu)->registered;}
static void unregister_gpu(adreno_platform*gpu){
	((lifecycle_model*)gpu)->registered=false;
}
static int publish_gpu(adreno_platform*gpu){
	lifecycle_model*m=(void*)gpu;
	if(gpu->exec.state!=ADRENO_EXEC_RUNNING||m->retired)m->bad++;
	m->publishes++;m->registered=true;
	return 0;
}
static const adreno_lifecycle_ops lifecycle={.stop=stop_gpu,.abort=abort_gpu,.start=start_gpu,
	.retire=retire_gpu,.restore=restore_gpu,.registered=registered_gpu,
	.unregister=unregister_gpu,.publish=publish_gpu};
static void lifecycle_tests(void){
	lifecycle_model*m=zalloc(sizeof(*m));
	device dev={0};
	check(m!=NULL,"allocate platform handoff fixture");
	if(!m)return;
	for(unsigned stage=1U;stage<=5U;stage++){
		memzero(m,sizeof(*m));
		m->gpu.dev=&dev;m->gpu.lifecycle=&lifecycle;
		m->gpu.exec.state=ADRENO_EXEC_RUNNING;m->gpu.exec.power_on=true;
		m->registered=stage!=4U;m->restore_fail=stage==5U;
		m->fail=stage==4U?1U:stage==5U?3U:stage;
		adreno_handoff_setup(&m->gpu);
		device_handoff_participant*p=&m->gpu.handoff;
		void*prepared=NULL;
		int error=p->ops->prepare(p,&prepared);
		if(!error)error=p->ops->drain(p,prepared);
		check(error!=0&&!m->registered,"drain failure leaves engine unpublished until rollback");
		p->ops->rollback(p,prepared);
		if(stage==1U)check(m->registered&&!m->starts&&!m->aborts&&!m->bad,
			"ring-idle failure restores the still-running engine");
		if(stage==2U)check(m->registered&&m->aborts==1U&&m->starts==1U&&!m->bad,
			"partial GMU stop is recovered before engine publication");
		if(stage==3U)check(m->registered&&m->restores==1U&&m->starts==1U&&!m->bad,
			"partial alias retirement is restored before restarting");
		if(stage==4U)check(!m->registered&&!m->publishes&&!m->bad,
			"rollback does not register an engine that was originally absent");
		if(stage==5U)check(!m->registered&&!m->starts&&!m->publishes&&!m->bad,
			"failed alias recovery never republishes an unusable engine");
	}
	free(m);
}

static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[32];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*sizeof(*data));
}
static void binding_tests(void){
	fdt tree=malloc(8192U);
	int node,error;
	check(tree!=NULL,"allocate downstream binding fixture");
	if(!tree)return;
	#define F(call) do{if((error=(call))<0)goto fail;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,8192U));node=0;
	C("#address-cells",1U);C("#size-cells",1U);
	/* Resource groups from graphics-devicetree sun-v2-gpu.dtsi and sun-gpu.dtsi. */
	F(node=fdt_add_subnode(tree,0,"gmu@3d37000"));
	S("compatible","qcom,gen8-gmu");
	C("reg",0x3d37000U,0x68000U,0x3d40000U,0x10000U);
	S("reg-names","gmu\0gmu_ao_blk_dec0");
	C("interrupts",0U,304U,4U,0U,305U,4U);S("interrupt-names","hfi\0gmu");
	C("clocks",1U,4U,1U,6U,2U,13U,2U,34U,1U,0U,1U,20U);
	S("clock-names","gmu_clk\0cxo_clk\0axi_clk\0memnoc_clk\0ahb_clk\0hub_clk");
	C("power-domains",1U,0U,1U,2U,3U,0U);S("power-domain-names","cx\0gmu_cx\0gx");
	C("qcom,gmu-freq-table",500000000U,64U,650000000U,128U);
	C("qcom,gmu-perf-ddr-bw",1555U*1000000U/256U);
	C("iommus",5U,5U,0U);S("qcom,iommu-dma","disabled");
	C("qcom,qmp",6U);C("qcom,ipc-core",0x400000U,0x140000U);
	F(node=fdt_add_subnode(tree,0,"gpu@3d00000"));
	S("compatible","qcom,adreno-gpu-gen8-0-1\0qcom,kgsl-3d0");
	C("qcom,chipid",0x44050001U);
	C("reg",0x3d00000U,0x40000U,0x3d50000U,0x10000U,0x3d61000U,0x3000U,
		0x3d9e000U,0x2000U,0x10900000U,0x80000U,0x10048000U,0x8000U,0x10b05000U,0x1000U);
	S("reg-names","kgsl_3d0_reg_memory\0rscc\0cx_dbgc\0cx_misc\0qdss_gfx\0qdss_etr\0qdss_tmc");
	C("interrupts",0U,300U,4U,0U,80U,4U);S("interrupt-names","kgsl_3d0_irq\0cx_host_irq");
	C("clocks",2U,34U,1U,0U,6U,0U);S("clock-names","gcc_gpu_memnoc_gfx\0gpu_cc_ahb\0apb_pclk");
	S("interconnect-names","gpu_icc_path");C("qcom,bus-table-cnoc",0U,100U);
	C("qcom,bus-table-ddr",0U,781250U,2136718U,5285156U,6074218U,6671875U,
		8171875U,10687500U,12449218U,14398437U,16500000U,18597656U);
	F(node=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevel-bins"));
	S("compatible","qcom,gpu-pwrlevels-bins");C("#address-cells",1U);C("#size-cells",0U);
	F(node=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevels-0"));
	C("#address-cells",1U);C("#size-cells",0U);C("qcom,initial-pwrlevel",10U);
	F(node=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevel@0"));
	C("reg",0U);C("qcom,gpu-freq",900000000U);C("qcom,level",384U);
	C("qcom,bus-freq",11U);C("qcom,bus-min",11U);C("qcom,bus-max",11U);
	const char*paths[]={"/gpu@3d00000","/gmu@3d37000"};
	for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
		of_match*match=NULL;
		int offset=fdt_path_offset(tree,paths[i]);
		const driver*drv=driver_find_by_node(tree,offset,&match);
		check(drv&&match&&match->data,"select downstream admission policy from matching data");
		if(!drv||!match)continue;
		device*dev=device_create_by_driver(drv);
		check(dev!=NULL,"create real downstream GPU driver instance");
		if(!dev)continue;
		dev->of=(of_node){.fdt=&tree,.node=offset,.match=match};
		check(driver_call_probe(dev)==ENOTSUP&&dev->status==DEVICE_FAILED&&
			!dev->res&&!dev->remove_pending&&!dev->domains_deferred,
			"reject unsupported downstream binding before resource lookup or hardware access");
		check(driver_call_probe(dev)==ENOTSUP&&dev->status!=DEVICE_DEFERRED,
			"downstream rejection remains deterministic without invented mainline properties");
		device_mem_free_all(dev);free(dev->data);free(dev);
	}
	free(tree);
	#undef S
	#undef C
	#undef F
	return;
fail:
	check(false,"construct downstream resource fixture");
	free(tree);
}

static int adreno_platform_selftest(void){
	passed=failed=0;
	screen_tests();lifecycle_tests();binding_tests();
	log_info("Adreno platform self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_platform,"adreno-platform","Adreno screen and handoff transactions",adreno_platform_selftest,SELFTEST_DEFAULT);
