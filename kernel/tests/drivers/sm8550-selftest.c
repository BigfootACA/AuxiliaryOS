/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include"../../drivers/soc/clock/qcom/qcom-gcc/qcom-gcc-sm8550-ids.h"
#include"../../drivers/soc/clock/qcom/qcom-rpmh-clock/rpmh-clock.h"
#include"../../drivers/soc/interconnect/qcom/icc-rpmh/icc-rpmh.h"
#include"../../drivers/soc/interconnect/qcom/sm8550-ids.h"
#include"../../drivers/connections/pinctrl/qcom/qcom-msm.h"
#include<kernel/soc/qcom/icc-rpmh.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

extern const of_match*sm8550_icc_of_match(void);
extern const of_match*sm8750_icc_of_match(void);

static int sm8550_downstream_fixture(uint64_t*storage,size_t size,bool v2,int*gcc,int*tlmm){
	int root,node;
	if(fdt_create_empty_tree(storage,size)||(root=of_path_offset(storage,"/"))<0)return EIO;
	if((node=fdt_add_subnode(storage,root,"gcc"))<0||
		fdt_setprop_string(storage,node,"compatible",v2?"qcom,kalama-gcc-v2":"qcom,kalama-gcc"))return EIO;
	if((node=fdt_add_subnode(storage,root,"tlmm"))<0||
		fdt_setprop_string(storage,node,"compatible",v2?"qcom,kalama-pinctrl-v2":"qcom,kalama-pinctrl"))return EIO;
	if((*gcc=of_path_offset(storage,"/gcc"))<0||(*tlmm=of_path_offset(storage,"/tlmm"))<0)return EIO;
	return 0;
}

static const qcom_gcc_binding*sm8550_gcc_binding(const char*compatible){
	for(unsigned i=0;i<qcom_gcc_sm8550_profiles.num_bindings;i++)
		if(!strcmp(qcom_gcc_sm8550_profiles.bindings[i].compatible,compatible))
			return &qcom_gcc_sm8550_profiles.bindings[i];
	return NULL;
}

static uint32_t sm8550_sdcc2_rate(const qcom_gcc_profile*profile){
	const qcom_gcc_clock_desc*desc;
	if(!profile)return 0;
	desc=&profile->clocks[GCC_SDCC2_APPS_CLK_SRC];
	return profile->rates[desc->rate_start+desc->rate_count-1].rate;
}

static unsigned sm8550_wake_irq(const struct msm_pinctrl_soc_data*soc,unsigned gpio){
	for(unsigned i=0;soc&&i<soc->nwakeirq_map;i++)
		if(soc->wakeirq_map[i].gpio==gpio)return soc->wakeirq_map[i].wakeirq;
	return UINT_MAX;
}

static qcom_icc_node*sm8550_icc_mapped_node(const qcom_icc_desc*desc,uint16_t id){
	size_t low=0,high;
	uint16_t node;
	if(!desc||!desc->downstream_ids)return NULL;
	high=desc->num_downstream_ids;
	while(low<high){
		size_t middle=low+(high-low)/2;
		if(desc->downstream_ids[middle].id<id)low=middle+1;
		else high=middle;
	}
	if(low>=desc->num_downstream_ids||desc->downstream_ids[low].id!=id)return NULL;
	node=desc->downstream_ids[low].node;
	return node<desc->num_nodes?desc->nodes[node]:NULL;
}

static qcom_icc_bcm*sm8550_icc_bcm(const qcom_icc_desc*desc,const char*name){
	for(size_t i=0;desc&&i<desc->num_bcms;i++)if(desc->bcms[i]&&
		!strcmp(desc->bcms[i]->name,name))return desc->bcms[i];
	return NULL;
}

static bool sm8550_icc_bcm_has(const qcom_icc_bcm*bcm,const qcom_icc_node*node){
	for(size_t i=0;bcm&&i<bcm->num_nodes;i++)if(bcm->nodes[i]==node)return true;
	return false;
}

static int sm8550_icc_xlate_node(const qcom_icc_desc*desc,uint16_t id,const qcom_icc_node**node){
	qcom_icc_provider qp;
	icc_provider provider;
	icc_endpoint endpoint={0};
	uint32_t arg=id;
	int r;
	if(!desc)return EINVAL;
	qp=(qcom_icc_provider){.desc=desc};
	provider=(icc_provider){
		.cells=1,.nodes=(void**)desc->nodes,.num_nodes=desc->num_nodes,.data=&qp,
	};
	if((r=qcom_icc_xlate(&provider,&arg,1,&endpoint)))return r;
	if(node)*node=endpoint.node;
	return 0;
}

typedef struct{
	uint64_t vote_x[QCOM_ICC_NUM_BUCKETS];
	uint64_t vote_y[QCOM_ICC_NUM_BUCKETS];
	bcm_voter*voter;
	uint32_t addr;
	uint8_t voter_idx;
	bool initialized;
	bool dirty;
}sm8550_acv_state;

typedef struct{
	uint64_t sum_avg[QCOM_ICC_NUM_BUCKETS];
	uint64_t max_peak[QCOM_ICC_NUM_BUCKETS];
	qcom_icc_bcm*bcms[QCOM_ICC_MAX_BCM_PER_NODE];
	size_t num_bcms;
	bool perf_mode[QCOM_ICC_NUM_BUCKETS];
	bool boot_hold;
}sm8550_node_state;

