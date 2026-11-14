/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/soc/interconnect/qcom/icc-rpmh/icc-rpmh.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/interconnect/qcom/msm-bus.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>

typedef struct icc_fixture{
	fdt tree;
	device bus,rsc_dev,wrappers[2],devices[2];
	geni_wrapper wrappers_data[2];
	geni_se engines[2];
	device native_dev,native_se_dev;
	icc_provider native_provider;
	qcom_icc_node*native_nodes[5];
	geni_se native_engine;
	qcom_icc_legacy_provider legacy;
	rpmh_rsc rsc;
	unsigned calls,fail_after;
}icc_fixture;

static int fixture_set(icc_provider*provider,const icc_path*cookie,const icc_endpoint*source,const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing){
	qcom_icc_provider*qp=provider->data;
	icc_fixture*test=container_of(qp,icc_fixture,legacy.core);
	if((average||peak)&&test->fail_after&&++test->calls==test->fail_after){
		test->fail_after=0;
		return EIO;
	}
	return qcom_provider_set(provider,cookie,source,destination,average,peak,releasing);
}

static int fixture_tree(icc_fixture*test){
	static const struct{uint32_t id,width,ports,bcm;uint32_t links[4];}nodes[]={
		{26,32,2,0,{10000}},
		{1,16,1,0,{10000}},
		{84,4,1,1,{10000}},
		{86,4,1,1,{10000}},
		{88,4,1,4,{0}},
		{10000,16,1,0,{512,611,613,596}},
		{512,4,4,3,{0}},
		{611,4,1,2,{0}},
		{613,4,1,2,{0}},
		{63,32,1,0,{10000}},
		{596,4,1,2,{0}},
	};
	const char*labels[]={"mas-qxm-gpu","mas-acm-l3","mas-qhm-qup1","mas-qhm-qup2","unused",
		"fabric-link","slv-ebi","slv-qhs-qupv3-south","slv-qhs-qupv3-north","mas-qxm-venus0","slv-qhs-venus-cfg"};
	const char*roots[]={"bus","wrapper0","wrapper1","se0","se1","native","native-se"};
	const char*bcms[]={"QUP0","CN0","MC0","unused"};
	int node,bus;
	if(!(test->tree=zalloc(16384)))return ENOMEM;
	if(fdt_create_empty_tree(test->tree,16384))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(roots);i++)if(fdt_add_subnode(test->tree,0,roots[i])<0)return EINVAL;
	bus=of_path_offset(test->tree,"/bus");
	if(fdt_setprop_string(test->tree,bus,"compatible","qcom,msm-bus-device"))return EINVAL;
	node=fdt_add_subnode(test->tree,bus,"fabric");
	if(node<0||fdt_setprop_u32(test->tree,node,"phandle",0x100000)||fdt_setprop(test->tree,node,"qcom,fab-dev",NULL,0))return EINVAL;
	node=fdt_add_subnode(test->tree,bus,"rsc");
	if(node<0||fdt_setprop_u32(test->tree,node,"phandle",0x100001)||fdt_setprop_string(test->tree,node,"label","apps_rsc"))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(bcms);i++){
		node=fdt_add_subnode(test->tree,bus,bcms[i]);
		if(node<0||fdt_setprop_u32(test->tree,node,"phandle",0x100010+i)||
		fdt_setprop(test->tree,node,"qcom,bcm-dev",NULL,0)||
		fdt_setprop_string(test->tree,node,"qcom,bcm-name",bcms[i])||
		fdt_setprop_u32(test->tree,node,"qcom,rscs",0x100001))return EINVAL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(nodes);i++){
		char name[32];
		snprintf(name,sizeof(name),"node%u",nodes[i].id);
		node=fdt_add_subnode(test->tree,bus,name);
		if(node<0||fdt_setprop_u32(test->tree,node,"cell-id",nodes[i].id)||
		fdt_setprop_u32(test->tree,node,"phandle",nodes[i].id+0x100)||
		fdt_setprop_u32(test->tree,node,"qcom,bus-dev",0x100000)||
		fdt_setprop_u32(test->tree,node,"qcom,buswidth",nodes[i].width)||
		fdt_setprop_u32(test->tree,node,"qcom,agg-ports",nodes[i].ports)||
		fdt_setprop_string(test->tree,node,"label",labels[i]))return EINVAL;
		if(nodes[i].bcm&&fdt_setprop_u32(test->tree,node,"qcom,bcms",0x10000f+nodes[i].bcm))return EINVAL;
		fdt32_t links[4];
		unsigned count=0;
		while(count<ARRAY_SIZE(links)&&nodes[i].links[count]){
			links[count]=cpu_to_fdt32(nodes[i].links[count]+0x100);
			count++;
		}
		if(count&&fdt_setprop(test->tree,node,"qcom,connections",links,count*sizeof(*links)))return EINVAL;
	}
	for(unsigned i=0;i<2;i++){
		char name[32];
		snprintf(name,sizeof(name),"/wrapper%u",i);
		node=of_path_offset(test->tree,name);
		if(fdt_setprop_u32(test->tree,node,"qcom,bus-mas-id",i?84:86)||
		fdt_setprop_u32(test->tree,node,"qcom,bus-slv-id",512))return EINVAL;
	}
	node=of_path_offset(test->tree,"/native");
	if(fdt_setprop_u32(test->tree,node,"phandle",0x100100)||fdt_setprop_u32(test->tree,node,"#interconnect-cells",2))return EINVAL;
	fdt32_t native[18];
	const uint32_t endpoints[]={1,4,0,4,1,3};
	for(unsigned i=0;i<ARRAY_SIZE(endpoints);i++){
		native[i*3]=cpu_to_fdt32(0x100100);
		native[i*3+1]=cpu_to_fdt32(endpoints[i]);
		native[i*3+2]=cpu_to_fdt32(QCOM_ICC_TAG_ACTIVE_ONLY);
	}
	node=of_path_offset(test->tree,"/native-se");
	static const char names[]="qup-core\0qup-config\0qup-memory";
	if(fdt_setprop(test->tree,node,"interconnects",native,sizeof(native))||
		fdt_setprop(test->tree,node,"interconnect-names",names,sizeof(names)))return EINVAL;
	test->bus.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/bus")};
	test->bus.status=DEVICE_STARTED;
	test->bus.data=&test->legacy;
	test->bus.parent=&test->rsc_dev;
	strlcpy(test->bus.id,"icc-test",sizeof(test->bus.id));
	test->rsc_dev.of=(of_node){.fdt=&test->tree,.node=0};
	test->native_dev.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/native")};
	test->native_dev.status=DEVICE_STARTED;
	test->native_se_dev.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/native-se")};
	test->native_engine=(geni_se){.dev=&test->native_se_dev,.wrapper=&test->wrappers_data[0]};
	for(unsigned i=0;i<2;i++){
		char name[32];
		snprintf(name,sizeof(name),"/wrapper%u",i);
		test->wrappers[i].of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,name)};
		snprintf(name,sizeof(name),"/se%u",i);
		test->devices[i].of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,name)};
		test->wrappers_data[i].dev=&test->wrappers[i];
		test->engines[i].dev=&test->devices[i];
		test->engines[i].wrapper=&test->wrappers_data[i];
	}
	return 0;
}

