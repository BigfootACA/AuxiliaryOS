/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/interconnect/qcom/icc-rpmh/icc-rpmh.h"
#include"../../drivers/soc/interconnect/qcom/kaanapali-data.h"
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static bool qcom_icc_has_id(const qcom_icc_id_map*map,size_t count,uint16_t id,uint16_t node){
	size_t low=0,high=count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(map[middle].id<id)low=middle+1;
		else high=middle;
	}
	return low<count&&map[low].id==id&&map[low].node==node;
}

static bool qcom_icc_is_rejected(const uint16_t*ids,size_t count,uint16_t id){
	size_t low=0,high=count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(ids[middle]<id)low=middle+1;
		else high=middle;
	}
	return low<count&&ids[low]==id;
}

static size_t qcom_icc_id_count(const qcom_icc_id_map*const*maps,const size_t*counts,size_t providers,uint16_t id){
	size_t occurrences=0;
	for(size_t i=0;i<providers;i++)
		for(size_t j=0;j<counts[i];j++)
			if(maps[i][j].id==id)occurrences++;
	return occurrences;
}

static size_t qcom_icc_reject_count(const uint16_t*const*lists,const size_t*counts,size_t providers,uint16_t id){
	size_t occurrences=0;
	for(size_t i=0;i<providers;i++)
		for(size_t j=0;j<counts[i];j++)
			if(lists[i][j]==id)occurrences++;
	return occurrences;
}

static bool qcom_icc_xlate_accepts(const qcom_icc_desc*desc,uint16_t id,uint16_t node){
	qcom_icc_provider qp={.desc=desc};
	icc_provider provider={
		.cells=1,.nodes=(void**)desc->nodes,.num_nodes=desc->num_nodes,.data=&qp,
	};
	icc_endpoint endpoint={0};
	uint32_t arg=id;
	int r=qcom_icc_xlate(&provider,&arg,1,&endpoint);
	if(r)log_error("FAIL: xlate downstream ID %u returned %s",id,strerror(r));
	else if(endpoint.node!=desc->nodes[node])log_error("FAIL: xlate downstream ID %u selected the wrong node",id);
	return r==0&&endpoint.node==desc->nodes[node];
}

static bool qcom_icc_xlate_rejects_all(const qcom_icc_desc*desc){
	qcom_icc_provider qp={.desc=desc};
	icc_provider provider={
		.cells=1,.nodes=(void**)desc->nodes,.num_nodes=desc->num_nodes,.data=&qp,
	};
	for(size_t i=0;i<desc->num_unsupported_ids;i++){
		icc_endpoint endpoint={0};
		uint32_t id=desc->unsupported_ids[i];
		if(qcom_icc_xlate(&provider,&id,1,&endpoint)!=ENOTSUP)return false;
	}
	return true;
}

