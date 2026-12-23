/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/gpu/adreno/platform.h"
#include"../../drivers/gpu/adreno/screen.h"
#include"../../drivers/gpu/adreno/gfx2d.h"
#include"../../drivers/gpu/adreno/paint.h"
#include"../../drivers/soc/qcom/smem/qcom-smem.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/of-tree.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/firmware.h>
#include<kernel/storage/block-registry.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
extern const uint8_t _binary_adreno_sm8850_dtb_start[];

static unsigned passed,failed,flushes;
static int early_missing_partition=-1;
static area flushed;
static void early_missing_partition_test(void){
	const firmware*fw=NULL;
	if(cmdline_lookup("driver_selftest")<0)return;
	early_missing_partition=qcom_request_firmware_partitions(&fw,"selftest-no-such-image.mbn",NULL);
	if(fw)release_firmware(fw);
}
REGISTER_TASK_INIT(early_missing_partition_test);
static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}
static void missing_partition_test(void){
	const char*names[]={"vendor","vendor_a","vendor_b"};
	const firmware*fw=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		gendisk*disk=blk_disk_get_by_partlabel(names[i]);
		if(disk){blk_disk_put(disk);return;}
	}
	int error=qcom_request_firmware_partitions(&fw,"selftest-no-such-image.mbn",NULL);
	check(early_missing_partition==EPROBE_DEFER,"absent firmware storage defers before enumeration completes");
	check(error==ENOENT&&!fw,"absent vendor partition is terminal after enumeration completes");
	if(fw)release_firmware(fw);
}
static int test_remoteproc_request(remoteproc*rproc,const firmware**fw,const char*name){
	static const firmware image={0};
	unsigned mode=*(unsigned*)rproc->private;
	*fw=NULL;
	if(mode==1)return ENOENT;
	if(strstr(name,".mbn"))return EPROBE_DEFER;
	if(mode==2){*fw=&image;return 0;}
	return ENOENT;
}
static int test_remoteproc_load(remoteproc*rproc,const firmware*fw){
	(void)rproc;(void)fw;return 0;
}
static int test_remoteproc_operation(remoteproc*rproc){
	(void)rproc;return 0;
}
static void remoteproc_firmware_state_test(void){
	static const remoteproc_ops ops={.request_firmware=test_remoteproc_request,
		.load=test_remoteproc_load,.start=test_remoteproc_operation,.stop=test_remoteproc_operation};
	device dev={0};
	remoteproc rproc;
	const firmware*fw=NULL;
	unsigned mode=0;
	strlcpy(dev.id,"firmware-defer-test",sizeof(dev.id));
	int error=remoteproc_init(&rproc,&dev,"firmware-defer-test",&ops,
		"qcom/selftest-never-present.mbn",&mode,false);
	if(error){check(false,"initialize remoteproc firmware state fixture");return;}
	error=remoteproc_register(&rproc);
	if(error){check(false,"register remoteproc firmware state fixture");return;}
	check(remoteproc_boot(&rproc)==EPROBE_DEFER&&rproc.registered&&
		remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&rproc.last_error==EPROBE_DEFER,
		"deferred firmware retains the registered offline remote processor");
	mode=2;
	check(!remoteproc_request_firmware(&rproc,&fw,rproc.firmware_name,NULL)&&fw,
		"deferred MBN lookup still checks the available MDT fallback");
	mode=1;
	check(remoteproc_boot(&rproc)==ENOENT&&rproc.registered&&
		remoteproc_get_state(&rproc)==REMOTEPROC_FAILED&&rproc.last_error==ENOENT,
		"terminal missing firmware retains an explicitly failed remote processor");
	check(!remoteproc_unregister(&rproc),"unregister remoteproc firmware state fixture");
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

static void smem_tests(void){
	uint8_t data[64]={0};
	smem_partition partition={.base=data,.size=sizeof(data),.cacheline=8U};
	smem_partition_header*header=(smem_partition_header*)data;
	smem_private_entry*entry=(smem_private_entry*)(data+sizeof(*header));
	smem_write_le32(header->offset_free_uncached,sizeof(*header)+sizeof(*entry)+8U);
	smem_write_le32(header->offset_free_cached,sizeof(data));
	smem_write_le16(entry->canary,SMEM_PRIVATE_CANARY);
	smem_write_le16(entry->item,SMEM_SOCINFO_ITEM);
	smem_write_le32(entry->size,8U);
	smem_write_le16(entry->padding_data,3U);
	smem_write_le16(entry->padding_header,0U);
	smem_write_le32(entry->reserved,0U);
	size_t size=0;
	check(smem_private_find(&partition,SMEM_SOCINFO_ITEM,NULL,&size)==0&&size==5U,
		"private SMEM item size excludes its bounded padding");
	smem_write_le16(entry->padding_data,9U);
	check(smem_private_find(&partition,SMEM_SOCINFO_ITEM,NULL,&size)==EINVAL,
		"private SMEM rejects padding larger than the declared item");
	smem_write_le16(entry->padding_data,0U);
	smem_write_le32(entry->size,64U);
	check(smem_private_find(&partition,SMEM_SOCINFO_ITEM,NULL,&size)==EINVAL&&
		!smem_range_valid(sizeof(data),sizeof(data)-8U,16U),
		"SMEM rejects items extending beyond their partition or mapped region");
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
	if(m->fail==8U){gpu->exec.state=ADRENO_EXEC_FAULT;gpu->exec.irq_error=EIO;return EIO;}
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
static int unregister_gpu(adreno_platform*gpu){
	((lifecycle_model*)gpu)->registered=false;
	return ((lifecycle_model*)gpu)->fail==4U?EIO:0;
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
	for(unsigned stage=1U;stage<=8U;stage++){
		memzero(m,sizeof(*m));
		m->gpu.dev=&dev;m->gpu.lifecycle=&lifecycle;
		m->gpu.exec.state=ADRENO_EXEC_RUNNING;m->gpu.exec.power_on=true;
		m->registered=stage!=4U&&stage!=7U;m->restore_fail=stage==5U;
		m->fail=stage==4U?1U:stage==5U?3U:stage==6U||stage==7U?4U:stage;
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
		if(stage==6U)check(m->registered&&!m->starts&&!m->retired&&!m->bad,
			"failed imported-map retirement blocks resource handoff before stop and alias release");
		if(stage==7U)check(!m->registered&&!m->starts&&!m->retired&&!m->bad,
			"an already unpublished engine still blocks handoff on pending import retirement");
		if(stage==8U)check(!m->registered&&!m->starts&&!m->publishes&&m->aborts==1U&&
			m->gpu.exec.state==ADRENO_EXEC_STOPPED&&m->gpu.exec.irq_error==EIO&&!m->bad,
			"handoff rollback leaves a hardware fault stopped until explicit recovery");
	}
	free(m);
}

/*
 * The GPU zap at a started GPU's handoff stop: the zap AuxOS loaded and the
 * one a previous OS may have left are each shut down once (PAS 13); with
 * neither there is no SCM call; a refusal only warns, the handoff goes on.
 */
static unsigned zap_calls;
static int zap_error;
static int fake_pas_shutdown(uint32_t pas_id){
	zap_calls+=pas_id==13U;
	return zap_error;
}
static void zap_handoff_tests(void){
	static device dev,gmu;
	static adreno_gmu_host host;
	static const struct{bool loaded,inherited;int error;unsigned calls;const char*what;}cases[]={
		{true,false,0,1U,"the zap AuxOS loaded is shut down at the handoff"},
		{false,true,0,1U,"a zap the previous OS left is shut down at the handoff"},
		{false,false,0,0U,"without a zap of either kind no SCM call is made"},
		{false,true,EINVAL,1U,"a refused zap shutdown warns and the handoff stop still succeeds"},
	};
	lifecycle_model*m=zalloc(sizeof(*m));
	check(m!=NULL,"allocate the zap handoff fixture");
	if(!m)return;
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		memzero(m,sizeof(*m));
		dev.dma_stopped=gmu.dma_stopped=false;
		host.dev=&gmu;
		m->gpu.dev=&dev;m->gpu.gmu=&host;m->gpu.lifecycle=&lifecycle;
		m->gpu.exec.state=ADRENO_EXEC_RUNNING;m->gpu.exec.power_on=true;m->registered=true;
		m->gpu.exec.zap_on=cases[i].loaded;m->gpu.zap_inherited=cases[i].inherited;
		m->gpu.pas_shutdown=fake_pas_shutdown;
		zap_calls=0,zap_error=cases[i].error;
		adreno_handoff_setup(&m->gpu);
		device_handoff_participant*p=&m->gpu.handoff;
		void*prepared=NULL;
		int error=p->ops->prepare(p,&prepared);
		if(!error)error=p->ops->drain(p,prepared);
		device_handoff_results_clear();
		if(!error)error=p->ops->stop(p,prepared);
		check(!error&&zap_calls==cases[i].calls&&!m->gpu.zap_inherited&&dev.dma_stopped&&gmu.dma_stopped,cases[i].what);
		device_handoff_result result[DEVICE_HANDOFF_RESULT_MAX];
		size_t count=device_handoff_results(result,ARRAY_SIZE(result));
		check(count==1&&!strcmp(result[0].name,"gpu-zap")&&result[0].attempted==(cases[i].calls!=0)&&
			result[0].rc==cases[i].error,"the handoff stop reports the zap outcome in the handoff results");
	}
	device_handoff_results_clear();
	free(m);
}

/* The probe names what holds the zap: an image of our own, one a previous OS left, or none. */
static void zap_describe_tests(void){
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	char kind[96];
	check(gpu!=NULL,"allocate a zap classification fixture");
	if(!gpu)return;
	gpu->zap_name="gen80000_zap.mbn";
	adreno_zap_describe(gpu,NULL,kind,sizeof(kind));
	check(!strcmp(kind,"own (gen80000_zap.mbn)"),"a zap image of our own is classified own");
	gpu->zap_name=NULL,gpu->zap_inherited=true;
	adreno_zap_describe(gpu,NULL,kind,sizeof(kind));
	check(!strcmp(kind,"inherited (zap-shader memory-region, no zap image)"),"a zap region without an image is classified inherited");
	gpu->zap_inherited=false;
	adreno_zap_describe(gpu,"no zap-shader node",kind,sizeof(kind));
	check(!strcmp(kind,"none (no zap-shader node)"),"no zap-shader node is classified none with its reason");
	free(gpu);
}

static void zap_resource_inherited_test(void){
	uint8_t*storage=malloc(4096U);
	fdt tree=storage;
	device dev={0};
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	const adreno_info*info=adreno_info_lookup(0x06030001U);
	adreno_info no_zap_info;
	int node=-1;
	check(storage&&gpu&&!fdt_create_empty_tree(tree,4096U)&&
		(node=fdt_add_subnode(tree,0,"gpu"))>=0&&
		fdt_add_subnode(tree,node,"zap-shader")>=0&&info,
		"build a zap-shader fixture without a firmware-name");
	if(!storage||!gpu||!info||node<0){free(gpu);free(storage);return;}
	no_zap_info=*info;
	no_zap_info.firmware[ADRENO_FW_ZAP]=NULL;
	dev.of=(of_node){.fdt=&tree,.node=node};
	gpu->dev=&dev,gpu->config.info=&no_zap_info;
	check(!adreno_zap_resources(gpu)&&gpu->zap_inherited&&!gpu->zap_name,
		"classify a zap-shader without an image as inherited");
	free(gpu);free(storage);
}

static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[32];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*sizeof(*data));
}
static uint64_t resource_clock_rate(clk_hw*hw,uint64_t parent){
	(void)hw;(void)parent;return 19200000U;
}
static const clk_ops resource_clock_ops={.recalc_rate=resource_clock_rate};
static void gen8_clock_tests(fdt*tree,device*dev,device*gmu,adreno_platform*gpu,device_mem*regions){
	static const char names[]="ahb_clk\0gmu_clk\0cxo_clk\0memnoc_clk\0hub_clk\0axi_clk";
	const uint32_t clocks[]={1U,0U,1U,0U,1U,0U,1U,0U,1U,0U,1U,0U};
	clk_hw hw={.name="adreno-gen8-test-clock",.ops=&resource_clock_ops},*slot=&hw;
	device provider_dev={.id="adreno-gen8-test-clock",.status=DEVICE_STARTED};
	clk_provider provider={.dev=&provider_dev,.of_fdt=*tree,.of_node_valid=true,
		.clocks=&slot,.num_clocks=1U,.clock_cells=1U};
	adreno_gmu_host host={.dev=gmu};
	const uint32_t chips[]={0x44050a01U,0x44050001U};
	int node=fdt_path_offset(*tree,"/gmu");
	int error=clk_hw_register(&hw);
	check(!error,"register the Gen8 GMU fixture clock");
	if(error)return;
	for(unsigned i=0;i<ARRAY_SIZE(chips);i++){
		unsigned count=5U+i;
		error=cells(*tree,node,"clocks",clocks,count*2U);
		if(!error)error=fdt_setprop(*tree,node,"clock-names",names,sizeof(names)-(i?0:sizeof("axi_clk")));
		check(!error,"describe the downstream Gen8 GMU clock list");
		if(error)break;
		provider.of_node=fdt_path_offset(*tree,"/clock-provider");
		error=clk_provider_register(&provider);
		check(!error,"register the Gen8 GMU fixture provider");
		if(error)break;
		gmu->of=(of_node){.fdt=tree,.node=node};
		memzero(gpu,sizeof(*gpu));
		gpu->dev=dev,gpu->gmu=&host,gpu->config.info=adreno_info_lookup(chips[i]);
		gpu->binding=(adreno_dt_binding){.downstream=true,
			.gpu_regs={regions[0].real,regions[0].length},
			.gmu_regs={regions[1].real,regions[1].length},
			.rscc={regions[2].real,regions[2].length}};
		error=gpu->config.info->backend->platform->resources(gpu);
		bool acquired=gpu->clock_count==count;
		for(unsigned j=0;j<count;j++)acquired=acquired&&gpu->clocks[j]&&gpu->clocks[j]->hw==&hw;
		check(error&&acquired,i?"A830 acquires its six downstream GMU clocks":
			"A840 acquires the five downstream GMU clocks without requesting axi_clk");
		check(!adreno_resources_put(gpu),"release Gen8 GMU fixture clocks after probe stops");
		check(!clk_provider_unregister(&provider),"unregister the Gen8 GMU fixture provider");
	}
	check(!clk_hw_unregister(&hw),"unregister the Gen8 GMU fixture clock");
}
static void resource_defer_tests(void){
	fdt tree=malloc(4096U);
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	uint32_t registers[5]={0},value=0;
	device_mem regions[5]={0};
	device dev={.res=regions},gmu={.res=regions,.probe_running=true};
	adreno_gmu_host host={.dev=&gmu};
	int node,error;
	check(tree&&gpu,"allocate resource supplier fixture");
	if(!tree||!gpu)goto out;
	#define F(call) do{if((error=(call))<0)goto fail;}while(0)
	F(fdt_create_empty_tree(tree,4096U));
	F(node=fdt_add_subnode(tree,0,"clock-provider"));
	F(fdt_setprop_u32(tree,node,"phandle",1U));
	F(fdt_setprop_u32(tree,node,"#clock-cells",1U));
	of_node provider={.fdt=&tree,.node=node};
	F(node=fdt_add_subnode(tree,0,"gmu"));
	const uint32_t clocks[]={1U,0U,1U,1U};
	F(cells(tree,node,"clocks",clocks,ARRAY_SIZE(clocks)));
	F(fdt_setprop(tree,node,"clock-names","gmu_clk\0ahb_clk",16U));
	gmu.of=(of_node){.fdt=&tree,.node=node};
	provider.node=fdt_path_offset(tree,"/clock-provider");
	strlcpy(dev.id,"adreno-probe-test",sizeof(dev.id));
	strlcpy(gmu.id,"adreno-gmu-probe-test",sizeof(gmu.id));
	spinlock_init(&dev.lock);spinlock_init(&gmu.lock);
	for(unsigned i=0;i<ARRAY_SIZE(regions);i++){
		regions[i]=(device_mem){.base=(uintptr_t)&registers[i],
			.real=0x1000000U+i*0x100000U,.length=sizeof(registers[i]),
			.next=i+1U<ARRAY_SIZE(regions)?&regions[i+1U]:NULL};
	}
	const uint32_t chips[]={0x06030001U,0x06030002U,0x06090000U,0x44050001U};
	for(unsigned i=0;i<ARRAY_SIZE(chips);i++){
		memzero(gpu,sizeof(*gpu));
		gpu->dev=&dev,gpu->gmu=&host,gpu->config.info=adreno_info_lookup(chips[i]);
		adreno_dt_binding*b=&gpu->binding;
		b->downstream=true,b->legacy=i<2U;
		b->gpu_regs=(adreno_dt_region){regions[0].real,regions[0].length};
		b->gmu_regs=(adreno_dt_region){regions[1].real,regions[1].length};
		b->rscc=(adreno_dt_region){regions[2].real,regions[2].length};
		b->pdc=(adreno_dt_region){regions[3].real,regions[3].length};
		b->pdc_seq=(adreno_dt_region){regions[4].real,regions[4].length};
		gmu.defer_node=(of_node){0};gmu.defer_reason=NULL;
		error=gpu->config.info->backend->platform->resources(gpu);
		check(error==EPROBE_DEFER&&of_node_equal(&gmu.defer_node,&provider)&&
			gmu.defer_reason&&!strcmp(gmu.defer_reason,"clocks")&&!gpu->allocation_count,
			"A630, A690 and A830 defer on their clock supplier before allocating DMA");
		check(!adreno_resources_put(gpu),"release partial resources after supplier defer");
	}
	gen8_clock_tests(&tree,&dev,&gmu,gpu,regions);
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)value|=registers[i];
	check(!value,"supplier defer does not touch GPU or GMU registers");
	goto out;