static void sm8550_acv_snapshot(const qcom_icc_bcm*bcm,sm8550_acv_state*state){
	memzero(state,sizeof(*state));
	if(!bcm)return;
	state->addr=bcm->addr;
	state->voter=bcm->voter;
	state->voter_idx=bcm->voter_idx;
	state->initialized=bcm->initialized;
	state->dirty=bcm->dirty;
	memcpy(state->vote_x,bcm->vote_x,sizeof(state->vote_x));
	memcpy(state->vote_y,bcm->vote_y,sizeof(state->vote_y));
}

static void sm8550_node_snapshot(const qcom_icc_node*node,sm8550_node_state*state){
	memzero(state,sizeof(*state));
	if(!node)return;
	state->num_bcms=node->num_bcms;
	state->boot_hold=node->boot_hold;
	memcpy(state->sum_avg,node->sum_avg,sizeof(state->sum_avg));
	memcpy(state->max_peak,node->max_peak,sizeof(state->max_peak));
	memcpy(state->perf_mode,node->perf_mode,sizeof(state->perf_mode));
	memcpy(state->bcms,node->bcms,sizeof(state->bcms));
}

static void sm8550_icc_perf_fixture(
	const qcom_icc_bcm*live_acv,const qcom_icc_node*live_ebi,
	unsigned*passed,unsigned*failed
){
	sm8550_acv_state acv_before,acv_after;
	sm8550_node_state ebi_before,ebi_after;
	#define check(c,w) do{ \
		if(c)(*passed)++; \
		else{(*failed)++;log_error("FAIL: %s",w);} \
	}while(0)
	qcom_icc_node*node=zalloc(sizeof(*node));
	qcom_icc_bcm*bcm=zalloc(sizeof(*bcm)+sizeof(qcom_icc_node*));
	if(!node||!bcm){
		(*failed)++;
		log_error("FAIL: allocate the ACV aggregation fixture");
		free(bcm);
		free(node);
		return;
	}
	node->name="perf-mode";
	node->channels=1;
	node->buswidth=1;
	node->num_bcms=1;
	node->bcms[0]=bcm;
	bcm->name="ACV";
	bcm->enable_mask=0x8;
	bcm->perf_mode_mask=0x2;
	bcm->initialized=true;
	bcm->num_nodes=1;
	bcm->nodes[0]=node;
	qcom_icc_node*desc_nodes[]={node};
	qcom_icc_desc desc={.nodes=desc_nodes,.num_nodes=1};
	qcom_icc_provider provider={.desc=&desc};
	qcom_icc_node*request_nodes[]={node};
	qcom_icc_request request={.nodes=request_nodes,.num_nodes=1};
	qcom_icc_request*requests=&request;
	sm8550_acv_snapshot(live_acv,&acv_before);
	sm8550_node_snapshot(live_ebi,&ebi_before);
	request.average=100;
	request.peak=200;
	request.tag=QCOM_ICC_TAG_AMC|QCOM_ICC_TAG_PERF_MODE;
	qcom_aggregate(&provider,requests);
	check(node->sum_avg[QCOM_ICC_BUCKET_AMC]==100U&&
		node->max_peak[QCOM_ICC_BUCKET_AMC]==200U&&
		node->perf_mode[QCOM_ICC_BUCKET_AMC],"aggregate a nonzero perf-mode request");
	check(!node->sum_avg[QCOM_ICC_BUCKET_WAKE]&&!node->sum_avg[QCOM_ICC_BUCKET_SLEEP]&&
		!node->perf_mode[QCOM_ICC_BUCKET_WAKE]&&!node->perf_mode[QCOM_ICC_BUCKET_SLEEP],
		"select the perf-mode AMC bucket only");
	check(qcom_icc_bcm_calculate(bcm)==0&&
		bcm->vote_y[QCOM_ICC_BUCKET_AMC]==(bcm->enable_mask|bcm->perf_mode_mask)&&
		!bcm->vote_y[QCOM_ICC_BUCKET_WAKE]&&!bcm->vote_y[QCOM_ICC_BUCKET_SLEEP],
		"vote the perf-mode ACV bit");
	request.average=50;
	request.peak=60;
	request.tag=QCOM_ICC_TAG_WAKE;
	qcom_aggregate(&provider,requests);
	check(node->sum_avg[QCOM_ICC_BUCKET_WAKE]==50U&&
		node->max_peak[QCOM_ICC_BUCKET_WAKE]==60U&&
		!node->perf_mode[QCOM_ICC_BUCKET_AMC]&&
		!node->perf_mode[QCOM_ICC_BUCKET_WAKE]&&
		!node->perf_mode[QCOM_ICC_BUCKET_SLEEP],"replace perf mode with an ordinary request");
	check(qcom_icc_bcm_calculate(bcm)==0&&
		bcm->vote_y[QCOM_ICC_BUCKET_WAKE]==bcm->enable_mask&&
		!bcm->vote_y[QCOM_ICC_BUCKET_AMC]&&!bcm->vote_y[QCOM_ICC_BUCKET_SLEEP],
		"clear the ACV performance bit on replacement");
	request.average=0;
	request.peak=0;
	request.tag=QCOM_ICC_TAG_SLEEP|QCOM_ICC_TAG_PERF_MODE;
	qcom_aggregate(&provider,requests);
	check(!node->sum_avg[QCOM_ICC_BUCKET_AMC]&&!node->sum_avg[QCOM_ICC_BUCKET_WAKE]&&
		!node->sum_avg[QCOM_ICC_BUCKET_SLEEP]&&!node->max_peak[QCOM_ICC_BUCKET_AMC]&&
		!node->max_peak[QCOM_ICC_BUCKET_WAKE]&&!node->max_peak[QCOM_ICC_BUCKET_SLEEP]&&
		!node->perf_mode[QCOM_ICC_BUCKET_AMC]&&!node->perf_mode[QCOM_ICC_BUCKET_WAKE]&&
		!node->perf_mode[QCOM_ICC_BUCKET_SLEEP],"drop perf mode from a zero-bandwidth request");
	check(qcom_icc_bcm_calculate(bcm)==0&&!bcm->vote_y[QCOM_ICC_BUCKET_AMC]&&
		!bcm->vote_y[QCOM_ICC_BUCKET_WAKE]&&!bcm->vote_y[QCOM_ICC_BUCKET_SLEEP],
		"clear the ACV vote for zero bandwidth");
	request.average=70;
	request.peak=80;
	request.tag=QCOM_ICC_TAG_SLEEP|QCOM_ICC_TAG_PERF_MODE;
	qcom_aggregate(&provider,requests);
	check(node->sum_avg[QCOM_ICC_BUCKET_SLEEP]==70U&&
		node->perf_mode[QCOM_ICC_BUCKET_SLEEP]&&
		!node->perf_mode[QCOM_ICC_BUCKET_AMC]&&!node->perf_mode[QCOM_ICC_BUCKET_WAKE],
		"select the perf-mode sleep bucket");
	check(qcom_icc_bcm_calculate(bcm)==0&&
		bcm->vote_y[QCOM_ICC_BUCKET_SLEEP]==(bcm->enable_mask|bcm->perf_mode_mask)&&
		!bcm->vote_y[QCOM_ICC_BUCKET_AMC]&&!bcm->vote_y[QCOM_ICC_BUCKET_WAKE],
		"vote the perf-mode sleep bucket");
	requests=NULL;
	qcom_aggregate(&provider,requests);
	check(!node->sum_avg[QCOM_ICC_BUCKET_AMC]&&!node->sum_avg[QCOM_ICC_BUCKET_WAKE]&&
		!node->sum_avg[QCOM_ICC_BUCKET_SLEEP]&&!node->perf_mode[QCOM_ICC_BUCKET_AMC]&&
		!node->perf_mode[QCOM_ICC_BUCKET_WAKE]&&!node->perf_mode[QCOM_ICC_BUCKET_SLEEP],
		"clear a released perf-mode request");
	check(qcom_icc_bcm_calculate(bcm)==0&&!bcm->vote_y[QCOM_ICC_BUCKET_AMC]&&
		!bcm->vote_y[QCOM_ICC_BUCKET_WAKE]&&!bcm->vote_y[QCOM_ICC_BUCKET_SLEEP],
		"clear the ACV vote after request release");
	sm8550_acv_snapshot(live_acv,&acv_after);
	sm8550_node_snapshot(live_ebi,&ebi_after);
	check(!memcmp(&acv_before,&acv_after,sizeof(acv_before))&&
		!memcmp(&ebi_before,&ebi_after,sizeof(ebi_before)),
		"keep the live ACV and EBI state untouched");
	free(bcm);
	free(node);
	#undef check
}

