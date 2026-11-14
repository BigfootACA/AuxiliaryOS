// SPDX-License-Identifier: GPL-2.0-only
#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/iommu/iommu-core.h"
#include<kernel/tests/selftest.h>

#define DECLARE_FIXTURE(name) \
	extern const unsigned char _binary_##name##_dtb_start[]; \
	extern const unsigned char _binary_##name##_dtb_end[]

DECLARE_FIXTURE(msm8916_mainline);
DECLARE_FIXTURE(msm8998_mainline);
DECLARE_FIXTURE(sdm660_mainline);
DECLARE_FIXTURE(sdm845_mainline);
DECLARE_FIXTURE(sm8250_mainline);
DECLARE_FIXTURE(sm8450_mainline);
DECLARE_FIXTURE(kodiak_mainline);
DECLARE_FIXTURE(sm8750_mainline);
DECLARE_FIXTURE(sm8750_downstream);
DECLARE_FIXTURE(sc8280xp_mainline);
DECLARE_FIXTURE(glymur_mainline);
DECLARE_FIXTURE(kaanapali_mainline);
DECLARE_FIXTURE(maili_posted);
DECLARE_FIXTURE(hawi_posted);
DECLARE_FIXTURE(milos_mainline);

typedef struct qcom_iommu_fixture{
	const unsigned char*data;
	const unsigned char*end;
}qcom_iommu_fixture;

#define FIXTURE(name) { _binary_##name##_dtb_start,_binary_##name##_dtb_end }

static int fixture_tree(const qcom_iommu_fixture*fixture,fdt*out){
	size_t size;
	int r;
	if(!fixture||!fixture->data||!fixture->end||
		(uintptr_t)fixture->end<=(uintptr_t)fixture->data){
		log_error("IOMMU fixture has invalid bounds");
		return EINVAL;
	}
	size=(size_t)((uintptr_t)fixture->end-(uintptr_t)fixture->data);
	*out=(void*)fixture->data;
	r=fdt_check_header(*out);
	if(r)log_error("IOMMU fixture FDT error=%d size=%zu",r,size);
	return r?EINVAL:0;
}

static int fixture_profile(
	const qcom_iommu_fixture*fixture,const char*path,
	const arm_smmu_profile*expected
){
	fdt tree;
	of_match*match=NULL;
	const driver*drv;
	int node,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0){
		log_error("IOMMU fixture node missing: %s (%d)",path,node);
		return ENOENT;
	}
	drv=driver_find_by_node(tree,node,&match);
	if(!drv){
		log_error("IOMMU fixture has no matched driver: %s",path);
		return ENODEV;
	}
	if(strcmp(drv->id,"arm-smmu")||!match||match->data!=expected){
		log_error("IOMMU fixture selected %s / %s: %s",drv->id,
			match?match->compatible:"no match",path);
		return EINVAL;
	}
	return 0;
}

static int fixture_not_v2(
	const qcom_iommu_fixture*fixture,const char*path
){
	fdt tree;
	of_match*match=NULL;
	const driver*drv;
	int node,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0){
		log_error("IOMMU fixture node missing: %s (%d)",path,node);
		return ENOENT;
	}
	drv=driver_find_by_node(tree,node,&match);
	return drv&&!strcmp(drv->id,"arm-smmu")?EINVAL:0;
}

static int fixture_stream(
	const qcom_iommu_fixture*fixture,const char*path,unsigned cells,
	uint32_t id,uint32_t mask
){
	fdt tree;
	of_node consumer={0};
	of_phandle_args args={0};
	int node,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0){
		log_error("IOMMU stream fixture node missing: %s (%d)",path,node);
		return ENOENT;
	}
	consumer.fdt=&tree,consumer.node=node;
	r=of_count_phandle_with_args(&consumer,"iommus","#iommu-cells");
	if(r!=1){
		log_error("IOMMU stream fixture count %s: %d",path,r);
		return EINVAL;
	}
	r=of_parse_phandle_with_args(&consumer,"iommus","#iommu-cells",0,&args);
	if(r||args.args_count!=(int)cells||args.args[0]!=id||
		(cells>1U&&args.args[1]!=mask)){
		log_error("IOMMU stream fixture decode %s: error=%d cells=%d sid=%#x mask=%#x",
			path,r,args.args_count,args.args[0],args.args[1]);
		return EINVAL;
	}
	return 0;
}

