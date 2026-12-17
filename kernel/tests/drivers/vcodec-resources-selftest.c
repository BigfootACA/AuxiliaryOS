// SPDX-License-Identifier: GPL-2.0-only
/*
 * Resource names and OPP tables resolved against device tree fixtures: the
 * SDM845 MTP vendor qcom,msm-vidc node, the SM8750 vendor
 * qcom,sm8750-vidc-v2 node, then the upstream bindings.
 */
#define TAG "vcodec-res-test"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"

extern const unsigned char _binary_vcodec_binding_dtb_start[];

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static unsigned passed,failed;
static uint64_t fixture[2048];

static void*fresh(void){
	if(fdt_open_into(_binary_vcodec_binding_dtb_start,fixture,sizeof(fixture)))return NULL;
	return fixture;
}

static int node_by(void*tree,const char*compatible){
	return fdt_node_offset_by_compatible(tree,-1,compatible);
}

static bool same(const char*a,const char*b){
	return a&&b&&!strcmp(a,b);
}

static void downstream_tests(void){
	static const char*const clocks[]={"core_clk","iface_clk","bus_clk","core0_clk","core0_bus_clk","core1_clk","core1_bus_clk"};
	static const uint64_t allowed[]={100000000,200000000,330000000,404000000,444000000,533000000};
	vcodec_res_names names;
	vcodec_opp_table opps;
	const char*missing=NULL;
	void*tree=fresh();
	int node=tree?node_by(tree,"qcom,msm-vidc"):-1;
	bool ok;
	CHECK(node>=0,"open the SDM845 vendor qcom,msm-vidc fixture");
	if(node<0)return;
	CHECK(!vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)&&names.downstream&&!missing,
		"the vendor node resolves every SDM845 table resource through the downstream map");
	ok=names.nclocks==ARRAY_SIZE(clocks);
	for(unsigned i=0;ok&&i<names.nclocks;i++)ok=same(names.clock[i],clocks[i]);
	CHECK(ok,"table clocks map to the vendor clock-names in table order");
	CHECK(names.ndomains==3&&same(names.domain[0],"venus")&&same(names.domain[1],"venus-core0")&&
		same(names.domain[2],"venus-core1"),"power domains map to the venus GDSC supplies");
	CHECK(!names.nopp&&!names.nresets&&!names.ncontroller_resets,"the vendor binding has no OPP domain and no reset");
	CHECK(names.nicc==2&&same(names.icc[0].name,"video-mem")&&names.icc[0].master==0x3f&&names.icc[0].slave==0x200&&
		same(names.icc[1].name,"cpu-cfg")&&names.icc[1].master==0x01&&names.icc[1].slave==0x254,
		"interconnects map to the venus-ddr and cnoc msm-bus master and slave ids");
	ok=!vcodec_opp_parse(tree,node,&vcodec_soc_sdm845,&names,&opps)&&opps.count==ARRAY_SIZE(allowed)&&!opps.levels;
	for(unsigned i=0;ok&&i<opps.count;i++)ok=opps.opp[i].hz==allowed[i];
	CHECK(ok,"qcom,allowed-clock-rates give the rates, without rail levels");
	CHECK(!fdt_delprop(tree,node,"qcom,allowed-clock-rates")&&!vcodec_opp_parse(tree,node,&vcodec_soc_sdm845,&names,&opps)&&
		opps.count==6&&opps.opp[0].hz==100000000&&opps.opp[5].hz==533000000,
		"without allowed rates the SoC fallback table applies");
	CHECK(!fdt_delprop(tree,node,"venus-core1-supply")&&
		vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)==ENOENT&&same(missing,"vcodec1"),
		"a missing codec supply names the table's domain");
	tree=fresh();
	node=node_by(tree,"qcom,msm-vidc");
	CHECK(!fdt_setprop_string(tree,fdt_subnode_offset(tree,node,"venus_bus_ddr"),"label","venus-ddr-x")&&
		vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)==ENOENT&&same(missing,"video-mem"),
		"a missing msm-bus child names the interconnect path");
	tree=fresh();
	node=node_by(tree,"qcom,msm-vidc");
	CHECK(vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)==ENOENT&&same(missing,"iface1"),
		"a table clock the downstream map does not know is missing, not guessed");
	CHECK(!fdt_setprop(tree,node,"clock-names","core_clk\0iface_clk",sizeof("core_clk\0iface_clk"))&&
		vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)==ENOENT&&same(missing,"bus"),
		"a missing vendor clock names the table's clock");
}