static qcom_icc_node*fixture_node(icc_fixture*test,uint32_t id){
	for(size_t i=0;i<test->legacy.desc.num_downstream_ids;i++)
		if(test->legacy.ids[i].id==id)return test->legacy.nodes[test->legacy.ids[i].node];
	return NULL;
}

static int fixture_renumber(icc_fixture*test,uint32_t delta){
	int bus=of_path_offset(test->tree,"/bus");
	for(int node=fdt_first_subnode(test->tree,bus);node>=0;node=fdt_next_subnode(test->tree,node)){
		int length;
		const fdt32_t*id=fdt_getprop(test->tree,node,"cell-id",&length);
		if(id&&(length!=sizeof(*id)||fdt_setprop_u32(test->tree,node,"cell-id",fdt32_to_cpu(*id)+delta)))return EINVAL;
	}
	for(unsigned i=0;i<2;i++){
		char name[32];
		snprintf(name,sizeof(name),"/wrapper%u",i);
		int node=of_path_offset(test->tree,name);
		if(fdt_setprop_u32(test->tree,node,"qcom,bus-mas-id",(i?84:86)+delta)||
			fdt_setprop_u32(test->tree,node,"qcom,bus-slv-id",512+delta))return EINVAL;
	}
	return 0;
}

static int fixture_external(void){
	file*source=NULL;
	void*data=NULL;
	size_t size=0;
	int r=file_open(NULL,&source,"/tests/legacy-icc.dtb",FILE_READ);
	if(r==ENOENT)return 0;
	if(r)return r;
	r=file_read_all(source,&data,&size);
	file_unref(source);
	if(r)return r;
	fdt tree=data;
	qcom_icc_legacy_provider*provider=zalloc(sizeof(*provider));
	if(!provider){r=ENOMEM;goto done;}
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||fdt_totalsize(tree)>size){r=EINVAL;goto done;}
	int node=of_node_offset_by_compatible(tree,-1,"qcom,msm-bus-device");
	device dev={.of={.fdt=&tree,.node=node}};
	if(node<0){r=ENODEV;goto done;}
	uint64_t started=timer_read_milliseconds();
	r=qcom_icc_legacy_parse(&dev,provider,&qcom_sdm845_legacy);
	if(!r){
		log_debug("legacy ICC external DT: %zu nodes, %zu BCMs, %zu paths parsed",provider->desc.num_nodes,provider->desc.num_bcms,provider->desc.num_legacy_paths);
		log_debug("legacy ICC external parse time: %"FMT_U64" ms",timer_read_milliseconds()-started);
		for(size_t i=0;i<provider->desc.num_bcms;i++)log_debug("legacy ICC external BCM %s",provider->bcms[i]->name);
	}