static void sm8550_icc_selftest(unsigned*passed,unsigned*failed){
	const of_match*match=sm8550_icc_of_match();
	const qcom_icc_desc*gem=NULL,*mc=NULL,*mmss=NULL,*it;
	const qcom_icc_desc*gem_down=NULL,*mc_down=NULL,*mmss_down=NULL;
	const qcom_icc_desc*cfg=NULL,*cfg_down=NULL,*cnoc_main_down=NULL;
	const qcom_icc_desc*aggre1_down=NULL,*pcie_down=NULL;
	#define check(c,w) do{ \
		if(c)(*passed)++; \
		else{(*failed)++;log_error("FAIL: %s",w);} \
	}while(0)
	for(const of_match*m=match;m&&m->compatible;m++){
		it=m->data;
		if(!it)continue;
		if(!strcmp(m->compatible,"qcom,sm8550-gem-noc"))gem=it;
		if(!strcmp(m->compatible,"qcom,sm8550-mc-virt"))mc=it;
		if(!strcmp(m->compatible,"qcom,sm8550-mmss-noc"))mmss=it;
		if(!strcmp(m->compatible,"qcom,sm8550-config-noc"))cfg=it;
		if(!strcmp(m->compatible,"qcom,kalama-gem_noc"))gem_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-aggre1_noc"))aggre1_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-mc_virt"))mc_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-mmss_noc"))mmss_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-cnoc_cfg"))cfg_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-cnoc_main"))cnoc_main_down=it;
		if(!strcmp(m->compatible,"qcom,kalama-pcie_anoc"))pcie_down=it;
	}
	check(gem&&gem->num_nodes==15U&&gem->num_bcms==2U&&!gem->num_voters,"keep the mainline gem NOC profile");
	check(mc&&mc->num_nodes==2U&&mc->num_bcms==2U&&!mc->num_voters,"keep the mainline memory controller profile");
	check(mmss&&mmss->num_nodes==13U&&mmss->num_bcms==2U&&!mmss->num_voters,"keep the mainline multimedia NOC profile");
	check(gem_down&&gem_down->num_nodes==30U&&gem_down->num_bcms==10U&&
		gem_down->num_voters==5U,"describe downstream gem NOC extensions");
	check(mc_down&&mc_down->num_nodes==10U&&mc_down->num_bcms==10U&&
		mc_down->num_voters==5U,"describe downstream memory controller extensions");
	check(mmss_down&&mmss_down->num_nodes==30U&&mmss_down->num_bcms==9U&&
		mmss_down->num_voters==5U,"describe downstream multimedia NOC extensions");
	const qcom_icc_bcm*cn0=sm8550_icc_bcm(cfg,"CN0");
	const qcom_icc_bcm*cn1=sm8550_icc_bcm(cfg,"CN1");
	const qcom_icc_bcm*cn0_down=sm8550_icc_bcm(cfg_down,"CN0");
	const qcom_icc_bcm*cn1_down=sm8550_icc_bcm(cfg_down,"CN1");
	check(cn0&&cn0->num_nodes==54U&&cn1&&cn1->num_nodes==1U,"keep the mainline config NOC split");
	check(cn0_down&&cn0_down->num_nodes==51U&&cn1_down&&cn1_down->num_nodes==4U,"keep the downstream config NOC split");
	check(cfg&&!cfg->num_voters&&cn0&&sm8550_icc_bcm_has(cn0,cfg->nodes[SLAVE_I2C])&&
		!sm8550_icc_bcm_has(cn1,cfg->nodes[SLAVE_I2C]),"keep mainline I2C votes in CN0");
	check(cfg_down&&!cfg_down->num_voters&&cn1_down&&
		sm8550_icc_bcm_has(cn1_down,cfg_down->nodes[SLAVE_I2C])&&
		sm8550_icc_bcm_has(cn1_down,cfg_down->nodes[SLAVE_QUP_1])&&
		sm8550_icc_bcm_has(cn1_down,cfg_down->nodes[SLAVE_QUP_2])&&
		!sm8550_icc_bcm_has(cn0_down,cfg_down->nodes[SLAVE_I2C]),"keep downstream QUP votes in CN1");
	check(cnoc_main_down&&!cnoc_main_down->num_voters&&cnoc_main_down->num_bcms==1U&&
		cnoc_main_down->bcms[0]==cn0_down,"share downstream CN0 across control NOCs");
	qcom_icc_bcm*acv=sm8550_icc_bcm(mc_down,"ACV");
	qcom_icc_node*ebi_node=mc_down?mc_down->nodes[SLAVE_EBI1]:NULL;
	check(qcom_icc_tag_valid(QCOM_ICC_TAG_PERF_MODE|QCOM_ICC_TAG_AMC)&&
		!qcom_icc_tag_valid(BIT(4)),"accept only the perf mode request tag");
	check(acv&&ebi_node,"resolve the downstream ACV path");
	sm8550_icc_perf_fixture(acv,ebi_node,passed,failed);
	size_t id_count=0;
	for(const of_match*m=match;m&&m->compatible;m++){
		it=m->data;
		if(!it||!it->downstream_ids)continue;
		for(size_t i=0;i<it->num_downstream_ids;i++){
			size_t owners=0;
			if(i)check(it->downstream_ids[i-1].id<it->downstream_ids[i].id,"sort downstream IDs");
			check(it->downstream_ids[i].node<it->num_nodes&&
				it->nodes[it->downstream_ids[i].node],"bound downstream node indexes");
			for(const of_match*n=match;n&&n->compatible;n++)
				if(sm8550_icc_mapped_node(n->data,it->downstream_ids[i].id))owners++;
			check(owners==1U,"map a downstream ID to one fabric node");
			id_count++;
		}
	}
	check(id_count==165U,"describe every downstream node ID");
	check(gem&&!gem->downstream_ids,"keep mainline providers on local one-cell IDs");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,6)==NULL,"reject the QSPI ID on the gem fabric");
	check(aggre1_down&&sm8550_icc_mapped_node(aggre1_down,6)==aggre1_down->nodes[MASTER_QSPI_0],"accept the QSPI ID on aggre1");
	check(aggre1_down&&sm8550_icc_mapped_node(aggre1_down,0)==NULL,"reject the GPU TCU ID on aggre1");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,0)==gem_down->nodes[MASTER_GPU_TCU],"accept the GPU TCU ID on gem");
	const qcom_icc_node*pcie_node=NULL;
	check(gem_down&&sm8550_icc_xlate_node(gem_down,565,&pcie_node)==0&&
		pcie_node==gem_down->nodes[SLAVE_MEM_NOC_PCIE_SNOC],"translate downstream 565 through gem");
	check(pcie_down&&sm8550_icc_xlate_node(pcie_down,566,&pcie_node)==0&&
		pcie_node==pcie_down->nodes[SLAVE_ANOC_PCIE_GEM_NOC],"translate downstream 566 through PCIe");
	check(gem_down&&sm8550_icc_xlate_node(gem_down,566,NULL)==ENOENT,"reject downstream 566 on gem");
	check(pcie_down&&sm8550_icc_xlate_node(pcie_down,565,NULL)==ENOENT,"reject downstream 565 on PCIe");
	for(const of_match*m=match;m&&m->compatible;m++){
		it=m->data;
		if(!it)continue;
		check(it->num_voters<=QCOM_ICC_MAX_VOTERS,"keep voter count in range");
		check(!it->num_voters||it->voters,"provide voter names");
		check(!it->num_voters||(it->num_voters==5U&&
			!strcmp(it->voters[1],"disp")),"map downstream display voter");
		for(size_t i=0;i<it->num_bcms;i++)if(it->bcms[i])
			check(it->bcms[i]->voter_idx<(it->num_voters?:1),"keep BCM voter in range");
		for(size_t i=0;i<it->num_nodes;i++){
			qcom_icc_node*node=it->nodes[i];
			if(!node)continue;
			check(node->num_links<=QCOM_ICC_MAX_LINKS,"keep node link count in range");
			for(size_t j=0;j<node->num_links;j++){
				bool found=false;
				for(const of_match*n=match;n&&n->compatible&&!found;n++){
					const qcom_icc_desc*other=n->data;
					for(size_t k=0;other&&k<other->num_nodes&&!found;k++)
						found=other->nodes[k]==node->link_nodes[j];
				}
				check(found,"link to a described fabric node");
			}
		}
	}
	check(gem_down&&gem_down->nodes[MASTER_MNOC_HF_MEM_NOC_DISP]&&
		!strcmp(gem_down->nodes[MASTER_MNOC_HF_MEM_NOC_DISP]->name,"qnm_mnoc_hf_disp"),"map display gem node");
	check(mc_down&&mc_down->nodes[SLAVE_EBI1_DISP]&&
		!strcmp(mc_down->nodes[SLAVE_EBI1_DISP]->name,"ebi_disp"),"map display memory slave");
	check(mmss_down&&mmss_down->nodes[SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_2]&&
		!strcmp(mmss_down->nodes[SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_2]->name,"qns_mem_noc_sf_cam_ife_2"),"map camera multimedia slave");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,555)==gem_down->nodes[SLAVE_GEM_NOC_CNOC],"map downstream gem control slave");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,558)==gem_down->nodes[SLAVE_LLCC],"map downstream LLCC slave");
	check(mc_down&&sm8550_icc_mapped_node(mc_down,1000)==mc_down->nodes[MASTER_LLCC_DISP],"map display memory master");
	check(mmss_down&&sm8550_icc_mapped_node(mmss_down,1001)==mmss_down->nodes[MASTER_MDP_DISP],"map display multimedia master");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,1002)==gem_down->nodes[MASTER_MNOC_HF_MEM_NOC_DISP],"map display fabric master");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,1003)==gem_down->nodes[MASTER_ANOC_PCIE_GEM_NOC_DISP],"map display PCIe master");
	check(mc_down&&sm8550_icc_mapped_node(mc_down,1512)==mc_down->nodes[SLAVE_EBI1_DISP],"map display memory slave");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,1513)==gem_down->nodes[SLAVE_LLCC_DISP],"map display LLCC slave");
	check(mmss_down&&sm8550_icc_mapped_node(mmss_down,1514)==mmss_down->nodes[SLAVE_MNOC_HF_MEM_NOC_DISP],"map display multimedia slave");
	check(mc_down&&sm8550_icc_mapped_node(mc_down,2000)==mc_down->nodes[MASTER_LLCC_CAM_IFE_0],"map camera memory master");
	check(mmss_down&&sm8550_icc_mapped_node(mmss_down,2001)==mmss_down->nodes[MASTER_CAMNOC_HF_CAM_IFE_0],"map camera multimedia master");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,2006)==gem_down->nodes[MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_0],"map camera PCIe master");
	check(mc_down&&sm8550_icc_mapped_node(mc_down,2512)==mc_down->nodes[SLAVE_EBI1_CAM_IFE_0],"map camera memory slave");
	check(gem_down&&sm8550_icc_mapped_node(gem_down,2513)==gem_down->nodes[SLAVE_LLCC_CAM_IFE_0],"map camera LLCC slave");
	check(mmss_down&&sm8550_icc_mapped_node(mmss_down,2514)==mmss_down->nodes[SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_0],"map camera multimedia slave");
	const of_match*sm8750=sm8750_icc_of_match();
	const qcom_icc_desc*sm8750_gem=NULL,*sm8750_mc=NULL,*sm8750_aggre1=NULL;
	for(const of_match*m=sm8750;m&&m->compatible;m++)
		if(!strcmp(m->compatible,"qcom,sm8750-gem-noc"))sm8750_gem=m->data;
		else if(!strcmp(m->compatible,"qcom,sm8750-mc-virt"))sm8750_mc=m->data;
		else if(!strcmp(m->compatible,"qcom,sm8750-aggre1-noc"))sm8750_aggre1=m->data;
	check(sm8750_gem&&sm8750_gem->num_nodes==17U&&sm8750_gem->num_bcms==3U,
		"keep the SM8750 gem NOC profile");
	check(sm8750_mc&&sm8750_mc->nodes[MASTER_LLCC]&&
		!strcmp(sm8750_mc->nodes[MASTER_LLCC]->name,"llcc_mc"),
		"keep the SM8750 memory controller node");
	check(sm8750_gem&&sm8750_aggre1&&sm8750_gem->downstream_ids&&
		sm8750_gem->num_downstream_ids==120U&&
		sm8750_gem->downstream_ids==sm8750_aggre1->downstream_ids&&
		sm8550_icc_mapped_node(sm8750_aggre1,5)==sm8750_aggre1->nodes[MASTER_QSPI_0]&&
		sm8550_icc_mapped_node(sm8750_gem,0)==sm8750_gem->nodes[MASTER_GPU_TCU],
		"keep the SM8750 binding-wide downstream ID table");
	#undef check
}