/* iommus SID of a context bank node: the first cell after the phandle. */
static uint32_t sid_of(void*tree,int node){
	int length;
	const fdt32_t*iommus=fdt_getprop(tree,node,"iommus",&length);
	return iommus&&length>=(int)(2*sizeof(*iommus))?fdt32_to_cpu(iommus[1]):UINT32_MAX;
}

static void sm8750_vendor_tests(void){
	static const char*const clocks[]={
		"gcc_video_axi0_clk","video_cc_mvs0c_clk","video_cc_mvs0_clk",
		"gcc_video_axi1_clk","video_cc_mvs0c_freerun_clk","video_cc_mvs0_freerun_clk",
	};
	static const char*const resets[]={
		"video_axi0_reset","video_axi1_reset","video_mvs0c_freerun_reset","video_mvs0_freerun_reset",
	};
	vcodec_res_names names;
	vcodec_opp_table opps;
	const char*missing=NULL;
	void*tree=fresh();
	fdt handle=tree;
	device dev;
	of_node nodes[4];
	unsigned count=0;
	int node=tree?node_by(tree,"qcom,sm8750-vidc-v2"):-1;
	bool ok;
	CHECK(node>=0,"open the SM8750 vendor qcom,sm8750-vidc-v2 fixture");
	if(node<0)return;
	CHECK(!vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)&&names.downstream&&
		!names.supplies&&!names.msm_bus&&!missing,"the vendor node resolves every SM8750 table resource");
	ok=names.nclocks==ARRAY_SIZE(clocks);
	for(unsigned i=0;ok&&i<names.nclocks;i++)ok=same(names.clock[i],clocks[i]);
	CHECK(ok,"table clocks map to the vendor gcc_video_axi and video_cc_mvs0 clock-names");
	CHECK(names.ndomains==2&&same(names.domain[0],"iris-ctl")&&same(names.domain[1],"vcodec")&&!names.nopp,
		"venus and vcodec0 map to the iris-ctl and vcodec power domains, without mxc or mmcx");
	ok=names.nresets==ARRAY_SIZE(resets)&&!names.ncontroller_resets;
	for(unsigned i=0;ok&&i<names.nresets;i++)ok=same(names.reset[i],resets[i]);
	CHECK(ok,"bus0, bus1, core and vcodec0_core map to the vendor reset-names");
	CHECK(names.nicc==2&&same(names.icc[0].name,"cpu-cfg")&&same(names.icc[0].tree,"venus-cnoc")&&
		same(names.icc[1].name,"video-mem")&&same(names.icc[1].tree,"venus-ddr")&&!names.icc[1].master,
		"the table paths map to venus-cnoc and venus-ddr by interconnect-names");
	CHECK(fdt_stringlist_count(tree,node,"interconnect-names")==3&&
		fdt_stringlist_search(tree,node,"interconnect-names","venus-llcc")==2,
		"the vendor node lists a third, venus-llcc path the table has no role for");
	CHECK(!vcodec_opp_parse(tree,node,&vcodec_soc_sm8750,&names,&opps)&&opps.count==7&&!opps.levels&&
		opps.opp[0].hz==240000000&&opps.opp[6].hz==630000000,
		"without OPP domains the SM8750 fallback rates apply, carrying no level");
	memzero(&dev,sizeof(dev));
	dev.of=(of_node){.fdt=&handle,.node=node};
	CHECK(!vcodec_iommu_sources(&dev,nodes,ARRAY_SIZE(nodes),&count)&&count==2&&
		nodes[0].node==fdt_subnode_offset(tree,node,"non_secure_cb")&&sid_of(tree,nodes[0].node)==0x1940&&
		nodes[1].node==fdt_subnode_offset(tree,node,"non_secure_pixel_cb")&&sid_of(tree,nodes[1].node)==0x1947,
		"vendor DMA goes through the cb-ns SID 0x1940 and cb-ns-pxl SID 0x1947 banks, not the secure ones");
	CHECK(vcodec_iommu_sources(&dev,nodes,1,&count)==E2BIG,"two context banks do not fit one source slot");
	CHECK(!fdt_setprop_string(tree,fdt_subnode_offset(tree,node,"non_secure_pixel_cb"),"status","disabled")&&
		!vcodec_iommu_sources(&dev,nodes,ARRAY_SIZE(nodes),&count)&&count==1&&sid_of(tree,nodes[0].node)==0x1940,
		"a disabled context bank is left out");
	CHECK(!fdt_setprop(tree,node,"power-domain-names","iris-ctl",sizeof("iris-ctl"))&&
		vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)==ENOENT&&same(missing,"vcodec0"),
		"a missing vendor power domain names the table's domain");
	tree=fresh();
	node=node_by(tree,"qcom,sm8750-vidc-v2");
	CHECK(!fdt_setprop(tree,node,"reset-names","video_axi1_reset\0video_axi0_reset",
			sizeof("video_axi1_reset\0video_axi0_reset"))&&
		vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)==ENOENT&&same(missing,"core"),
		"a missing vendor reset names the table's reset");
	tree=fresh();
	node=node_by(tree,"qcom,sm8750-vidc-v2");
	CHECK(vcodec_resources_names(tree,node,&vcodec_soc_sm8550,&names,&missing)==ENOENT&&same(missing,"bus"),
		"a table reset the vendor map does not know is missing, not guessed");
}