done:
	if(provider)qcom_icc_legacy_free(provider);
	free(provider);
	mm_mem_free(data);
	return r;
}

static int fixture_bad_reference(icc_fixture*test){
	qcom_icc_legacy_provider provider={0};
	int node=of_path_offset(test->tree,"/bus/node84");
	if(fdt_setprop_u32(test->tree,node,"qcom,bcms",0xdeadbeef))return EINVAL;
	int r=qcom_icc_legacy_parse(&test->bus,&provider,&qcom_sdm845_legacy);
	qcom_icc_legacy_free(&provider);
	int restored=fdt_setprop_u32(test->tree,node,"qcom,bcms",0x100010);
	return r==EINVAL&&!restored?0:EIO;
}

static int qcom_icc_legacy_selftest(void){
	icc_fixture*test=zalloc(sizeof(*test));
	icc_fixture*other=zalloc(sizeof(*other));
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	if(!test||!other){free(test);free(other);return ENOMEM;}
	#define check(condition,message) do{if(condition)passed++;else{failed++;log_error("ICC self test: %s",message);}}while(0)
	#define require(condition,message) do{if(!(condition)){check(false,message);r=EIO;goto out;}passed++;}while(0)
	require(!fixture_external(),"parse the supplied downstream DT when the external fixture is present");
	require(!fixture_tree(test),"construct legacy fabric and wrapper descriptions");
	require(!qcom_icc_legacy_parse(&test->bus,&test->legacy,&qcom_sdm845_legacy),"parse the actual SDM845 legacy path mappings");
	check(qcom_icc_legacy_parse(&test->bus,&test->legacy,&qcom_sdm845_legacy)==EBUSY,
		"reject a repeated parse without discarding the owned graph");
	require(!fixture_tree(other)&&!fixture_renumber(other,1000)&&
		!qcom_icc_legacy_parse(&other->bus,&other->legacy,&qcom_sdm845_legacy),
		"resolve a second firmware provider with renumbered cell IDs");
	check(other->legacy.paths!=test->legacy.paths&&other->legacy.nodes[0]!=test->legacy.nodes[0]&&
		other->legacy.bcms[0]!=test->legacy.bcms[0]&&other->legacy.paths[0].master==1084&&
		other->legacy.paths[0].destination==1611&&other->legacy.paths[3].master==1086,
		"providers own distinct routes, nodes and BCMs using firmware IDs");
	check(!fixture_bad_reference(test),"reject an unmapped BCM phandle and unwind partial allocations");
	check(test->legacy.desc.num_nodes==10&&test->legacy.desc.num_bcms==3&&!fixture_node(test,88),
		"retain the selected routes and prune an unrelated master and BCM");
	qcom_icc_node*memory=fixture_node(test,512);
	check(memory&&memory->channels==4&&memory->buswidth==4,"take memory width and aggregation ports from the DT");
	qcom_icc_provider*qp=&test->legacy.core;
	qp->dev=&test->bus,qp->desc=&test->legacy.desc;
	qp->voter=qcom_icc_bcm_voter_get(&test->bus,NULL);
	require(qp->voter,"create a legacy voter without rewriting the DT");
	qp->voters[0]=qp->voter,qp->num_voters=1;
	qcom_icc_bcm*qup=NULL;
	for(size_t i=0;i<qp->desc->num_bcms;i++){
		qcom_icc_bcm*bcm=test->legacy.bcms[i];
		bcm->addr=0x100U+(unsigned)i*4U;
		bcm->vote_scale=1000;
		bcm->aux_data=(bcm_db){.unit=20000,.width=1,.vcd=(uint8_t)i};
		bcm->voter=qp->voter,bcm->initialized=true;
		if(!strcmp(bcm->name,"QUP0"))qup=bcm;
		for(size_t j=0;j<bcm->num_nodes;j++)bcm->nodes[j]->bcms[bcm->nodes[j]->num_bcms++]=bcm;
	}
	require(qup&&qup->num_nodes==2,"both wrappers share the QUP0 BCM");
	rpmh_rsc*rsc=&test->rsc;
	rsc->dev=&test->rsc_dev,rsc->drv=test->rsc_dev.of;
	rsc->registers=&rpmh_layout_v2,rsc->tcs_stride=rpmh_layout_v2.tcs_stride,rsc->total_tcs=3;
	rsc->tcs_size=3*PAGE_SIZE;
	require((rsc->tcs_base=zalloc(rsc->tcs_size)),"allocate a RAM TCS transport");
	for(unsigned i=0;i<3;i++)rsc->groups[i]=(rpmh_tcs_group){.type=(uint8_t)i,.offset=(uint8_t)i,.count=1,.commands_per_tcs=16};
	spinlock_init(&rsc->lock);
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,BIT(2));
	require(!rpmh_register_controller(rsc),"register the real RPMh transport on RAM registers");
	qp->provider=(icc_provider){.dev=&test->bus,.cells=1,.nodes=(void**)test->legacy.nodes,
		.num_nodes=qp->desc->num_nodes,.xlate=qcom_icc_xlate,.set=fixture_set,.data=qp};
	require(!icc_provider_register(&qp->provider),"register legacy IDs in the generic interconnect core");
	(void)mutex_lock_uninterruptible(&qcom_icc_lock);
	qp->next=qcom_providers,qcom_providers=qp,qp->registered=true;
	mutex_unlock(&qcom_icc_lock);
	qcom_icc_provider duplicate={.dev=&test->bus,.desc=&test->legacy.desc,.registered=true};
	(void)mutex_lock_uninterruptible(&qcom_icc_lock);
	duplicate.next=qcom_providers,qcom_providers=&duplicate;
	mutex_unlock(&qcom_icc_lock);
	check(!qcom_icc_get_legacy(&test->devices[0],84,512,"qup-core")&&errno==EEXIST,
		"reject an ambiguous firmware master and slave across providers");
	(void)mutex_lock_uninterruptible(&qcom_icc_lock);
	qcom_providers=duplicate.next;
	mutex_unlock(&qcom_icc_lock);
	check(!qcom_icc_get_legacy(&test->devices[0],85,512,"qup-core")&&errno==ENODEV,
		"reject an unknown legacy master instead of substituting another endpoint");
	for(size_t i=0;i<qp->desc->num_nodes;i++)test->legacy.nodes[i]->boot_hold=true;
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,0);
	icc_path*initial=qcom_icc_get_legacy(&test->devices[0],84,512,"qup-core");
	require(initial,"resolve the first firmware-held path");
	int initial_result=icc_set_bw(initial,1,1);
	icc_put(initial);
	bool holds=true;
	for(size_t i=0;i<qp->desc->num_nodes;i++)holds&=test->legacy.nodes[i]->boot_hold;
	check(initial_result==ETIMEDOUT&&holds,"restore firmware holds when the first active vote fails");
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,BIT(2));
	for(unsigned i=0;i<2;i++){
		require(!geni_se_icc_get(&test->engines[i]),"resolve wrapper IDs through the provider's named path table");
		require(!geni_se_icc_set_bw(&test->engines[i],2,1,76800),"select the downstream I2C memory request");
		require(!geni_se_icc_enable(&test->engines[i]),"commit all three paths through the real BCM voter and RPMh transport");
	}
	check(memory->sum_avg[0]==2&&memory->max_peak[0]==76800,"sum two clients' averages and retain their maximum peak");
	check(!qcom_bcm_calculate(qup)&&qup->vote_y[0]==960&&qcom_bcm_command_data(qup,0,true)==0x600043c0U,
		"encode the 19.2 MHz QUP vote with valid and VCD commit bits");
	bool found=false;
	for(unsigned slot=0;slot<3;slot++){
		size_t offset=2*rsc->tcs_stride+slot*rpmh_layout_v2.command_stride;
		if(mmio_read32(rsc->tcs_base+offset+rpmh_layout_v2.command_address)==qup->addr)
			found=mmio_read32(rsc->tcs_base+offset+rpmh_layout_v2.command_data)==0x600043c0U;
	}
	check(found,"write the calculated QUP command into the TCS command slot");
	check(!geni_se_icc_set_rate(&test->engines[0],50000000)&&memory->max_peak[0]==200000,
		"raise a legacy memory vote before a serial engine's source clock increases");
	require(!geni_se_icc_set_rate(&test->engines[0],19200000),"restore the initial source clock request");
	check(!geni_se_icc_enable(&test->engines[0])&&!geni_se_icc_disable(&test->engines[0])&&memory->sum_avg[0]==2,
		"nested resource users retain the original votes");
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,0);
	check(geni_se_icc_set_bw(&test->engines[0],2,2,100000)==ETIMEDOUT&&memory->sum_avg[0]==2&&memory->max_peak[0]==76800,
		"a failed TCS completion propagates and restores the software request");
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,BIT(2));
	require(!geni_se_icc_disable(&test->engines[0]),"release one wrapper's votes");
	check(memory->sum_avg[0]==1&&memory->max_peak[0]==76800,"one wrapper's release preserves the other wrapper");
	test->calls=0,test->fail_after=2;
	check(geni_se_icc_enable(&test->engines[0])==EIO&&!test->engines[0].icc_refs&&memory->sum_avg[0]==1,
		"a failed config vote rolls back earlier core votes without disturbing another client");
	require(!geni_se_icc_enable(&test->engines[0]),"retry after a rolled-back enable failure");
	require(!geni_se_icc_disable(&test->engines[0])&&!geni_se_icc_disable(&test->engines[1]),"drop the final resource votes");
	check(!memory->sum_avg[0]&&!memory->max_peak[0],"retire the last memory request");
	check(!qcom_bcm_calculate(qup)&&qcom_bcm_command_data(qup,0,true)==BIT(30),"clear VALID after the last QUP user");
	const uint32_t native_ids[]={1,86,84,512,613};
	for(unsigned i=0;i<ARRAY_SIZE(native_ids);i++)test->native_nodes[i]=fixture_node(test,native_ids[i]);
	test->native_provider=(icc_provider){.dev=&test->native_dev,.cells=2,.nodes=(void**)test->native_nodes,
		.num_nodes=ARRAY_SIZE(test->native_nodes),.xlate=icc_provider_onecell_xlate,.set=fixture_set,.data=qp};
	require(!icc_provider_register(&test->native_provider),"register the native two-cell interconnect binding");
	require(!geni_se_icc_get(&test->native_engine)&&!test->native_engine.icc_legacy,
		"native interconnect properties take the native binding path");
	require(!geni_se_icc_set_bw(&test->native_engine,2,400,400)&&!geni_se_icc_enable(&test->native_engine),
		"vote a native 400 kHz I2C memory request");
	check(memory->sum_avg[0]==400&&memory->max_peak[0]==400&&!memory->sum_avg[2],
		"retain native bandwidth units and active-only tags");
	check(!geni_se_icc_disable(&test->native_engine),"release native paths through the same resource lifecycle");
	icc_path*gpu=qcom_icc_get_legacy(&test->devices[0],26,512,"gpu-memory");
	require(gpu,"resolve the GPU memory route from the downstream graph");
	int gpu_result=icc_set_bw(gpu,400,800);
	check(!gpu_result&&memory->sum_avg[0]==400U&&memory->max_peak[0]==800U,
		"commit a GPU memory vote through the shared BCM voter");
	uint32_t average=0,peak=0;
	check(!icc_get_bw(gpu,&average,&peak)&&average==400U&&peak==800U,
		"report the acknowledged GPU path vote");
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,0);
	check(icc_set_bw(gpu,401,801)==ETIMEDOUT&&!icc_get_bw(gpu,&average,&peak)&&
		average==400U&&peak==800U,"failed votes preserve the last acknowledged bandwidth");
	mmio_write32(rsc->tcs_base+rpmh_layout_v2.irq_status,BIT(2));
	icc_put(gpu);
	check(!memory->sum_avg[0]&&!memory->max_peak[0],"retire the final GPU memory vote");
	icc_path*video=qcom_icc_get_legacy(&test->devices[0],63,512,"video-mem");
	icc_path*video_cfg=qcom_icc_get_legacy(&test->devices[0],1,596,"cpu-cfg");
	check(video&&video_cfg,"resolve the qcom,msm-vidc venus-ddr and cnoc bus ids");
	if(video)icc_put(video);
	if(video_cfg)icc_put(video_cfg);
	r=failed?EIO:0;
