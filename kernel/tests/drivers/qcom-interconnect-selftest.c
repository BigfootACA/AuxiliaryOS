/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/interconnect/qcom/qcom-sm8650-data.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<limits.h>
#include<string.h>

static bool node_in_sm8650(const qcom_icc_node*node){
	for(unsigned match=0;qnoc_sm8650_of_match[match].compatible;match++){
		const qcom_icc_desc*desc=qnoc_sm8650_of_match[match].data;
		for(size_t index=0;index<desc->num_nodes;index++)
			if(desc->nodes[index]==node)return true;
	}
	return false;
}

static int qcom_interconnect_selftest(void){
	static const struct{
		const char*compatible;
		const qcom_icc_desc*desc;
		size_t nodes,bcms;
	}expected[]={
		{"qcom,sm8650-aggre1-noc",&sm8650_aggre1_noc,7,0},
		{"qcom,sm8650-aggre2-noc",&sm8650_aggre2_noc,9,1},
		{"qcom,sm8650-clk-virt",&sm8650_clk_virt,6,3},
		{"qcom,sm8650-config-noc",&sm8650_config_noc,47,1},
		{"qcom,sm8650-cnoc-main",&sm8650_cnoc_main,13,1},
		{"qcom,sm8650-gem-noc",&sm8650_gem_noc,17,2},
		{"qcom,sm8650-lpass-ag-noc",&sm8650_lpass_ag_noc,2,0},
		{"qcom,sm8650-lpass-lpiaon-noc",&sm8650_lpass_lpiaon_noc,2,1},
		{"qcom,sm8650-lpass-lpicx-noc",&sm8650_lpass_lpicx_noc,2,0},
		{"qcom,sm8650-mc-virt",&sm8650_mc_virt,2,2},
		{"qcom,sm8650-mmss-noc",&sm8650_mmss_noc,13,2},
		{"qcom,sm8650-nsp-noc",&sm8650_nsp_noc,2,1},
		{"qcom,sm8650-pcie-anoc",&sm8650_pcie_anoc,5,1},
		{"qcom,sm8650-system-noc",&sm8650_system_noc,4,3},
	};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(ARRAY_SIZE(expected)==ARRAY_SIZE(qnoc_sm8650_of_match)-1,"describe every SM8650 interconnect fabric");
	for(unsigned match=0;match<ARRAY_SIZE(expected);match++){
		const qcom_icc_desc*desc=expected[match].desc;
		check(strcmp(qnoc_sm8650_of_match[match].compatible,expected[match].compatible)==0,"preserve SM8650 interconnect match order");
		check(qnoc_sm8650_of_match[match].data==desc,"bind SM8650 interconnect match data");
		check(desc->num_nodes==expected[match].nodes&&desc->num_bcms==expected[match].bcms,"describe SM8650 interconnect topology size");
		check(!desc->downstream_ids&&!desc->num_downstream_ids,"keep mainline SM8650 interconnect IDs");
		for(size_t index=0;index<desc->num_nodes;index++){
			const qcom_icc_node*node=desc->nodes[index];
			check(node&&node->name&&*node->name&&node->channels&&node->buswidth,"validate SM8650 interconnect node");
			if(!node)continue;
			check(node->num_links<=QCOM_ICC_MAX_LINKS,"bound SM8650 interconnect links");
			for(size_t link=0;link<node->num_links;link++)
				check(node_in_sm8650(node->link_nodes[link]),"resolve SM8650 interconnect link");
		}
		for(size_t index=0;index<desc->num_bcms;index++)
			check(desc->bcms[index]&&desc->bcms[index]->name&&*desc->bcms[index]->name,"validate SM8650 interconnect BCM");
	}
	check(aggre1_noc_nodes[4]==&xm_ufs_mem,"route SM8650 UFS through A1 NoC");
	check(aggre2_noc_nodes[7]==&xm_sdc2,"route SM8650 SDC2 through A2 NoC");
	check(xm_ufs_mem.link_nodes[0]==&qns_a1noc_snoc&&qns_a1noc_snoc.link_nodes[0]==&qnm_aggre1_noc,"preserve SM8650 UFS path");
	check(chm_apps.num_links==3&&chm_apps.link_nodes[1]==&qns_llcc&&qns_llcc.link_nodes[0]==&llcc_mc,"preserve SM8650 CPU memory path");
	log_info("=== Qualcomm interconnect self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_interconnect,"qcom-interconnect","Qualcomm RPMh interconnect data self test",qcom_interconnect_selftest,SELFTEST_DEFAULT);