static void iommu_tests(void){
	void*tree=fresh();
	fdt handle=tree;
	device dev;
	of_node nodes[2];
	unsigned count=0;
	int node=tree?node_by(tree,"qcom,msm-vidc"):-1;
	memzero(&dev,sizeof(dev));
	dev.of=(of_node){.fdt=&handle,.node=node};
	CHECK(node>=0&&!vcodec_iommu_sources(&dev,nodes,ARRAY_SIZE(nodes),&count)&&count==1&&
		nodes[0].node==fdt_subnode_offset(tree,node,"non_secure_cb"),
		"vendor DMA goes through the venus_ns context bank");
	dev.of.node=node=node_by(tree,"qcom,sdm845-venus-v2");
	CHECK(node>=0&&!vcodec_iommu_sources(&dev,nodes,ARRAY_SIZE(nodes),&count)&&count==1&&nodes[0].node==node,
		"an upstream node keeps its own iommus");
}

static void upstream_venus_tests(void){
	static const uint64_t hz[]={100000000,200000000,320000000,380000000,444000000,533000097};
	static const uint32_t level[]={48,64,128,192,256,384};
	vcodec_res_names names;
	vcodec_opp_table opps;
	const char*missing=NULL;
	void*tree=fresh();
	int node=tree?node_by(tree,"qcom,sdm845-venus-v2"):-1;
	bool ok;
	CHECK(node>=0&&!vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)&&!names.downstream,
		"the upstream SDM845 node resolves by the table's names");
	ok=names.nclocks==7;
	for(unsigned i=0;ok&&i<names.nclocks;i++)ok=same(names.clock[i],vcodec_soc_sdm845.clocks[i]);
	CHECK(ok&&names.ndomains==3&&same(names.domain[2],"vcodec1")&&names.nopp==1&&same(names.opp[0],"cx")&&
		names.nicc==2&&!names.icc[0].master,"upstream clocks, domains, the cx OPP domain and named paths");
	ok=!vcodec_opp_parse(tree,node,&vcodec_soc_sdm845,&names,&opps)&&opps.count==ARRAY_SIZE(hz)&&opps.levels==1;
	for(unsigned i=0;ok&&i<opps.count;i++)ok=opps.opp[i].hz==hz[i]&&opps.opp[i].level[0]==level[i];
	CHECK(ok,"the OPP table sorts ascending and carries the cx level of each rate");
	CHECK(!fdt_setprop(tree,node,"power-domain-names","venus\0vcodec0\0vcodec1",sizeof("venus\0vcodec0\0vcodec1"))&&
		vcodec_resources_names(tree,node,&vcodec_soc_sdm845,&names,&missing)==ENOENT&&same(missing,"cx"),
		"a missing OPP domain is reported by name");
}