out:
	if(test->rsc.tcs_base)mmio_write32(test->rsc.tcs_base+rpmh_layout_v2.irq_status,BIT(2));
	geni_se_resources_put(&test->native_engine);
	if(test->native_provider.registered)(void)icc_provider_unregister(&test->native_provider);
	for(unsigned i=0;i<2;i++)geni_se_resources_put(&test->engines[i]);
	if(test->legacy.core.registered){
		int cleanup=qcom_icc_legacy_remove(&test->bus);
		check(!cleanup,"unregister only after path users and requests retire");
		if(cleanup)return cleanup;
	}else{
		if(test->legacy.core.provider.registered)(void)icc_provider_unregister(&test->legacy.core.provider);
		qcom_icc_bcm_voter_put(test->legacy.core.voter);
	}
	check(other->legacy.paths&&other->legacy.paths[0].master==1084&&
		fixture_node(other,1512)&&!other->legacy.bcms[0]->initialized,
		"removing one provider preserves the other provider's state");
	qcom_icc_legacy_free(&test->legacy);
	check(!qcom_icc_legacy_parse(&test->bus,&test->legacy,&qcom_sdm845_legacy)&&
		test->legacy.paths[0].master==84&&!test->legacy.nodes[0]->num_bcms,
		"reparse a removed provider into a fresh graph");
	if(test->rsc.registered)(void)rpmh_unregister_controller(&test->rsc);
	qcom_icc_legacy_free(&test->legacy);
	free(test->rsc.tcs_base);
	free(test->tree);
	free(test);
	qcom_icc_legacy_free(&other->legacy);
	free(other->tree);
	free(other);
	log_info("=== Qualcomm legacy ICC self test: %u passed, %u failed ===",passed,failed);
	#undef require
	#undef check
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_icc_legacy,"qcom-icc-legacy","Qualcomm legacy interconnect self test",qcom_icc_legacy_selftest,SELFTEST_DEFAULT);