static int sm8550_selftest(void){
	const qcom_gcc_profile*profile=qcom_gcc_find_profile(&qcom_gcc_sm8550_profiles,"qcom,sm8550-gcc");
	const qcom_gcc_binding*base_binding=sm8550_gcc_binding("qcom,kalama-gcc");
	const qcom_gcc_binding*v2_binding=sm8550_gcc_binding("qcom,kalama-gcc-v2");
	const qcom_gcc_profile_group*disp_downstream=&qcom_gcc_display_sm8550_profiles;
	const qcom_gcc_profile*disp=qcom_gcc_find_profile(disp_downstream,"qcom,sm8550-dispcc");
	const rpmh_clock_profile*rpmh=NULL;
	const rpmh_clock_profile*sm8750_rpmh=NULL;
	qcom_gcc_data data={0};
	qcom_gcc_clock clock={0};
	qcom_gcc_bank bank={0};
	reset_controller resets={.private=&data};
	uint64_t fixture_storage[64];
	uint8_t*regs;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c)passed++; \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	if(!profile)return ENOENT;
	check(base_binding&&base_binding->profile&&sm8550_sdcc2_rate(base_binding->profile)==148000000,
		"select the base downstream GCC SDCC2 rate");
	check(v2_binding&&v2_binding->profile&&sm8550_sdcc2_rate(v2_binding->profile)==202000000,
		"select the v2 downstream GCC SDCC2 rate");
	for(unsigned v2=0;v2<2;v2++){
		const driver*gcc_driver,*pinctrl_driver;
		of_match*gcc_match=NULL,*pinctrl_match=NULL;
		int gcc_node=-1,tlmm_node=-1;
		check(sm8550_downstream_fixture(fixture_storage,sizeof(fixture_storage),v2,&gcc_node,&tlmm_node)==0,
			"build a downstream GCC and pinctrl fixture");
		gcc_driver=driver_find_by_node(fixture_storage,gcc_node,&gcc_match);
		pinctrl_driver=driver_find_by_node(fixture_storage,tlmm_node,&pinctrl_match);
		check(gcc_driver==driver_find_by_id("qcom-gcc"),"resolve the Qualcomm GCC driver");
		check(gcc_match&&!strcmp(gcc_match->compatible,v2?"qcom,kalama-gcc-v2":"qcom,kalama-gcc"),
			v2?"bind the v2 downstream GCC node":"bind the base downstream GCC node");
		check(gcc_match&&gcc_match->data==&qcom_gcc_sm8550_profiles,"select the SM8550 GCC match data");
		check(pinctrl_driver&&pinctrl_driver==driver_find_by_id("qcom-msm-pinctrl")&&pinctrl_match&&
			pinctrl_match->data==(v2?&qcom_sm8550_downstream_pinctrl_v2:&qcom_sm8550_downstream_pinctrl),
			v2?"bind the v2 downstream pinctrl node":"bind the base downstream pinctrl node");
	}
	check(sm8550_wake_irq(&qcom_sm8550_downstream_pinctrl,31)==111&&
		sm8550_wake_irq(&qcom_sm8550_downstream_pinctrl,89)==88,
		"route base downstream GPIO wakeups to the base PDC map");
	check(sm8550_wake_irq(&qcom_sm8550_downstream_pinctrl_v2,31)==88&&
		sm8550_wake_irq(&qcom_sm8550_downstream_pinctrl_v2,89)==111,
		"route v2 downstream GPIO wakeups to the v2 PDC map");
	if(!(regs=zalloc(0x1f4200)))return ENOMEM;
	bank=(qcom_gcc_bank){.base=regs,.size=0x1f4200};
	data.profile=profile;
	data.banks=&bank;
	data.num_banks=1;
	check(qcom_gcc_validate(&data)==0,"validate SM8550 clock, rate, reset and GDSC resource ranges");
	bank.size=0x10000;
	check(qcom_gcc_validate(&data)!=0,"reject a truncated GCC register window");
	bank.size=0x1f4200;
	clock.owner=&data;
	clock.desc=&profile->clocks[GCC_GPLL0];
	clock.hw=(clk_hw){.private=&clock,.ops=qcom_clock_ops(QCOM_CLK_PLL)};
	mmio_write32(regs+0x10,0x4444001f);
	mmio_write32(regs+0x14,0x4000);
	check(clock.hw.ops->recalc_rate(&clock.hw,19200000)==600000000,"exclude Lucid OLE calibration fields from the PLL rate");
	mmio_write32(regs,BIT(31));
	mmio_write32(regs+0x18,BIT(25));
	mmio_write32(regs+0x52018,BIT(4));
	check(clock.hw.ops->enable(&clock.hw)==0,"enable the Lucid OLE user vote");
	check(mmio_read32(regs+0x52018)==(BIT(4)|BIT(0)),"preserve another PLL vote during enable");
	clock.hw.ops->disable(&clock.hw);
	check(mmio_read32(regs+0x52018)==BIT(4),"remove only the requested PLL vote");
	mmio_write32(regs+0x39000,BIT(7));
	check(qcom_reset_ops.assert_reset(&resets,GCC_USB30_PRIM_BCR)==0,"assert USB reset using the shared mainline and downstream ID");
	check(mmio_read32(regs+0x39000)==(BIT(7)|BIT(0)),"preserve unrelated reset register bits");
	check(qcom_reset_ops.deassert_reset(&resets,GCC_USB30_PRIM_BCR)==0,"deassert USB reset");
	check(mmio_read32(regs+0x39000)==BIT(7),"restore the USB reset bit without clearing other bits");
	check(qcom_reset_ops.assert_reset(&resets,profile->num_resets)==EINVAL,"reject a reset ID outside the controller");
	if(disp){
		qcom_gcc_clock pll={.owner=&data,.desc=&disp->clocks[75]};
		uint32_t mode;
		data.profile=disp;
		check(qcom_gcc_validate(&data)==0,"validate SM8550 DISPCC clock and power-domain resources");
		check(disp->num_clocks==81U&&disp->num_parents==143U&&disp->num_rates==32U,"match the SM8550 DISPCC binding size");
		check(disp->clocks[62].reg==0x80d8U&&disp->clocks[62].rate_start==18U&&disp->clocks[62].rate_count==9U,"describe the shared MDP RCG");
		check(disp->rates[26].rate==514000000U&&disp->rates[26].source==1U&&disp->rates[26].hid==5U,"keep the 514 MHz MDP rate");
		check(disp->clocks[79].name==NULL&&disp->clocks[80].reg==0xe03cU,"leave the XO branch slot absent and describe XO source");
		check(disp->resets[2].reg==0xc000U&&disp->gdscs[0].gdscr==0x9000U&&disp->gdscs[1].gdscr==0xb000U,"map DISPCC resets and power domains");
		check(disp->pll_configs[0].type==QCOM_PLL_TYPE_LUCID_OLE&&disp->pll_configs[1].offset==0x1000U,"configure both display PLLs");
		check((disp->clocks[75].flags&QCOM_CLK_PLL_RESET)&&(disp->clocks[76].flags&QCOM_CLK_PLL_RESET),"reset display PLLs on disable");
		memzero(regs,0x2000);
		check(qcom_gcc_configure_pll(&data,&disp->pll_configs[0])==0,"configure the first display PLL");
		check(mmio_read32(regs+0x10)==0x4444000dU,"program both OLE calibration fields at init");
		check(mmio_read32(regs)==QCOM_PLL_RESET_N&&mmio_read32(regs+0x04)==QCOM_PLL_STANDBY,"leave the configured display PLL in standby");
		check(qcom_gcc_configure_pll(&data,&disp->pll_configs[1])==0,"configure the second display PLL");
		check(mmio_read32(regs+0x1010)==0x4444001fU,"program calibration on the second display PLL");
		check(mmio_read32(regs+0x1000)==QCOM_PLL_RESET_N&&mmio_read32(regs+0x1004)==QCOM_PLL_STANDBY,"leave the second display PLL in standby");
		pll.hw=(clk_hw){.private=&pll,.ops=qcom_clock_ops(QCOM_CLK_PLL)};
		memzero(regs,0x2000);
		mmio_write32(regs+0x10,0x4444000dU);
		mmio_write32(regs,QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET|QCOM_PLL_5LPE_LATCH_ACK);
		mmio_write32(regs+0x04,QCOM_PLL_RUN);
		check(pll.hw.ops->set_rate(&pll.hw,600000000,19200000)==0,"latch an enabled OLE PLL rate");
		check(mmio_read32(regs+0x10)==0x4444001fU&&mmio_read32(regs+0x14)==0x4000U,"keep OLE calibration while changing rate");
		check(!(mmio_read32(regs)&QCOM_PLL_5LPE_LATCH_INPUT)&&(mmio_read32(regs)&QCOM_PLL_5LPE_LATCH_ACK),"release the OLE rate latch after acknowledge");
		mmio_write32(regs+0x10,0x4444000dU);
		mmio_write32(regs+0x14,0);
		mmio_write32(regs,QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET|QCOM_PLL_5LPE_LATCH_ACK);
		check(pll.hw.ops->set_rate(&pll.hw,600000000,19200000)==0,"latch a reset-deasserted idle OLE PLL");
		check(mmio_read32(regs+0x10)==0x4444001fU&&!(mmio_read32(regs)&QCOM_PLL_5LPE_LATCH_INPUT),"latch an idle OLE PLL without losing calibration");
		mmio_write32(regs+0x10,0x4444000dU);
		mmio_write32(regs+0x14,0);
		mmio_write32(regs,QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET);
		check(pll.hw.ops->set_rate(&pll.hw,600000000,19200000)==EIO,"reject a missing OLE latch acknowledge");
		check(mmio_read32(regs+0x10)==0x4444000dU&&mmio_read32(regs+0x14)==0,"roll back an unacknowledged OLE rate");
		mmio_write32(regs,QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET);
		mmio_write32(regs+0x04,QCOM_PLL_RUN);
		mmio_write32(regs+0x20,0x7U);
		pll.hw.ops->disable(&pll.hw);
		check(!(mmio_read32(regs)&(QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N))&&mmio_read32(regs+0x04)==QCOM_PLL_STANDBY,"reset a display PLL when disabled");
		pll.desc=&profile->clocks[GCC_GPLL0];
		mmio_write32(regs+profile->clocks[GCC_GPLL0].reg,QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET);
		mmio_write32(regs+profile->clocks[GCC_GPLL0].reg+0x04,QCOM_PLL_RUN);
		mmio_write32(regs+profile->clocks[GCC_GPLL0].reg+0x20,0);
		pll.hw.ops->disable(&pll.hw);
		check(!(mmio_read32(regs+profile->clocks[GCC_GPLL0].reg)&QCOM_PLL_OUTCTRL)&&
			(mmio_read32(regs+profile->clocks[GCC_GPLL0].reg)&QCOM_PLL_RESET_N),"keep non-reset OLE PLL behavior");
		pll.desc=&disp->clocks[75];
		mode=QCOM_PLL_TAYCAN_PCAL_NEEDED|QCOM_PLL_LOCK_DET;
		mmio_write32(regs,mode);
		mmio_write32(regs+0x04,QCOM_PLL_STANDBY);
		mmio_write32(regs+0x20,0);
		check(pll.hw.ops->prepare(&pll.hw)==0,"finish display PLL calibration");
		check(!(mmio_read32(regs)&QCOM_PLL_RESET_N),"reset a display PLL after calibration");
	}else{
		failed++;
		log_error("FAIL: resolve the SM8550 DISPCC profile");
	}
	check(disp_downstream&&disp_downstream->count==1U&&disp_downstream->num_bindings==2U,"describe the downstream display bindings");
	if(disp_downstream&&disp_downstream->num_bindings){
		const qcom_gcc_binding*binding=NULL;
		for(unsigned i=0;i<disp_downstream->num_bindings;i++)
			if(!strcmp(disp_downstream->bindings[i].compatible,"qcom,kalama-dispcc"))
				binding=&disp_downstream->bindings[i];
		check(disp_downstream->bindings[0].compatible&&
			!strcmp(disp_downstream->bindings[0].compatible,"qcom,sm8550-dispcc")&&
			disp_downstream->bindings[0].profile==disp,"map the mainline display compatible to SM8550");
		check(binding&&binding->profile==disp,"map the downstream display compatible to SM8550");
		check(binding&&binding->num_input_names==16U&&strcmp(binding->input_names[2],"iface")==0&&strcmp(binding->input_names[3],"sleep_clk")==0,"map iface and sleep inputs by downstream name");
	}
	check(qcom_gcc_find_profile(&qcom_gcc_display_profiles,"qcom,sm8750-dispcc")!=NULL,"preserve the SM8750 display profile");
	for(const of_match*m=rpmh_clock_of_match;m->compatible;m++){
		if(strcmp(m->compatible,"qcom,kalama-rpmh-clk")==0)rpmh=m->data;
		if(strcmp(m->compatible,"qcom,sm8750-rpmh-clk")==0)sm8750_rpmh=m->data;
	}
	check(rpmh!=NULL,"resolve the downstream SM8550 RPMh profile");
	check(sm8750_rpmh!=NULL,"resolve the SM8750 RPMh profile");
	if(rpmh){
		rpmh_clock pad={.source=&rpmh->sources[RPMH_CXO_PAD_CLK]};
		rpmh_clock xo={.source=&rpmh->sources[RPMH_CXO_CLK]};
		clk_hw pad_hw={.private=&pad},xo_hw={.private=&xo};
		uint64_t pad_rate=rpmh_clock_ops.recalc_rate(&pad_hw,76800000);
		check(pad_rate==38400000,"derive CXO PAD from the DT oscillator rate");
		check(rpmh_fixed_ops.recalc_rate(&xo_hw,pad_rate)==19200000,"derive CXO from its PAD parent");
		check(xo.source->type==RPMH_CLOCK_FIXED&&xo.source->parent==RPMH_CXO_PAD_CLK,"route CXO preparation through the PAD vote");
		check(rpmh_clock_peer_id(RPMH_CXO_PAD_CLK)==RPMH_CXO_PAD_CLK_A&&
			rpmh_clock_is_always_on(RPMH_CXO_PAD_CLK_A),"pair active-only and sleep PAD votes");
	}
	check(rpmh_clock_fallback_rate(sm8750_rpmh)==38400000,
		"keep the SM8750 RPMh XO fallback");
	check(rpmh_clock_fallback_rate(rpmh)==76800000,
		"program the downstream SM8550 RPMh XO rate");
	sm8550_icc_selftest(&passed,&failed);
	free(regs);
	log_info("=== SM8550 self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sm8550,"sm8550","SM8550 clock and reset self test",sm8550_selftest,SELFTEST_DEFAULT);