static void upstream_iris_tests(void){
	vcodec_res_names names;
	vcodec_opp_table opps;
	const char*missing=NULL;
	void*tree=fresh();
	int node=tree?node_by(tree,"qcom,sm8550-iris"):-1;
	int table;
	CHECK(node>=0&&!vcodec_resources_names(tree,node,&vcodec_soc_sm8550,&names,&missing)&&names.nclocks==3&&
		names.nresets==1&&same(names.reset[0],"bus")&&!names.ncontroller_resets&&names.nopp==2&&
		same(names.opp[0],"mxc")&&same(names.opp[1],"mmcx")&&names.nicc==2&&same(names.icc[1].name,"video-mem"),
		"SM8550: three clocks, the bus reset, mxc and mmcx");
	CHECK(!vcodec_opp_parse(tree,node,&vcodec_soc_sm8550,&names,&opps)&&opps.count==5&&opps.levels==2&&
		opps.opp[0].hz==240000000&&opps.opp[0].level[0]==128&&opps.opp[0].level[1]==64&&
		opps.opp[4].hz==533333334&&opps.opp[4].level[0]==384&&opps.opp[4].level[1]==384,
		"SM8550 rates carry an mxc and an mmcx level each");
	CHECK(vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)==ENOENT&&same(missing,"iface1"),
		"the SM8750 table does not fit an SM8550 node");
	table=fdt_subnode_offset(tree,node,"opp-table");
	CHECK(!vcodec_resources_names(tree,node,&vcodec_soc_sm8550,&names,&missing)&&
		!fdt_setprop_u32(tree,fdt_subnode_offset(tree,table,"opp-338000000"),"required-opps",
			fdt_get_phandle(tree,fdt_path_offset(tree,"/power-domain-rpmh/opp-table/opp4")))&&
		vcodec_opp_parse(tree,node,&vcodec_soc_sm8550,&names,&opps)==EINVAL,
		"a rate without a level for every OPP domain is refused");
	CHECK(!fdt_delprop(tree,node,"operating-points-v2")&&!vcodec_opp_parse(tree,node,&vcodec_soc_sm8550,&names,&opps)&&
		!opps.count,"without an OPP table no rate is set where OPP domains exist");
	tree=fresh();
	node=node_by(tree,"qcom,sm8650-iris");
	CHECK(node>=0&&!vcodec_resources_names(tree,node,&vcodec_soc_sm8650,&names,&missing)&&names.nresets==2&&
		same(names.reset[1],"core")&&names.ncontroller_resets==1&&same(names.controller_reset[0],"xo"),
		"SM8650: bus and core resets plus the xo controller reset");
	node=node_by(tree,"qcom,sm8750-iris");
	CHECK(node>=0&&!vcodec_resources_names(tree,node,&vcodec_soc_sm8750,&names,&missing)&&names.nclocks==6&&
		same(names.clock[5],"vcodec0_core_freerun")&&names.nresets==4&&same(names.reset[3],"vcodec0_core"),
		"SM8750: six clocks with the free-running ones and four resets");
	CHECK(!vcodec_opp_parse(tree,node,&vcodec_soc_sm8750,&names,&opps)&&opps.count==7&&
		opps.opp[6].hz==630000000&&opps.opp[6].level[0]==256&&opps.opp[6].level[1]==384,
		"SM8750 rates up to 630 MHz with their levels");
	CHECK(vcodec_resources_names(NULL,node,&vcodec_soc_sm8750,&names,&missing)==EINVAL&&
		vcodec_resources_names(tree,node,NULL,&names,&missing)==EINVAL,"no tree or no table is refused");
}

static int vcodec_resources_selftest(void){
	passed=failed=0;
	downstream_tests();
	sm8750_vendor_tests();
	iommu_tests();
	upstream_venus_tests();
	upstream_iris_tests();
	log_info("vcodec resources: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_resources,"qcom-vcodec-resources","Qualcomm video codec resource names and OPP tables",
	vcodec_resources_selftest,SELFTEST_DEFAULT);