static void qcom_icc_voter_fixture(unsigned*passed,unsigned*failed){
	static const char*const names[]={"hlos","cam_ife_0"};
	static const qcom_icc_desc desc={.voters=names,.num_voters=ARRAY_SIZE(names)};
	uint8_t storage[512];
	fdt tree=storage;
	device provider={0},voterdev={0};
	bcm_voter*voters[ARRAY_SIZE(names)]={0};
	bool present[ARRAY_SIZE(names)]={0};
	const driver*driver=NULL;
	fdt32_t phandles[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	int node,voter_node,provider_node,r=-EINVAL;
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	check(!fdt_create_empty_tree(tree,sizeof(storage)),"create the unavailable-voter fixture tree");
	if((voter_node=fdt_add_subnode(tree,0,"voter"))<0||
	   fdt_setprop_string(tree,voter_node,"compatible","qcom,bcm-voter")||
	   fdt_setprop_u32(tree,voter_node,"phandle",1)||
	   (node=fdt_add_subnode(tree,0,"missing"))<0||
	   fdt_setprop_u32(tree,node,"phandle",2)||
	   (provider_node=fdt_add_subnode(tree,0,"provider"))<0||
	   fdt_setprop_u32(tree,provider_node,"#interconnect-cells",1)||
	   fdt_setprop(tree,provider_node,"qcom,bcm-voter-names","hlos\0cam_ife_0",15)||
	   fdt_setprop(tree,provider_node,"qcom,bcm-voters",phandles,sizeof(phandles))){
		check(false,"construct a provider with one available and one unavailable voter");
		goto done;
	}
	check(true,"construct a provider with one available and one unavailable voter");
	voter_node=fdt_path_offset(tree,"/voter");
	provider_node=fdt_path_offset(tree,"/provider");
	if(voter_node<0||provider_node<0){
		check(false,"resolve the unavailable-voter fixture nodes");
		goto done;
	}
	if(!(driver=driver_find_by_id("qcom-bcm-voter"))){
		check(false,"match the BCM voter driver");
		goto done;
	}
	check(true,"match the BCM voter driver");
	voterdev.status=DEVICE_PROBING;
	voterdev.driver=driver;
	voterdev.of=(of_node){.fdt=&tree,.node=voter_node,.match=&(of_match){.compatible="qcom,bcm-voter"}};
	strcpy(voterdev.id,"icc-voter-fixture");
	if(!(voterdev.data=zalloc(driver->data_size))){
		check(false,"allocate the fixture voter");
		goto done;
	}
	if((r=driver->probe(&voterdev))!=0){
		check(false,"probe the fixture voter");
		goto done;
	}
	check(true,"probe the fixture voter");
	provider.status=DEVICE_STARTED;
	provider.of=(of_node){.fdt=&tree,.node=provider_node};
	r=qcom_icc_voters_get(&provider,&desc,voters,present);
	check(!r&&present[0]&&voters[0],"register a provider with its available BCM voter");
	check(!r&&!present[1]&&!voters[1],"retain an unavailable BCM voter as a lazy dependency");
	if(!r){
		qcom_icc_bcm bcm={.name="shared-fixture",.initialized=true};
		qcom_icc_bcm*bcms[]={&bcm};
		const qcom_icc_desc shared={.bcms=bcms,.num_bcms=ARRAY_SIZE(bcms)};
		qcom_icc_provider*owners=zalloc(2*sizeof(*owners));
		check(owners!=NULL,"allocate shared BCM providers");
		if(owners){
			for(unsigned i=0;i<2;i++){
				owners[i].desc=&shared;
				owners[i].num_voters=1;
				owners[i].voters[0]=voters[0];
			}
			check(!qcom_icc_bcm_acquire(&owners[0],0)&&bcm.users==1,
				"acquire a provider BCM reference");
			qcom_icc_bcms_put(&owners[1]);
			check(bcm.users==1&&bcm.voter==voters[0],
				"leave another provider's BCM reference intact");
			check(!qcom_icc_bcm_acquire(&owners[0],0)&&bcm.users==1,
				"retry an acquired BCM without adding a reference");
			check(!qcom_icc_bcm_acquire(&owners[1],0)&&bcm.users==2,
				"share a BCM across providers");
			qcom_icc_bcms_put(&owners[0]);
			qcom_icc_bcms_put(&owners[0]);
			check(bcm.users==1&&bcm.voter==voters[0],
				"release only the removing provider's reference");
			qcom_icc_bcms_put(&owners[1]);
			check(!bcm.users&&!bcm.voter,"release the final shared BCM reference");
			free(owners);
		}
	}
	if(voters[0])qcom_icc_bcm_voter_put(voters[0]);
	int removed=driver->remove(&voterdev);
	if(!r)r=removed;
	check(!r,"release the fixture voter after the provider probe");
	done:
	free(voterdev.data);
	#undef check
}

static int qcom_icc_kaanapali_selftest(void){
	static const struct{
		const qcom_icc_id_map*map;
		size_t count;
		const uint16_t*rejects;
		size_t reject_count;
	}providers[]={
		{kaanapali_aggre_noc_downstream_ids,ARRAY_SIZE(kaanapali_aggre_noc_downstream_ids),NULL,0},
		{kaanapali_clk_virt_downstream_ids,ARRAY_SIZE(kaanapali_clk_virt_downstream_ids),NULL,0},
		{kaanapali_cnoc_cfg_downstream_ids,ARRAY_SIZE(kaanapali_cnoc_cfg_downstream_ids),NULL,0},
		{kaanapali_cnoc_main_downstream_ids,ARRAY_SIZE(kaanapali_cnoc_main_downstream_ids),NULL,0},
		{kaanapali_gem_noc_downstream_ids,ARRAY_SIZE(kaanapali_gem_noc_downstream_ids),NULL,0},
		{kaanapali_lpass_ag_noc_downstream_ids,ARRAY_SIZE(kaanapali_lpass_ag_noc_downstream_ids),NULL,0},
		{kaanapali_lpass_lpiaon_noc_downstream_ids,ARRAY_SIZE(kaanapali_lpass_lpiaon_noc_downstream_ids),NULL,0},
		{kaanapali_lpass_lpicx_noc_downstream_ids,ARRAY_SIZE(kaanapali_lpass_lpicx_noc_downstream_ids),NULL,0},
		{kaanapali_mc_virt_downstream_ids,ARRAY_SIZE(kaanapali_mc_virt_downstream_ids),
		 kaanapali_mc_virt_unsupported_ids,ARRAY_SIZE(kaanapali_mc_virt_unsupported_ids)},
		{kaanapali_mmss_noc_downstream_ids,ARRAY_SIZE(kaanapali_mmss_noc_downstream_ids),
		 kaanapali_mmss_noc_unsupported_ids,ARRAY_SIZE(kaanapali_mmss_noc_unsupported_ids)},
		{kaanapali_nsp_noc_downstream_ids,ARRAY_SIZE(kaanapali_nsp_noc_downstream_ids),NULL,0},
		{kaanapali_pcie_anoc_downstream_ids,ARRAY_SIZE(kaanapali_pcie_anoc_downstream_ids),
		 kaanapali_pcie_anoc_unsupported_ids,ARRAY_SIZE(kaanapali_pcie_anoc_unsupported_ids)},
		{kaanapali_system_noc_downstream_ids,ARRAY_SIZE(kaanapali_system_noc_downstream_ids),NULL,0},
	};
	const qcom_icc_id_map*maps[ARRAY_SIZE(providers)];
	const uint16_t*rejects[ARRAY_SIZE(providers)];
	size_t counts[ARRAY_SIZE(providers)];
	size_t reject_counts[ARRAY_SIZE(providers)];
	unsigned passed=0,failed=0,total=0,rejected=0;
	bool unique=true,rejects_unique=true,base_exact=true;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	uintptr_t owners[2]={0};
	bcm_voter*first=(void*)&owners[0],*second=(void*)&owners[1];
	qcom_icc_bcm shared={.name="test-shared",.initialized=true};
	check(!qcom_bcm_init(&shared,first)&&shared.users==1,"first provider owns the BCM voter");
	check(!qcom_bcm_init(&shared,first)&&shared.users==2,"another provider shares the same voter");
	check(qcom_bcm_init(&shared,second)==EBUSY&&shared.voter==first&&shared.users==2,
		"a provider cannot redirect a shared BCM");
	qcom_bcm_put(&shared);
	check(qcom_bcm_init(&shared,second)==EBUSY&&shared.users==1,"one remaining owner prevents rebinding");
	qcom_bcm_put(&shared);
	check(!shared.voter&&!shared.users,"last provider clears the voter before its release");
	check(!qcom_bcm_init(&shared,second)&&shared.voter==second&&shared.users==1,
		"reprobe binds the unowned BCM to a fresh voter");
	shared.users=UINT_MAX;
	check(qcom_bcm_init(&shared,second)==EOVERFLOW&&shared.users==UINT_MAX,"BCM ownership cannot wrap");
	shared.users=1;
	qcom_bcm_put(&shared);
	qcom_bcm_put(&shared);
	check(!shared.voter&&!shared.users,"failed provider unwind cannot underflow ownership");
	for(size_t i=0;i<ARRAY_SIZE(providers);i++){
		maps[i]=providers[i].map;
		counts[i]=providers[i].count;
		rejects[i]=providers[i].rejects;
		reject_counts[i]=providers[i].reject_count;
		total+=providers[i].count;
		rejected+=providers[i].reject_count;
		for(size_t j=1;j<providers[i].count;j++)
			if(providers[i].map[j-1].id>=providers[i].map[j].id){
				failed++;
				log_error("FAIL: provider %zu downstream IDs are not strictly ordered",i);
				break;
			}
		for(size_t j=1;j<providers[i].reject_count;j++)
			if(providers[i].rejects[j-1]>=providers[i].rejects[j]){
				failed++;
				log_error("FAIL: provider %zu virtual IDs are not strictly ordered",i);
				break;
			}
	}
	(void)qnoc_of_match;
	for(size_t i=0;i<ARRAY_SIZE(providers);i++)
		for(size_t j=0;j<counts[i];j++)
			if(qcom_icc_id_count(maps,counts,ARRAY_SIZE(providers),maps[i][j].id)!=1){
				unique=false;
				log_error("FAIL: downstream ID %u is not globally unique",maps[i][j].id);
			}
	for(size_t i=0;i<ARRAY_SIZE(providers);i++)
		for(size_t j=0;j<reject_counts[i];j++){
			uint16_t id=rejects[i][j];
			if(qcom_icc_reject_count(rejects,reject_counts,ARRAY_SIZE(providers),id)!=1||
			   qcom_icc_id_count(maps,counts,ARRAY_SIZE(providers),id)!=0){
				rejects_unique=false;
				log_error("FAIL: virtual downstream ID %u is not a unique rejection",id);
			}
		}
	for(uint16_t id=0;id<60;id++)
		if(qcom_icc_id_count(maps,counts,ARRAY_SIZE(providers),id)!=1)base_exact=false;
	for(uint16_t id=512;id<=578;id++)
		if(qcom_icc_id_count(maps,counts,ARRAY_SIZE(providers),id)!=1)base_exact=false;
	check(unique,"keep downstream IDs globally unique");
	check(base_exact,"cover every downstream aggregate node ID once");
	check(total==127,"map downstream aggregate IDs");
	check(rejected==28&&rejects_unique,"reject downstream virtual IDs uniquely");
	check(qcom_icc_has_id(kaanapali_aggre_noc_downstream_ids,ARRAY_SIZE(kaanapali_aggre_noc_downstream_ids),58,MASTER_UFS_MEM),"map downstream UFS master");
	check(qcom_icc_has_id(kaanapali_aggre_noc_downstream_ids,ARRAY_SIZE(kaanapali_aggre_noc_downstream_ids),59,MASTER_USB3),"map downstream USB master");
	check(qcom_icc_has_id(kaanapali_gem_noc_downstream_ids,ARRAY_SIZE(kaanapali_gem_noc_downstream_ids),2,MASTER_APPSS_PROC),"map downstream application master");
	check(qcom_icc_has_id(kaanapali_cnoc_main_downstream_ids,ARRAY_SIZE(kaanapali_cnoc_main_downstream_ids),528,SLAVE_IPC_ROUTER_FENCE),"map downstream IPC fence");
	check(qcom_icc_has_id(kaanapali_cnoc_cfg_downstream_ids,ARRAY_SIZE(kaanapali_cnoc_cfg_downstream_ids),545,SLAVE_UFS_MEM_CFG),"map downstream UFS configuration slave");
	check(!qcom_icc_has_id(kaanapali_cnoc_cfg_downstream_ids,ARRAY_SIZE(kaanapali_cnoc_cfg_downstream_ids),58,MASTER_UFS_MEM),"keep unrelated IDs out of a provider");
	check(qcom_icc_has_id(kaanapali_mmss_noc_downstream_ids,ARRAY_SIZE(kaanapali_mmss_noc_downstream_ids),25,MASTER_MDSS_DCP),"map downstream display DCP master");
	check(qcom_icc_has_id(kaanapali_pcie_anoc_downstream_ids,ARRAY_SIZE(kaanapali_pcie_anoc_downstream_ids),53,MASTER_PCIE_0),"map downstream PCIe master");
	check(qcom_icc_is_rejected(kaanapali_pcie_anoc_unsupported_ids,ARRAY_SIZE(kaanapali_pcie_anoc_unsupported_ids),4003)&&
	      !qcom_icc_has_id(kaanapali_pcie_anoc_downstream_ids,ARRAY_SIZE(kaanapali_pcie_anoc_downstream_ids),4003,MASTER_PCIE_0),
	      "reject downstream PCIe CRM voter path instead of aliasing HLOS");
	check(qcom_icc_is_rejected(kaanapali_mc_virt_unsupported_ids,ARRAY_SIZE(kaanapali_mc_virt_unsupported_ids),4512)&&
	      !qcom_icc_has_id(kaanapali_mc_virt_downstream_ids,ARRAY_SIZE(kaanapali_mc_virt_downstream_ids),4512,SLAVE_EBI1),
	      "reject downstream PCIe CRM memory vote instead of aliasing EBI1");
	check(qcom_icc_is_rejected(kaanapali_mmss_noc_unsupported_ids,ARRAY_SIZE(kaanapali_mmss_noc_unsupported_ids),1001)&&
	      !qcom_icc_has_id(kaanapali_mmss_noc_downstream_ids,ARRAY_SIZE(kaanapali_mmss_noc_downstream_ids),1001,MASTER_CAMNOC_HF),
	      "reject downstream camera voter path instead of aliasing HLOS");
	check(qcom_icc_is_rejected(kaanapali_mmss_noc_unsupported_ids,ARRAY_SIZE(kaanapali_mmss_noc_unsupported_ids),14001)&&
	      !qcom_icc_has_id(kaanapali_mmss_noc_downstream_ids,ARRAY_SIZE(kaanapali_mmss_noc_downstream_ids),14001,MASTER_MDP),
	      "reject downstream display voter path instead of aliasing HLOS");
	check(qcom_icc_is_rejected(kaanapali_mc_virt_unsupported_ids,ARRAY_SIZE(kaanapali_mc_virt_unsupported_ids),14512)&&
	      !qcom_icc_has_id(kaanapali_mc_virt_downstream_ids,ARRAY_SIZE(kaanapali_mc_virt_downstream_ids),14512,SLAVE_EBI1),
	      "reject downstream display CRM memory vote instead of aliasing EBI1");
	check(qcom_icc_xlate_accepts(&kaanapali_canoe_pcie_anoc,53,MASTER_PCIE_0),"translate a normal downstream PCIe node");
	check(qcom_icc_xlate_accepts(&kaanapali_canoe_mc_virt,512,SLAVE_EBI1),"translate a normal downstream memory node");
	check(qcom_icc_xlate_rejects_all(&kaanapali_canoe_pcie_anoc)&&
	      qcom_icc_xlate_rejects_all(&kaanapali_canoe_mc_virt)&&
	      qcom_icc_xlate_rejects_all(&kaanapali_canoe_mmss_noc),
	      "reject every unsupported CRM and voter ID in the translator");
	check(qcom_icc_has_id(kaanapali_system_noc_downstream_ids,ARRAY_SIZE(kaanapali_system_noc_downstream_ids),553,SLAVE_SNOC_GEM_NOC_SF),"map downstream system NOC slave");
	qcom_icc_voter_fixture(&passed,&failed);
	log_info("=== Qualcomm interconnect self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_icc,"qcom-icc-rpmh","Qualcomm RPMh interconnect SoC data self test",qcom_icc_kaanapali_selftest,SELFTEST_DEFAULT);