fail:
	check(false,"construct resource supplier fixture");
out:
	free(gpu);free(tree);
	#undef F
}
extern const void*qcom_cmd_db_test_snapshot(size_t*size);
extern bool qcom_cmd_db_test_restore(const void*owned,const void*database,size_t size);

/* One ARC ceiling per rail and one BCM unit per vote. */
static const struct{
	uint8_t header[144];
	struct{char id[8];uint8_t priority[8],address[4],length[2],offset[2];}entries[7];
	uint8_t aux[10];
} resource_db={
	.header={1,0,0,0,0xdb,0x30,0x03,0x0c,3,0,0,0,7*24,0,7,0,1,0},
	.entries={
		{.id="gfx.lvl",.address={1,0,3},.length={2}},
		{.id="cx.lvl",.address={2,0,3},.length={2}},
		{.id="mx.lvl",.address={3,0,3},.length={2}},
		{.id="SH0",.address={1,0,5},.length={8},.offset={2}},
		{.id="MC0",.address={2,0,5},.length={8},.offset={2}},
		{.id="ACV",.address={3,0,5},.length={8},.offset={2}},
		{.id="CN0",.address={4,0,5}},
	},
	.aux={0xff,0xff,1,0,0,0,1,0,0,0},
};
static void resource_contract_tests(void){
	fdt tree=(fdt)_binary_adreno_sm8850_dtb_start;
	device dev={.of={.fdt=&tree,.node=fdt_path_offset(tree,"/gpu@3d00000")}};
	device gmu={.of={.fdt=&tree,.node=fdt_path_offset(tree,"/gmu@3d37000")}};
	adreno_gmu_host host={.dev=&gmu};
	adreno_platform*gpu=zalloc(sizeof(*gpu));
	const adreno_info*a630=adreno_info_lookup(0x06030001U);
	const adreno_info*a840=adreno_info_lookup(0x44050a01U);
	check(gpu&&a630&&a840,"allocate production Adreno resource fixture");
	if(!gpu||!a630||!a840)goto out;
	gpu->dev=&dev,gpu->gmu=&host,gpu->binding.info=a630;
	adreno_platform_configure(gpu);
	check(gpu->config.info==a630&&gpu->config.hwcg,"probe configuration enables catalog HWCG on A630");
	gpu->binding.info=a840;
	adreno_platform_configure(gpu);
	check(gpu->config.info==a840&&!gpu->config.hwcg,"probe configuration leaves HWCG off on A840");
	if(qcom_cmd_db_test_snapshot(NULL))goto out;
	const driver*db=driver_find_by_id("qcom-cmd-db");
	device_mem mem={.base=(uintptr_t)&resource_db,.length=sizeof(resource_db)};
	device*model=db?device_create_by_driver(db):NULL;
	check(model!=NULL,"create the Adreno Command DB fixture");
	if(!model)goto out;
	model->res=&mem;
	int error=driver_call_probe(model);
	check(!error,"install the Adreno Command DB fixture");
	if(!error){
		error=adreno_gen8_levels(gpu,221U,0U);
		check(!error&&gpu->config.gx_count==18U&&!gpu->config.gx[0].khz&&
			gpu->config.gx[0].dependency==UINT32_MAX&&gpu->config.gx[1].khz==160000U&&
			gpu->config.gx[17].khz==1050000U&&gpu->boot_gmu_khz==475000U,
			"Gen8 resources preserve seventeen GX levels plus the off entry");
		check(!error&&gpu->config.bw_table==gpu->bw_table&&gpu->bw_table[1]==7U&&
			gpu->boot_bw==0x13ddf1fU&&gpu->bw_table[32U+6U*8U+2U],
			"Gen8 resources deduplicate the SM8850 bandwidth votes");
		adreno_dt_level distinct[16];
		for(unsigned i=0;i<ARRAY_SIZE(distinct);i++)distinct[i]=(adreno_dt_level){.bandwidth=i+1U};
		check(adreno_bus_table(gpu,distinct,ARRAY_SIZE(distinct))==E2BIG,
			"Gen8 bus table rejects votes that would exceed the HFI row capacity");
		adreno_exec_config*cfg=&gpu->config;
		cfg->gx_count=18U,cfg->cx_count=3U;
		cfg->hfi=(adreno_mem){.cpu=gpu,.iova=0x61000000U,.size=ADRENO_HFI_BUFFER_BYTES};
		cfg->pwrup=(adreno_mem){.cpu=gpu,.size=8192U};
		cfg->sqe=cfg->aqe=(adreno_mem){.cpu=gpu,.size=4096U};
		cfg->log=(adreno_mem){.cpu=gpu,.iova=0x61010000U,.size=4096U};
		cfg->icache=(adreno_mem){.cpu=gpu,.iova=0x4000U,.size=0xffc000U};
		cfg->dummy=(adreno_mem){.cpu=gpu,.iova=0x60000000U,.size=16384U};
		cfg->debug=(adreno_mem){.cpu=gpu,.iova=0x60400000U,.size=7U*4096U};
		cfg->bw_table=gpu->bw_table,cfg->bw_words=ARRAY_SIZE(gpu->bw_table);
		check(!a840->backend->validate(cfg),"Gen8 validation accepts seventeen GX levels plus the off entry");
		check(qcom_cmd_db_test_restore(&resource_db,NULL,0),"release the Adreno Command DB fixture");
	}
	free(model);
out:
	free(gpu);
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
	F(node=fdt_add_subnode(tree,node,"fallback"));
	C("qcom,sku-codes",0U);C("#address-cells",1U);C("#size-cells",0U);
	F(node=fdt_add_subnode(tree,node,"level@0"));
	C("reg",0U);C("qcom,gpu-freq",600000000U);C("qcom,level",128U);C("qcom,bus-freq",5U);
	F(node=fdt_path_offset(tree,"/gpu@3d00000/qcom,gpu-pwrlevel-bins"));
	F(node=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevels-0"));
	C("qcom,speed-bin",190U);C("qcom,sku-codes",2U);
	C("#address-cells",1U);C("#size-cells",0U);C("qcom,initial-pwrlevel",10U);
	F(node=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevel@0"));
	C("reg",0U);C("qcom,gpu-freq",900000000U);C("qcom,level",384U);
	C("qcom,bus-freq",11U);C("qcom,bus-min",11U);C("qcom,bus-max",11U);
	F(node=fdt_add_subnode(tree,0,"smmu@3da0000"));
	S("compatible","qcom,adreno-smmu");C("reg",0x3da0000U,0x40000U);
	C("#iommu-cells",2U);C("phandle",5U);
	F(node=fdt_add_subnode(tree,0,"iommu-wrapper"));
	S("compatible","qcom,kgsl-smmu-v2");
	F(node=fdt_add_subnode(tree,node,"gfx3d_secure"));
	S("compatible","qcom,smmu-kgsl-cb");C("iommus",5U,2U,0U);
	F(node=fdt_path_offset(tree,"/iommu-wrapper"));
	F(node=fdt_add_subnode(tree,node,"gfx3d_lpac"));
	S("compatible","qcom,smmu-kgsl-cb");C("iommus",5U,1U,0U);
	F(node=fdt_path_offset(tree,"/iommu-wrapper"));
	F(node=fdt_add_subnode(tree,node,"gfx3d_user"));
	S("compatible","qcom,smmu-kgsl-cb");C("iommus",5U,0U,0U);
	const char*paths[]={"/gpu@3d00000","/gmu@3d37000"};
	for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
		of_match*match=NULL;
		int offset=fdt_path_offset(tree,paths[i]);
		const driver*drv=driver_find_by_node(tree,offset,&match);
		check(drv&&match&&!strcmp(drv->id,i?"adreno-gmu":"adreno"),"match downstream GPU and GMU bindings");
		device dev={.of={.fdt=&tree,.node=offset},.driver=drv,.status=DEVICE_STOPPED};
		spinlock_init(&dev.lock);
		int r=drv&&drv->probe_check?drv->probe_check(&dev):ENODEV;
		check(!r||(!i&&(r==EPROBE_DEFER||r==ENOENT||r==ENXIO)),
			"supported downstream bindings require firmware but no command-line switch");
		check((r!=ENOENT&&r!=ENXIO)||dev.status==DEVICE_FAILED,
			"missing downstream GPU firmware leaves a terminal failed device");
	}
	of_node gpu={.fdt=&tree,.node=fdt_path_offset(tree,paths[0])};
	adreno_dt_binding binding;
	check(!adreno_dt_parse(&gpu,&binding)&&binding.downstream&&
		binding.rscc.address==0x3d50000U&&binding.rscc.size==0x10000U&&
		binding.gmu_regs.address==0x3d37000U,"resolve downstream GMU and separately named RSCC regions");
	adreno_dt_level table[3];
	unsigned count=0;
	check(!adreno_dt_levels(&gpu,true,190U,2U,table,ARRAY_SIZE(table),&count)&&
		count==1U&&table[0].khz==900000U&&table[0].bandwidth==18597656U,
		"downstream levels require both matching speed bin and SKU");
	check(!adreno_dt_levels(&gpu,true,190U,3U,table,ARRAY_SIZE(table),&count)&&table[0].khz==600000U,
		"SKU mismatch selects the declared wildcard bin");
	check(!adreno_dt_levels(&gpu,true,221U,2U,table,ARRAY_SIZE(table),&count)&&table[0].khz==600000U,
		"speed-bin mismatch cannot be overridden by a matching SKU");
	check(!adreno_dt_levels(&binding.gmu,false,0,0,table,ARRAY_SIZE(table),&count)&&
		count==2U&&table[0].khz==500000U&&table[1].level==128U,"decode paired GMU frequency and voltage levels");
	device consumer={.of=gpu};
	of_node sources[2];
	bool streams=!adreno_dt_iommu_sources(&consumer,sources,ARRAY_SIZE(sources),&count)&&count==2U;
	for(unsigned i=0;i<2&&streams;i++){
		of_phandle_args args;
		streams=!of_parse_phandle_with_args(&sources[i],"iommus","#iommu-cells",0,&args)&&
			args.args_count==2&&args.args[0]==i;
	}
	check(streams,"GPU IOMMU aliases include user and LPAC streams but exclude the secure context");
	check(!adreno_dt_gmu_check(&binding.gmu),"downstream GMU validates its supported GPU owner before DMA setup");
	F(node=fdt_path_offset(tree,"/gpu@3d00000"));C("qcom,chipid",0x12345678U);
	gpu.node=fdt_path_offset(tree,"/gpu@3d00000");
	check(adreno_dt_parse(&gpu,&binding)==ENODEV,"reject a different GPU chip before preparing hardware resources");
	const uint32_t unsupported[]={0x06050000U,0x07040001U,0x12345678U};
	for(unsigned j=0;j<ARRAY_SIZE(unsupported);j++){
		F(node=fdt_path_offset(tree,paths[0]));C("qcom,chipid",unsupported[j]);
		for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
			int offset=fdt_path_offset(tree,paths[i]);
			const driver*drv=driver_find_by_node(tree,offset,NULL);
			device dev={.of={.fdt=&tree,.node=offset},.driver=drv,.status=DEVICE_STOPPED};
			spinlock_init(&dev.lock);
			check(drv&&drv->probe_check&&drv->probe_check(&dev)==ENODEV&&dev.status==DEVICE_FAILED,
				"unsupported GPU and GMU fail before hardware resources are prepared");
		}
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

static void mainline_binding_tests(void){
	fdt tree=malloc(16384U);
	int node,error;
	check(tree!=NULL,"allocate mainline binding fixture");
	if(!tree)return;
	#define F(call) do{if((error=(call))<0)goto fail;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,16384U));node=0;
	C("#address-cells",2U);C("#size-cells",2U);
	F(node=fdt_add_subnode(tree,0,"opp-table"));C("phandle",8U);
	F(node=fdt_add_subnode(tree,node,"opp-500000000"));
	C("opp-hz",0U,500000000U);C("opp-level",64U);C("opp-peak-kBps",6000000U);
	F(node=fdt_add_subnode(tree,0,"gmu@3d37000"));
	S("compatible","qcom,adreno-gmu-830.1\0qcom,adreno-gmu");C("phandle",7U);
	C("reg",0U,0x3d37000U,0U,0x68000U);S("reg-names","gmu");
	C("operating-points-v2",8U);C("iommus",5U,5U,0U);
	F(node=fdt_add_subnode(tree,0,"gpu@3d00000"));
	S("compatible","qcom,adreno-44050001\0qcom,adreno");C("qcom,gmu",7U);
	C("reg",0U,0x3d00000U,0U,0x40000U);S("reg-names","kgsl_3d0_reg_memory");
	C("operating-points-v2",8U);C("iommus",5U,0U,0U,5U,1U,0U);
	of_node gpu={.fdt=&tree,.node=fdt_path_offset(tree,"/gpu@3d00000")};
	const char*gpu_specific[]={"qcom,adreno-630.1","qcom,adreno-630.2",
		"qcom,adreno-690.0","qcom,adreno-44050001","qcom,adreno-gpu-gen8-0-1",
		"qcom,adreno-44050a01","qcom,adreno-gpu-gen8-2-1"};
	const char*gpu_bare_nodes[]={"gpu-bare-6301","gpu-bare-6302","gpu-bare-690",
		"gpu-bare-830","gpu-bare-gen8-0-1","gpu-bare-840","gpu-bare-gen8-2-1"};
	const char*gmu_specific[]={"qcom,adreno-gmu-690.0","qcom,adreno-gmu-830.1",
		"qcom,adreno-gmu-840.1"};
	const char*gmu_bare_nodes[]={"gmu-bare-690","gmu-bare-830","gmu-bare-840"};
	for(unsigned i=0;i<ARRAY_SIZE(gpu_specific);i++){
		const driver*matched;
		F(node=fdt_add_subnode(tree,0,gpu_bare_nodes[i]));
		F(fdt_setprop_string(tree,node,"compatible",gpu_specific[i]));
		matched=driver_find_by_node(tree,node,NULL);
		check(matched&&!strcmp(matched->id,"adreno"),
			"platform matches every bare chip-specific GPU compatible");
		F(fdt_del_node(tree,node));
	}
	for(unsigned i=0;i<ARRAY_SIZE(gmu_specific);i++){
		const driver*matched;
		F(node=fdt_add_subnode(tree,0,gmu_bare_nodes[i]));
		F(fdt_setprop_string(tree,node,"compatible",gmu_specific[i]));
		matched=driver_find_by_node(tree,node,NULL);
		check(matched&&!strcmp(matched->id,"adreno-gmu"),
			"platform matches every bare chip-specific GMU compatible");
		F(fdt_del_node(tree,node));
	}
	F(node=fdt_path_offset(tree,"/gmu@3d37000"));
	S("compatible","qcom,adreno-gmu-830.1\0qcom,adreno-gmu");
	F(node=fdt_path_offset(tree,"/gpu@3d00000"));
	S("compatible","qcom,adreno-44050001\0qcom,adreno");
	gpu.node=fdt_path_offset(tree,"/gpu@3d00000");
	adreno_dt_binding binding;
	check(!adreno_dt_parse(&gpu,&binding)&&!binding.downstream&&binding.rscc.address==0x3d50000U&&
		binding.rscc.size==0x1000U,"mainline DT retains its GMU-contained RSCC window with 64-bit reg cells");
	adreno_dt_level table[2];
	unsigned count;
	check(!adreno_dt_levels(&gpu,true,0,0,table,ARRAY_SIZE(table),&count)&&count==1U&&
		table[0].khz==500000U&&table[0].level==64U&&table[0].bandwidth==6000000U,
		"mainline OPP decoding retains frequency, regulator level and peak bandwidth");
	device consumer={.of=gpu};
	of_node sources[2];
	check(!adreno_dt_iommu_sources(&consumer,sources,ARRAY_SIZE(sources),&count)&&
		count==1U&&sources[0].node==gpu.node,"mainline direct iommus stay on the GPU node");
	check(!adreno_dt_gmu_check(&binding.gmu),"mainline GMU validates its GPU phandle owner");
	const char*paths[]={"/gpu@3d00000","/gmu@3d37000"};
	for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
		int offset=fdt_path_offset(tree,paths[i]);
		const driver*drv=driver_find_by_node(tree,offset,NULL);
		device dev={.of={.fdt=&tree,.node=offset},.driver=drv,.status=DEVICE_STOPPED};
		spinlock_init(&dev.lock);
		int r=drv&&drv->probe_check?drv->probe_check(&dev):ENODEV;
		check(!r||(!i&&(r==EPROBE_DEFER||r==ENOENT||r==ENXIO)),
			"supported mainline bindings require firmware but no command-line switch");
		check((r!=ENOENT&&r!=ENXIO)||dev.status==DEVICE_FAILED,
			"missing mainline GPU firmware leaves a terminal failed device");
	}
	F(node=fdt_path_offset(tree,paths[0]));S("compatible","qcom,adreno-740.1\0qcom,adreno");
	for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
		int offset=fdt_path_offset(tree,paths[i]);
		const driver*drv=driver_find_by_node(tree,offset,NULL);
		device dev={.of={.fdt=&tree,.node=offset},.driver=drv,.status=DEVICE_STOPPED};
		spinlock_init(&dev.lock);
		check(drv&&drv->probe_check&&drv->probe_check(&dev)==ENODEV&&dev.status==DEVICE_FAILED,
			"unsupported mainline GPU and GMU fail without accessing hardware");
	}
	free(tree);
	#undef S
	#undef C
	#undef F
	return;
fail:
	check(false,"construct mainline resource fixture");
	free(tree);
}