static int fixture_pci_map(
	const qcom_iommu_fixture*fixture,const char*path,uint32_t requester_id,
	const char*provider_path,const uint32_t*expected,unsigned count
){
	fdt tree;
	iommu_fwspec spec;
	int node,expected_node,provider_node,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0||
		(expected_node=of_path_offset(tree,provider_path))<0)return ENOENT;
	r=iommu_parse_pci_map(tree,node,requester_id,&provider_node,&spec);
	if(r||provider_node!=expected_node||spec.args_count!=count){
		log_error("IOMMU PCI map %s RID %#x: error=%d cells=%u expected=%u",
			path,requester_id,r,spec.args_count,count);
		return EINVAL;
	}
	for(unsigned index=0;index<count;index++)
		if(spec.args[index]!=expected[index])return EINVAL;
	return 0;
}

static int fixture_bad_pci_map(
	const qcom_iommu_fixture*fixture,const char*path,uint32_t requester_id
){
	fdt tree;
	iommu_fwspec spec;
	int node,provider_node,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0)return ENOENT;
	r=iommu_parse_pci_map(tree,node,requester_id,&provider_node,&spec);
	return r?0:EINVAL;
}

static int fixture_compatibles(
	const qcom_iommu_fixture*fixture,const char*path,
	const char*const*expected,unsigned count
){
	fdt tree;
	int node,n,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0)return ENOENT;
	if((n=fdt_stringlist_count(tree,node,"compatible"))!=(int)count){
		log_error("IOMMU compatible count %s: %d",path,n);
		return EINVAL;
	}
	for(unsigned i=0;i<count;i++){
		int length;
		const char*compatible=fdt_stringlist_get(tree,node,"compatible",i,&length);
		if(!compatible||length!=(int)strlen(expected[i])||
			strncmp(compatible,expected[i],(size_t)length)){
			log_error("IOMMU compatible mismatch %s at %u: %s",path,i,
				compatible?compatible:"missing");
			return EINVAL;
		}
	}
	return 0;
}

static int fixture_status(
	const qcom_iommu_fixture*fixture,const char*path,const char*expected
){
	fdt tree;
	const char*status;
	int node,length,r;
	if((r=fixture_tree(fixture,&tree))!=0)return r;
	if((node=of_path_offset(tree,path))<0)return ENOENT;
	status=fdt_getprop(tree,node,"status",&length);
	if(!status||length!=(int)strlen(expected)+1||strcmp(status,expected)){
		log_error("IOMMU fixture status mismatch: %s",path);
		return EINVAL;
	}
	return 0;
}

static int malformed_spec(void){
	_Alignas(8) uint64_t storage[128];
	fdt tree=storage;
	of_node consumer_node={0};
	of_phandle_args args={0};
	uint32_t valid[]={cpu_to_fdt32(1),cpu_to_fdt32(0x400),cpu_to_fdt32(0)};
	uint32_t short_spec[]={cpu_to_fdt32(1),cpu_to_fdt32(0x400)};
	uint32_t wide_spec[]={
		cpu_to_fdt32(1),cpu_to_fdt32(0x400),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
	};
	int provider,consumer;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	if((provider=fdt_add_subnode(tree,0,"smmu"))<0||
		(consumer=fdt_add_subnode(tree,0,"consumer"))<0)return EIO;
	if(fdt_setprop_u32(tree,provider,"phandle",1)||
		fdt_setprop_u32(tree,provider,"#iommu-cells",2)||
		fdt_setprop(tree,consumer,"iommus",valid,sizeof(valid)))return EIO;
	consumer_node.fdt=&tree;
	consumer_node.node=consumer;
	if(of_count_phandle_with_args(&consumer_node,"iommus","#iommu-cells")!=1||
		of_parse_phandle_with_args(&consumer_node,"iommus","#iommu-cells",0,&args)||
		args.args_count!=2||args.args[0]!=0x400||args.args[1])return EINVAL;
	if(fdt_setprop(tree,consumer,"iommus",short_spec,sizeof(short_spec))||
		of_count_phandle_with_args(&consumer_node,"iommus","#iommu-cells")>=0)return EINVAL;
	if(fdt_setprop(tree,consumer,"iommus",wide_spec,sizeof(wide_spec))||
		of_count_phandle_with_args(&consumer_node,"iommus","#iommu-cells")>=0)return EINVAL;
	return 0;
}