static bool cache_has(const cache_range*ranges,size_t count,const void*addr,size_t len){
	for(size_t i=0;i<count;i++)if(ranges[i].addr==addr&&ranges[i].len==len)return true;
	return false;
}

static void cache_alias_tests(gfx_bo*dst){
	gfx_bo*root=NULL,*alias=NULL;
	file*memory=NULL;
	adreno_gfx_cache_plan plan;
	int error=shmem_file_create("cache-alias",256,FILE_READ|FILE_WRITE,&memory);
	if(!error){
		shmem_allow_sealing(memory);
		error=shmem_add_seals(memory,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	}
	if(!error){
		ipcbus_kshm shm={.file=memory,.size=256,.writable=true};
		error=gfx_bo_import(&shm,16,4,64,FORMAT_ARGB8888,&root);
	}
	if(!error){
		ipcbus_kshm shm={.file=root->memfd,.offset=64,.size=192};
		error=gfx_bo_import(&shm,16,3,64,root->format,&alias);
	}
	check(!error,"create distinct CPU views of partially overlapping backing ranges");
	if(error)goto out;
	gfx2d_op ops[]={
		{.src=alias,.dst=dst,.cmd={.op=GFX2D_COPY,.from={0,0,4,1},.to={0,0,4,1}}},
		{.dst=root,.cmd={.op=GFX2D_FILL,.to={2,1,4,1}}},
		{.dst=root,.cmd={.op=GFX2D_FILL,.to={3,1,2,1}}},
	};
	gfx2d_binding bindings[]={{.op=&ops[0]},{.op=&ops[1]},{.op=&ops[2]}};
	error=adreno_gfx_cache_plan_build(bindings,ARRAY_SIZE(bindings),&plan);
	check(!error&&plan.reads==2&&
		cache_has(plan.read,plan.reads,(uint8_t*)root->cpu+64,16)&&
		cache_has(plan.read,plan.reads,alias->cpu,16),
		"aliased source ranges are cleaned through both referenced CPU views");
	check(!error&&plan.writes==3&&
		cache_has(plan.write,plan.writes,(uint8_t*)root->cpu+72,16)&&
		cache_has(plan.write,plan.writes,(uint8_t*)alias->cpu+8,16)&&
		cache_has(plan.write,plan.writes,dst->cpu,16),
		"partial aliases invalidate precisely the written union through each view");
	check(!error&&plan.cleans==3&&
		cache_has(plan.clean,plan.cleans,(uint8_t*)root->cpu+64,24)&&
		cache_has(plan.clean,plan.cleans,alias->cpu,24)&&
		cache_has(plan.clean,plan.cleans,dst->cpu,16),
		"read and write alias intersections share one pre-submit clean union");
	adreno_gfx_cache_plan_free(&plan);
out:
	gfx_bo_put(alias);gfx_bo_put(root);
	if(memory)file_unref(memory);
}

static void cache_tests(void){
	uint8_t bytes[512];
	gfx_bo src={.cpu=bytes+1,.width=8,.height=4,.stride=32,.size=128,
		.format=FORMAT_ARGB8888,.writable=true},dst=src;
	dst.cpu=bytes+257;
	gfx2d_op ops[]={
		{.src=&src,.dst=&dst,.cmd={.op=GFX2D_COPY,.from={1,1,2,2},.to={0,0,2,2}}},
		{.dst=&src,.cmd={.op=GFX2D_FILL,.to={2,1,2,1}}},
		{.dst=&dst,.cmd={.op=GFX2D_FILL,.to={0,0,2,2}}},
		{.dst=&dst,.cmd={.op=GFX2D_FILL,.to={6,3,1,1}}},
	};
	gfx2d_binding bindings[ARRAY_SIZE(ops)];
	for(size_t i=0;i<ARRAY_SIZE(ops);i++)bindings[i]=(gfx2d_binding){.op=&ops[i]};
	adreno_gfx_cache_plan plan;
	int error=adreno_gfx_cache_plan_build(bindings,ARRAY_SIZE(bindings),&plan);
	check(!error&&plan.reads==1&&cache_has(plan.read,plan.reads,bytes+37,40),
		"a BO read before being written retains its full source rectangle span");
	check(!error&&plan.writes==3&&cache_has(plan.write,plan.writes,bytes+41,8)&&
		cache_has(plan.write,plan.writes,bytes+257,40)&&
		cache_has(plan.write,plan.writes,bytes+377,4),
		"repeated destinations merge while disjoint writes retain their gaps");
	check(!error&&plan.cleans==3&&cache_has(plan.clean,plan.cleans,bytes+37,40)&&
		cache_has(plan.clean,plan.cleans,bytes+257,40)&&
		cache_has(plan.clean,plan.cleans,bytes+377,4),
		"pre-submit clean covers both roles once and preserves partial-line destinations");
	adreno_gfx_cache_plan_free(&plan);
	src.writable=false;
	error=adreno_gfx_cache_plan_build(bindings,1,&plan);
	check(!error&&plan.reads==1&&plan.writes==1&&plan.cleans==2&&
		cache_has(plan.write,plan.writes,dst.cpu,40),
		"a readonly source receives a clean but no completion invalidation");
	adreno_gfx_cache_plan_free(&plan);
	ops[0].cmd.op=GFX2D_BLEND;
	error=adreno_gfx_cache_plan_build(bindings,1,&plan);
	check(!error&&plan.reads==2&&plan.writes==1&&
		cache_has(plan.read,plan.reads,dst.cpu,40)&&cache_has(plan.write,plan.writes,dst.cpu,40),
		"blending retains both destination cache roles");
	adreno_gfx_cache_plan_free(&plan);
	dst.format=FORMAT_BGRA8888;
	ops[0]=(gfx2d_op){.dst=&dst,.cmd={.op=GFX2D_ROUND_RECT,.to={1,0,2,1}}};
	error=adreno_gfx_cache_plan_build(bindings,1,&plan);
	check(!error&&plan.reads==1&&plan.writes==1&&plan.cleans==1&&
		cache_has(plan.read,plan.reads,bytes+261,8)&&cache_has(plan.write,plan.writes,bytes+261,8),
		"paint commands retain destination read-modify-write ranges");
	adreno_gfx_cache_plan_free(&plan);
	check(!adreno_gfx_cache_plan_build(NULL,0,&plan)&&!plan.reads&&!plan.writes&&!plan.cleans,
		"empty batches emit no cache ranges");
	adreno_gfx_cache_plan_free(&plan);
	check(adreno_gfx_cache_plan_build(NULL,1,&plan)==EINVAL&&
		adreno_gfx_cache_plan_build(bindings,GFX2D_MAX_OPS+1U,&plan)==EINVAL&&
		adreno_gfx_cache_plan_build(bindings,1,NULL)==EINVAL,"reject invalid batch arguments");
	ops[0].cmd.to.w=0;
	check(adreno_gfx_cache_plan_build(bindings,1,&plan)==EINVAL&&!plan.read&&!plan.write&&!plan.clean,
		"invalid commands leave no partial cache plan");
	ops[0].cmd.to.w=2;
	dst.cpu=(void*)(UINTPTR_MAX-63U);
	check(adreno_gfx_cache_plan_build(bindings,1,&plan)==EOVERFLOW&&!plan.read&&!plan.write&&!plan.clean,
		"CPU view overflow is rejected before cache maintenance");
	dst.cpu=bytes+257;dst.format=FORMAT_ARGB8888;
	cache_alias_tests(&dst);
}

static void paint_format_tests(void)
{
	uint8_t source[4] = { 0 }, destination[4] = { 0 };
	gfx_bo src = {
		.width = 1, .height = 1, .stride = 4, .size = sizeof(source),
		.format = FORMAT_RGB565, .cpu = source,
	};
	gfx_bo dst = {
		.width = 1, .height = 1, .stride = 4,
		.size = sizeof(destination), .format = FORMAT_RGBA8888,
		.cpu = destination, .writable = true,
	};
	gfx2d_op op = {
		.cmd = {
			.op = GFX2D_BLEND,
			.from = { 0, 0, 1, 1 },
			.to = { 0, 0, 1, 1 },
			.alpha = 255,
		},
		.src = &src,
		.dst = &dst,
	};

	check(adreno_paint_check(&op) == ENOTSUP,
		"reject RGB565 blend sources without an unpack shader");
	src.format = FORMAT_BGR565;
	check(adreno_paint_check(&op) == ENOTSUP,
		"reject BGR565 blend sources without an unpack shader");
	op.cmd.op = GFX2D_CONVERT;
	src.format = FORMAT_RGB565;
	check(!adreno_paint_check(&op),
		"allow RGB565 conversion through its unpack shader");
	src.format = FORMAT_BGR565;
	check(!adreno_paint_check(&op),
		"allow BGR565 conversion through its unpack shader");
	}

static int missing_firmware_probe(device*dev){
	adreno_platform*gpu=dev->data;
	gpu->dev=dev;
	return adreno_firmware_get(gpu,0U,dev->id);
}
static const driver missing_firmware_driver={
	.id="adreno-firmware-test",.name="Adreno missing firmware test",
	.type=DRIVER_GENERIC,.data_size=sizeof(adreno_platform),.probe=missing_firmware_probe,
};
static void firmware_tests(void){
	static const char missing_gmu[]="adreno-selftest-absent-gmu.bin";
	static const char missing_sqe[]="adreno-selftest-absent-sqe.fw";
	static adreno_platform gpu;
	static device dev;
	dev=(device){.probe_running=true};
	gpu=(adreno_platform){.dev=&dev};
	int error=adreno_firmware_get(&gpu,0U,missing_gmu);
	check(firmware_missing(error)&&
		!gpu.fw[0]&&dev.defer_reason==missing_gmu,
		"fail the missing GMU firmware after storage settles");
	error=adreno_firmware_get(&gpu,1U,missing_sqe);
	check(firmware_missing(error)&&
		!gpu.fw[1]&&dev.defer_reason==missing_sqe,
		"fail the missing SQE firmware after storage settles");
	const char*names[]={missing_gmu,missing_sqe,"adreno-selftest-absent-zap.mdt"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		device*consumer=device_create_by_driver(&missing_firmware_driver);
		if(!consumer){check(false,"allocate missing-firmware consumer");continue;}
		strlcpy(consumer->id,names[i],sizeof(consumer->id));
		error=device_register(drv_system,consumer);
		check(!error,"register missing-firmware consumer");
		if(!error){
			error=driver_call_probe(consumer);
			check(firmware_missing(error)&&consumer->status==DEVICE_FAILED&&
				consumer->probe_errno==error,
				"retain an explicit firmware-missing probe failure");
			check(consumer->defer_reason&&!strcmp(consumer->defer_reason,names[i]),
				"retain the missing filename in the failed device reason");
			if(device_unregister(consumer)){
				check(false,"unregister missing-firmware consumer");continue;
			}
		}
		free(consumer->data);free(consumer);
	}
}

/* A probe whose cleanup powered the GPU off marks GPU and GMU DMA-stopped; nothing else does. */
static void failed_probe_tests(void){
	static device dev,gmu;
	dev.dma_stopped=gmu.dma_stopped=false;
	adreno_failed_probe_stopped(&dev,&gmu,ETIMEDOUT,true);
	check(dev.dma_stopped&&gmu.dma_stopped,"a failed start that powered off stops GPU and GMU DMA");
	dev.dma_stopped=gmu.dma_stopped=false;
	adreno_failed_probe_stopped(&dev,&gmu,EPROBE_DEFER,true);
	check(!dev.dma_stopped&&!gmu.dma_stopped,"a deferred probe keeps DMA usable for its retry");
	adreno_failed_probe_stopped(&dev,&gmu,ETIMEDOUT,false);
	check(!dev.dma_stopped&&!gmu.dma_stopped,"a probe that never started the GPU proves nothing stopped");
}
/*
 * A started GPU at handoff: drained and powered off, its handoff stop marks
 * GPU and GMU DMA-stopped (the SMMU stop then unmaps their streams); a GPU
 * that could not be drained refuses the stop and keeps both live.
 */
static void handoff_stop_tests(void){
	static device dev,gmu;
	static adreno_gmu_host host;
	lifecycle_model*m=zalloc(sizeof(*m));
	check(m!=NULL,"allocate the started-GPU handoff fixture");
	if(!m)return;
	for(unsigned fail=0;fail<2U;fail++){
		memzero(m,sizeof(*m));
		dev.dma_stopped=gmu.dma_stopped=false;
		host.dev=&gmu;
		m->gpu.dev=&dev;m->gpu.gmu=&host;m->gpu.lifecycle=&lifecycle;
		m->gpu.exec.state=ADRENO_EXEC_RUNNING;m->gpu.exec.power_on=true;m->registered=true;
		m->fail=fail;
		adreno_handoff_setup(&m->gpu);
		device_handoff_participant*p=&m->gpu.handoff;
		void*prepared=NULL;
		int error=p->ops->prepare(p,&prepared);
		if(!error)error=p->ops->drain(p,prepared);
		int stopped=p->ops->stop(p,prepared);
		if(!fail)check(!error&&!stopped&&dev.dma_stopped&&gmu.dma_stopped,
			"a started GPU drained at handoff stops GPU and GMU DMA");
		else{
			check(error&&stopped==EBUSY&&!dev.dma_stopped&&!gmu.dma_stopped,
				"a GPU that cannot be drained refuses the stop and keeps its DMA live");
			p->ops->rollback(p,prepared);
		}
	}
	free(m);
}
static int adreno_platform_selftest(void){
	passed=failed=0;
	firmware_tests();
	adreno_level rates[]={{.khz=600000U},{.dependency=UINT32_MAX},
		{.khz=500000U},{.khz=0U},{.khz=200000U}};
	uint32_t khz=123U;
	check(!adreno_gmu_boot_rate(rates,ARRAY_SIZE(rates),&khz)&&khz==200000U,
		"select the minimum nonzero GMU rate from unsorted OPPs and placeholders");
	rates[0].khz=0,rates[2].khz=0,rates[4].khz=0;
	check(adreno_gmu_boot_rate(rates,ARRAY_SIZE(rates),&khz)==ENOENT&&khz==200000U,
		"reject an all-placeholder GMU table without publishing a rate");
	check(adreno_gmu_boot_rate(rates,0,&khz)==ENOENT&&
		adreno_gmu_boot_rate(NULL,1,&khz)==EINVAL&&
		adreno_gmu_boot_rate(rates,1,NULL)==EINVAL,"reject missing GMU OPPs and outputs");
	uint8_t socinfo[184]={16};
	uint32_t code;
	socinfo[176]=3,socinfo[180]=2;
	check(!qcom_socinfo_parse_code(socinfo,sizeof(socinfo),&code)&&code==3,
		"commercial SKU reads the v16 feature field and excludes Pcode");
	socinfo[176]=0xf1;
	check(!qcom_socinfo_parse_code(socinfo,sizeof(socinfo),&code)&&code==0x200f1U,
		"internal SKU combines the v16 feature and Pcode fields");
	socinfo[176]=0,socinfo[177]=1;
	check(!qcom_socinfo_parse_code(socinfo,sizeof(socinfo),&code)&&code==0x20100U,
		"the final internal feature code retains its Pcode");
	check(qcom_socinfo_parse_code(socinfo,180,&code)==EOVERFLOW,"truncated internal SKU cannot select a power bin");
	socinfo[180]=0,socinfo[181]=0,socinfo[182]=1;
	check(qcom_socinfo_parse_code(socinfo,sizeof(socinfo),&code)==ERANGE,
		"internal Pcodes wider than the combined ABI field are rejected");
	missing_partition_test();
	remoteproc_firmware_state_test();
	zap_handoff_tests();
	zap_describe_tests();
	zap_resource_inherited_test();
	smem_tests();screen_tests();lifecycle_tests();resource_defer_tests();
	resource_contract_tests();binding_tests();mainline_binding_tests();cache_tests();
	paint_format_tests();
	failed_probe_tests();
	handoff_stop_tests();
	log_info("Adreno platform self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_platform,"adreno-platform","Adreno screen and handoff transactions",adreno_platform_selftest,SELFTEST_DEFAULT);