static int qcom_iommu_dt_selftest(void){
	static const char*const sm8750_compatibles[]={
		"qcom,sm8750-smmu-500","qcom,adreno-smmu",
		"qcom,smmu-500","arm,mmu-500",
	};
	static const char*const downstream_gpu_compatibles[]={
		"qcom,qsmmu-v500","qcom,adreno-smmu",
	};
	static const char*const sm8250_display[]={"qcom,sm8250-mdss"};
	static const char*const sm8450_display[]={"qcom,sm8450-mdss"};
	static const char*const kodiak_display[]={"qcom,sc7280-mdss"};
	static const char*const kodiak_video[]={"qcom,sc7280-venus"};
	const qcom_iommu_fixture msm8916=FIXTURE(msm8916_mainline);
	const qcom_iommu_fixture msm8998=FIXTURE(msm8998_mainline);
	const qcom_iommu_fixture sdm660=FIXTURE(sdm660_mainline);
	const qcom_iommu_fixture sdm845=FIXTURE(sdm845_mainline);
	const qcom_iommu_fixture sm8250=FIXTURE(sm8250_mainline);
	const qcom_iommu_fixture sm8450=FIXTURE(sm8450_mainline);
	const qcom_iommu_fixture kodiak=FIXTURE(kodiak_mainline);
	const qcom_iommu_fixture sm8750=FIXTURE(sm8750_mainline);
	const qcom_iommu_fixture downstream=FIXTURE(sm8750_downstream);
	const qcom_iommu_fixture sc8280xp=FIXTURE(sc8280xp_mainline);
	const qcom_iommu_fixture glymur=FIXTURE(glymur_mainline);
	const qcom_iommu_fixture kaanapali=FIXTURE(kaanapali_mainline);
	const qcom_iommu_fixture maili=FIXTURE(maili_posted);
	const qcom_iommu_fixture hawi=FIXTURE(hawi_posted);
	const qcom_iommu_fixture milos=FIXTURE(milos_mainline);
	unsigned passed=0,failed=0;

#define CHECK(expression,message) do{ \
	if(expression){log_debug("PASS: %s",message);passed++;} \
	else{log_error("FAIL: %s",message);failed++;} \
}while(0)
	CHECK(!fixture_not_v2(&msm8916,"/apps-smmu"),
		"legacy provider does not bind to the architected v1/v2 driver");
	CHECK(!fixture_profile(&msm8998,"/apps-smmu",&arm_smmu_profile_msm8998_v2),
		"MSM8998 selects its protected-count profile");
	CHECK(!fixture_profile(&sdm660,"/apps-smmu",&arm_smmu_profile_sdm630_v2),
		"SDM660 selects its sourced SDM630 protected-count profile");
	CHECK(!fixture_profile(&sdm845,"/apps-smmu",&arm_smmu_profile_sdm845_500)&&
		!fixture_profile(&sdm845,"/adreno-smmu",&arm_smmu_profile_qcom_v2),
		"SDM845 keeps apps MMU-500 and Adreno v2 profiles separate");
	CHECK(!fixture_profile(&sm8250,"/apps-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&sm8250,"/adreno-smmu",&arm_smmu_profile_qcom_500),
		"SM8250 apps and Adreno nodes select the sourced MMU-500 profile");
	CHECK(!fixture_profile(&sm8450,"/apps-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&sm8450,"/adreno-smmu",&arm_smmu_profile_qcom_500),
		"SM8450 apps and Adreno nodes select the sourced MMU-500 profile");
	CHECK(!fixture_profile(&kodiak,"/apps-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&kodiak,"/adreno-smmu",&arm_smmu_profile_qcom_500),
		"Kodiak apps and Adreno nodes select the sourced SC7280 profile");
	CHECK(!fixture_compatibles(&sm8250,"/display",sm8250_display,ARRAY_SIZE(sm8250_display))&&
		!fixture_compatibles(&sm8450,"/display",sm8450_display,ARRAY_SIZE(sm8450_display))&&
		!fixture_compatibles(&kodiak,"/display",kodiak_display,ARRAY_SIZE(kodiak_display))&&
		!fixture_compatibles(&kodiak,"/video",kodiak_video,ARRAY_SIZE(kodiak_video)),
		"display and video clients match their sourced ACTLR table entries");
	CHECK(!fixture_profile(&sm8750,"/adreno-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&sm8750,"/apps-smmu",&arm_smmu_profile_qcom_500),
		"mainline SM8750 nodes select the Qualcomm MMU-500 profile");
	CHECK(!fixture_profile(&downstream,"/kgsl-smmu@3da0000",&arm_smmu_profile_qsmmuv500)&&
		!fixture_profile(&downstream,"/apps-smmu@15000000",&arm_smmu_profile_qsmmuv500),
		"downstream QSMMU nodes retain their distinct profile");
	CHECK(!fixture_profile(&sc8280xp,"/gpu-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&sc8280xp,"/apps-smmu",&arm_smmu_profile_qcom_500),
		"SC8280XP uses sourced Qualcomm MMU-500 matches");
	CHECK(!fixture_profile(&glymur,"/adreno-smmu",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&glymur,"/apps-smmu",&arm_smmu_profile_qcom_500),
		"Glymur SMMU nodes select their sourced profiles");
	CHECK(!fixture_profile(&kaanapali,"/apps-smmu@15000000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&maili,"/apps-smmu@2e00000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&maili,"/adreno-smmu@3da0000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&hawi,"/apps-smmu@2e00000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&hawi,"/adreno-smmu@3da0000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&milos,"/apps-smmu@15000000",&arm_smmu_profile_qcom_500)&&
		!fixture_profile(&milos,"/adreno-smmu@3da0000",&arm_smmu_profile_qcom_500),
		"Kaanapali, Maili, Hawi and Milos use sourced generic profiles");
	CHECK(!fixture_compatibles(&sm8750,"/adreno-smmu",sm8750_compatibles,
		ARRAY_SIZE(sm8750_compatibles))&&
		!fixture_compatibles(&downstream,"/kgsl-smmu",downstream_gpu_compatibles,
		ARRAY_SIZE(downstream_gpu_compatibles)),
		"match selection preserves complete Adreno fallback lists");
	CHECK(!fixture_status(&sc8280xp,"/pcie-smmu","reserved"),
		"SC8280XP PCIe v3 remains reserved in the fixture");
	CHECK(!fixture_stream(&msm8916,"/consumer",1,4,0)&&
		!fixture_stream(&msm8998,"/consumer",1,0x100,0)&&
		!fixture_stream(&sdm660,"/consumer",1,0x200,0),
		"legacy ASID and v2 SID fixtures retain one-cell inputs");
	CHECK(!fixture_stream(&sdm845,"/apps-consumer",2,0x4e0,0)&&
		!fixture_stream(&sdm845,"/gpu-consumer",1,0,0),
		"SDM845 two-cell apps and one-cell Adreno inputs decode independently");
	CHECK(!fixture_stream(&sm8750,"/apps-consumer",2,0x436,0)&&
		!fixture_stream(&downstream,"/apps-consumer",2,0x400,0)&&
		!fixture_stream(&sm8750,"/gpu-consumer",2,0,0)&&
		!fixture_stream(&downstream,"/gpu-consumer",2,7,0),
		"mainline and downstream streams normalize to SID and mask cells");
	CHECK(!fixture_stream(&glymur,"/pcie-consumer",1,1,0),
		"active Glymur v3 fixture accepts its one-cell stream");
	{
		const uint32_t downstream_root[]={0x1400};
		const uint32_t downstream_endpoint[]={0x1401};
		const uint32_t kaanapali_map[]={0x1400,0};
		const uint32_t maili_map[]={0x1000,0};
		const uint32_t hawi_map[]={0x1081,0};
		const uint32_t hawi_legacy[]={0x1001};
		CHECK(!fixture_pci_map(&downstream,"/pcie@1c00000",0,
			"/apps-smmu@15000000",downstream_root,1),
			"downstream PCI root accepts legacy one-cell SID output");
		CHECK(!fixture_pci_map(&downstream,"/pcie@1c00000",0x100,
			"/apps-smmu@15000000",downstream_endpoint,1),
			"downstream PCI endpoint accepts legacy one-cell SID output");
		CHECK(!fixture_pci_map(
			&kaanapali,"/pcie@1c00000",0,
			"/apps-smmu@15000000",kaanapali_map,2
		)&&!fixture_pci_map(
			&maili,"/pcie@1c00000",0,
			"/apps-smmu@2e00000",maili_map,2
		)&&!fixture_pci_map(
			&hawi,"/pcie@1c18000",0x100,
			"/apps-smmu@2e00000",hawi_map,2
		)&&!fixture_bad_pci_map(&hawi,"/pcie0-bad-map",0),
			"five-cell PCI maps decode both args and reject truncated maps");
		CHECK(!fixture_pci_map(&hawi,"/pcie0-legacy-map",0x100,
			"/apps-smmu@2e00000",hawi_legacy,1),
			"legacy PCI maps retain a single SID for a two-cell provider");
	}
	CHECK(!fixture_stream(&milos,"/geniqup@8c0000",2,0x23,0),
		"Milos QUP stream retains both sourced IOMMU cells");
	CHECK(!malformed_spec(),"truncated and over-wide IOMMU specs are rejected");
	log_info("=== Qualcomm IOMMU DT self test: %u passed, %u failed ===",passed,failed);
#undef CHECK
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_iommu_dt,"qcom-iommu-dt",
	"Qualcomm IOMMU DT and profile self test",qcom_iommu_dt_selftest,SELFTEST_DEFAULT);
