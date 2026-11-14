// SPDX-License-Identifier: GPL-2.0-only
#include "../../drivers/soc/qcom/crm/internal.h"
#include<kernel/core/of.h>
#include "../../drivers/soc/interconnect/qcom/icc-rpmh/icc-rpmh.h"
#include <kernel/core/regmap.h>
#include <kernel/power/regulator.h>
#include <kernel/tests/selftest.h>

static struct{
	uint64_t storage[1024];
	fdt tree;
	device supplier,host,native,voter_dev;
	struct qcom_crm crm;
	uint32_t registers[0x2000/4],common[4],sm[0x1200/4];
	unsigned checks,failed,writes,switches,maps,unmaps;
	bool acknowledge,fail_unmap;
}test;

static void check(bool ok,const char*message){
	test.checks++;
	if(!ok){test.failed++;log_error("CRM self-test: %s",message);}
}

static uint32_t read_reg(void*data,bool common,unsigned offset){
	(void)data;
	return common?test.common[offset/4]:test.registers[offset/4];
}

static void write_reg(void*data,unsigned offset,uint32_t value){
	(void)data;
	test.writes++;
	test.registers[offset/4]=value;
	if(offset%0x1000==0x374){
		test.switches++;
		if(test.acknowledge)test.registers[(offset-4)/4]=value;
	}
}

static uintn_t map_sm(void*data,uint64_t base,size_t size){
	(void)data;
	if(base!=0x100000||size!=sizeof(test.sm)){errno=EINVAL;return 0;}
	test.maps++;
	return (uintn_t)test.sm;
}

static int unmap_sm(void*data,uintn_t address,size_t size){
	(void)data;
	if(address!=(uintn_t)test.sm||size!=sizeof(test.sm))return EINVAL;
	if(test.fail_unmap)return EIO;
	test.unmaps++;
	return 0;
}

static int make_tree(void){
	fdt tree=test.tree=test.storage;
	fdt32_t reg[]={cpu_to_fdt32(0x100000),cpu_to_fdt32(sizeof(test.sm))};
	fdt32_t seq[]={cpu_to_fdt32(0x12345678),cpu_to_fdt32(0xabcdef01)};
	fdt32_t branch[]={cpu_to_fdt32(4),cpu_to_fdt32(0x1c)};
	fdt32_t scale[6]={0};
	int node;
	if(fdt_create_empty_tree(tree,sizeof(test.storage))||
		fdt_setprop_u32(tree,0,"#address-cells",1)||fdt_setprop_u32(tree,0,"#size-cells",1))return EIO;
	node=fdt_add_subnode(tree,0,"crm");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,pcie-crm-v2")||
		fdt_setprop_string(tree,node,"label","pcie_crm"))return EIO;
	node=fdt_add_subnode(tree,0,"host");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,pci-msm")||
		fdt_setprop_string(tree,node,"qcom,drv-name","cesta")||
		fdt_setprop_u32(tree,node,"cell-index",0)||fdt_setprop_string(tree,node,"reg-names","pcie_sm")||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(tree,node,"qcom,pcie-sm-seq",seq,sizeof(seq))||
		fdt_setprop(tree,node,"qcom,pcie-sm-branch-seq",branch,sizeof(branch))||
		fdt_setprop_u32(tree,node,"qcom,pcie-sm-branch-offset",0x1000)||
		fdt_setprop_u32(tree,node,"qcom,pcie-sm-start-offset",0x1090)||
		fdt_setprop(tree,node,"qcom,bw-scale",scale,sizeof(scale))||
		fdt_setprop_u32(tree,node,"qcom,bcm-voters",9)||
		fdt_setprop_string(tree,node,"qcom,bcm-voter-names","pcie_crm_hw_0"))return EIO;
	node=fdt_add_subnode(tree,0,"native");
	if(node<0||fdt_setprop_u32(tree,node,"clocks",8)||
		fdt_setprop_string(tree,node,"compatible","qcom,pci-msm")||
		fdt_setprop_string(tree,node,"qcom,drv-name","cesta")||
		fdt_setprop_string(tree,node,"reg-names","pcie_sm"))return EIO;
	node=fdt_add_subnode(tree,0,"fixed");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",8)||fdt_setprop_u32(tree,node,"#clock-cells",0))return EIO;
	node=fdt_add_subnode(tree,0,"voter");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",9)||
		fdt_setprop_string(tree,node,"qcom,crm-name","pcie_crm")||
		fdt_setprop_u32(tree,node,"qcom,crm-client-idx",0)||
		fdt_setprop_u32(tree,node,"qcom,crm-pwr-states",5))return EIO;
	node=fdt_add_subnode(tree,0,"collapse");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",10))return EIO;
	node=fdt_add_subnode(tree,0,"parent");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",11)||
		fdt_setprop_string(tree,node,"regulator-name","crm-test-parent"))return EIO;
	node=fdt_add_subnode(tree,0,"gdsc");
	reg[0]=cpu_to_fdt32(10);reg[1]=cpu_to_fdt32(2);
	if(node<0||fdt_setprop_u32(tree,node,"phandle",12)||
		fdt_setprop_string(tree,node,"regulator-name","crm-test-gdsc")||
		fdt_setprop_u32(tree,node,"parent-supply",11)||
		fdt_setprop(tree,node,"qcom,collapse-vote",reg,sizeof(reg))||
		fdt_setprop(tree,node,"qcom,support-cfg-gdscr",NULL,0)||
		fdt_setprop(tree,node,"qcom,no-status-check-on-disable",NULL,0))return EIO;
	node=of_path_offset(tree,"/host");
	if(fdt_setprop_u32(tree,node,"gdsc-supply",12))return EIO;
	test.supplier.of=(of_node){.fdt=&test.tree,.node=of_path_offset(tree,"/crm")};
	test.host.of=(of_node){.fdt=&test.tree,.node=of_path_offset(tree,"/host")};
	test.native.of=(of_node){.fdt=&test.tree,.node=of_path_offset(tree,"/native")};
	test.voter_dev.of=(of_node){.fdt=&test.tree,.node=of_path_offset(tree,"/voter")};
	test.supplier.status=DEVICE_STARTED;
	strlcpy(test.supplier.id,"crm-test-supplier",sizeof(test.supplier.id));
	test.crm=(struct qcom_crm){.dev=&test.supplier,.layout=&qcom_crm_pcie_v2,
		.base_size=sizeof(test.registers),.common_size=sizeof(test.common),
		.io={.read=read_reg,.write=write_reg,.map=map_sm,.unmap=unmap_sm}};
	strlcpy(test.crm.name,"pcie_crm",sizeof(test.crm.name));
	test.common[1]=(6U<<27)|(2U<<16)|(2U<<8)|(2U<<4)|5U;
	test.common[3]=1;
	test.acknowledge=true;
	return 0;
}

static int test_transactions(void){
	struct qcom_crm*crm=&test.crm;
	uint32_t bw[5]={0x60004002,0x60004002,0x60000000,0x60000000,0x60000000};
	unsigned writes;
	check(!qcom_crm_perf(crm,0,0,4)&&test.registers[0x374/4]==1&&
		test.registers[0]==4&&test.registers[1]==4,"first performance vote switches channel 0");
	check(!qcom_crm_vote(crm,0,false,3,bw,5)&&test.registers[0x374/4]==2&&
		test.registers[0x14/4]==4&&test.registers[(0xb0+3*0x2c+0x14)/4]==bw[0],
		"alternate channel replays performance and bandwidth together");
	writes=test.writes;
	check(qcom_crm_perf(crm,2,0,1)==EINVAL&&qcom_crm_perf(crm,0,2,1)==EINVAL&&
		qcom_crm_perf(crm,0,0,8)==ERANGE&&qcom_crm_vote(crm,0,false,6,bw,5)==EINVAL&&
		qcom_crm_vote(crm,0,false,0,bw,6)==EINVAL&&test.writes==writes,
		"invalid clients, nodes, states and performance levels never write registers");
	test.registers[0x374/4]=3;
	check(qcom_crm_perf(crm,0,0,3)==EBUSY&&test.writes==writes,
		"invalid channel ownership is rejected before writing either bank");
	test.registers[0x374/4]=2;
	test.acknowledge=false;
	check(qcom_crm_perf(crm,0,0,5)==ETIMEDOUT&&qcom_crm_pending(crm,0)&&
		crm->drvs[0].perf[0]==4,"timeout retains the pending bank and rolls back desired cache");
	writes=test.writes;
	check(qcom_crm_perf(crm,0,0,3)==ETIMEDOUT&&test.writes==writes,
		"pending switch cannot be overwritten before acknowledgement");
	test.registers[0x370/4]=test.registers[0x374/4];
	test.acknowledge=true;
	check(!qcom_crm_perf(crm,0,0,2)&&!qcom_crm_pending(crm,0)&&
		test.registers[0x14/4]==2&&test.registers[(0xb0+3*0x2c+0x14)/4]==bw[0],
		"late acknowledgement permits a fresh bank with the preserved bandwidth cache");
	return 0;
}

static int test_clocks(void){
	struct qcom_crm*crm=&test.crm;
	device native_provider={.id="crm-test-native",.status=DEVICE_STARTED};
	clk_fixed_rate fixed;
	clk_hw*hw=clk_fixed_rate_init(&fixed,"crm-test-explicit",19200000),*slots[]={hw};
	clk_provider provider={.dev=&native_provider,.clocks=slots,.num_clocks=1,
		.of_node_valid=true,.of_fdt=test.tree,.of_node=of_path_offset(test.tree,"/fixed")};
	clk*clock,*other;
	int r;
	check(clk_get_count(&test.host)==1&&!clk_get_index(&test.host,0)&&errno==EPROBE_DEFER,
		"legacy clock lookup defers while supplier is absent");
	if((r=qcom_cesta_register(crm)))return r;
	crm->clocks.of_node_valid=true;
	crm->clocks.of_fdt=test.tree;
	crm->clocks.of_node=test.supplier.of.node;
	check(test.maps==1&&test.sm[0]==0x12345678&&test.sm[0x1000/4]==4&&
		test.sm[0x1090/4]==1,"provider loads and starts the DT sequence at validated offsets");
	clock=clk_get_index(&test.host,0);
	if(!clock)return errno?:EIO;
	check(!clk_prepare_enable(clock)&&crm->drvs[0].perf[0]==3,
		"ordinary clock enable submits the D0 level from the DT speed table");
	other=clk_get_index(&test.host,0);
	if(!other)return errno?:EIO;
	check(!clk_disable_unprepare_checked(other)&&clock->hw->prepare_count==1&&
		clock->hw->enable_count==1,"an unprepared handle cannot drop another consumer's references");
	check(!clk_prepare_enable(other)&&clock->hw->enable_count==2&&
		!clk_disable_unprepare_checked(other)&&clock->hw->enable_count==1&&
		clock->hw->prepare_count==1,"shared clock release preserves the remaining consumer");
	clk_put(other);
	check(qcom_cesta_unregister(crm)==EBUSY,"a consumer handle prevents provider removal");
	test.acknowledge=false;
	check(clk_disable_unprepare_checked(clock)==ETIMEDOUT&&clock->enable_count==1&&
		clock->prepare_count==1&&clock->hw->enable_count==1,
		"failed shutdown preserves clock ownership for retry");
	test.registers[0x370/4]=test.registers[0x374/4];
	test.acknowledge=true;
	check(!clk_disable_unprepare_checked(clock)&&!clock->enable_count&&!clock->prepare_count&&
		!clock->hw->enable_count&&!crm->drvs[0].perf[0],"shutdown retry confirms zero performance");
	test.acknowledge=false;
	check(clk_prepare_enable(clock)==ETIMEDOUT&&!clock->enable_count&&!clock->prepare_count,
		"failed enable leaves no invented clock references");
	check(clk_disable_unprepare_checked(clock)==ETIMEDOUT,
		"cleanup of an unconfirmed enable also requires acknowledgement");
	test.registers[0x370/4]=test.registers[0x374/4];
	test.acknowledge=true;
	check(!clk_disable_unprepare_checked(clock)&&!clk_is_enabled(clock),
		"cleanup can recover an unconfirmed enable with a confirmed off vote");
	clk_put(clock);
	if((r=clk_hw_register(hw))||(r=clk_provider_register(&provider)))return r;
	other=clk_get_index(&test.native,0);
	check(clk_get_count(&test.native)==1&&other&&other->hw==hw&&clk_get_rate(other)==19200000,
		"explicit clocks take priority over the legacy adapter");
	clk_put(other);
	if((r=clk_provider_unregister(&provider))||(r=clk_hw_unregister(hw)))return r;
	test.fail_unmap=true;
	check(qcom_cesta_unregister(crm)==EIO&&crm->cesta,"failed unmap retains provider storage");
	test.fail_unmap=false;
	check(!qcom_cesta_unregister(crm)&&test.unmaps==1&&!crm->cesta&&!test.sm[0x1090/4],
		"provider cleanup retries without double unregister or unmap");
	if(fdt_setprop_u32(test.tree,test.host.of.node,"qcom,pcie-sm-start-offset",sizeof(test.sm)))return EIO;
	check(qcom_cesta_register(crm)==EFAULT&&test.maps==1,
		"out of range sequence offsets fail before mapping or programming");
	if((r=qcom_cesta_unregister(crm)))return r;
	if(fdt_setprop_u32(test.tree,test.host.of.node,"qcom,pcie-sm-start-offset",0x1090))return EIO;
	return 0;
}

static int test_clients(void){
	struct qcom_crm*crm=&test.crm;
	const driver*drv=driver_find_by_id("qcom-bcm-voter");
	qcom_crm_client*client;
	bcm_voter*voter;
	static qcom_icc_node node={.channels=1,.buswidth=8,.sum_avg={80,40,0},.max_peak={160,80,0}};
	static qcom_icc_bcm bcm={.name="test",.initialized=true,.crm_node=2,.aux_data={.unit=1,.width=8},
		.vote_scale=1,.num_nodes=1,.nodes={&node}};
	qcom_icc_bcm*list[]={&bcm};
	int r;
	if(!drv)return ENODEV;
	if((r=qcom_crm_publish(crm)))return r;
	client=qcom_crm_get(&test.host,"pcie_crm",1);
	check(client&&crm->users==1,"HW client pins its supplier");
	if(!client)return EIO;
	check(!qcom_crm_get(&test.host,"pcie_crm",2)&&errno==EINVAL,"unavailable DRV is rejected");
	test.voter_dev.data=zalloc(drv->data_size);
	if(!test.voter_dev.data)return ENOMEM;
	if((r=drv->probe(&test.voter_dev)))return r;
	voter=qcom_icc_bcm_voter_get(&test.host,"pcie_crm_hw_0");
	if(!voter)return errno?:EIO;
	bcm.voter=voter;
	check(!qcom_icc_bcm_voter_commit(voter,list,1)&&
		crm->drvs[0].bw[10]==(BIT(30)|BIT(29)|(80U<<14)|160U)&&
		crm->drvs[0].bw[13]==(BIT(30)|BIT(29)),
		"real BCM frontend encodes CRM bandwidth and valid zero deep states");
	node.sum_avg[0]=160;
	test.acknowledge=false;
	check(qcom_icc_bcm_voter_commit(voter,list,1)==ETIMEDOUT&&
		crm->drvs[0].bw[10]==(BIT(30)|BIT(29)|(80U<<14)|160U),
		"BCM timeout propagates and preserves the previous desired bandwidth");
	test.registers[0x370/4]=test.registers[0x374/4];
	test.acknowledge=true;
	check(!qcom_icc_bcm_voter_commit(voter,list,1)&&
		crm->drvs[0].bw[10]==(BIT(30)|BIT(29)|(160U<<14)|160U),
		"BCM retry completes the pending switch before applying its new vote");
	check(drv->remove(&test.voter_dev)==EBUSY,"BCM consumer pins the frontend");
	qcom_icc_bcm_voter_put(voter);
	if((r=drv->remove(&test.voter_dev)))return r;
	free(test.voter_dev.data);
	test.voter_dev.data=NULL;
	check(qcom_crm_unpublish(crm)==EBUSY&&crm->registered,"live clients prevent supplier destruction");
	check(!qcom_crm_get(&test.host,"pcie_crm",0)&&errno==EPROBE_DEFER,
		"draining supplier rejects new clients");
	qcom_crm_put(client);
	check(!qcom_crm_unpublish(crm)&&!crm->registered,"last client release allows unpublish");
	return 0;
}

static int test_topology(void){
	const char*downstream[]={"qcom,sun-pcie_anoc","qcom,sun-gem_noc","qcom,sun-mc_virt"};
	const char*mainline[]={"qcom,sm8750-pcie-anoc","qcom,sm8750-gem-noc","qcom,sm8750-mc-virt"};
	const uint32_t ids[][2]={{5003,5515},{5002,5514},{5001,5512}};
	const unsigned hlos_bcms[]={1,3,2};
	qcom_icc_node*previous=NULL;
	for(unsigned i=0;i<3;i++){
		of_match*match=NULL;
		const qcom_icc_desc*desc;
		if(!driver_find_by_compatible(downstream[i],strlen(downstream[i]),&match)||!match)return ENODEV;
		desc=match->data;
		check(desc->num_extra_downstream_ids==2,"downstream fabric has scoped CRM node aliases");
		check(desc->num_voters==2&&!strcmp(desc->voters[0],"hlos")&&
			!strcmp(desc->voters[1],"pcie_crm_hw_0"),"HLOS and CRM retain separate voters");
		for(size_t j=0;j<desc->num_bcms;j++){
			qcom_icc_bcm*bcm=desc->bcms[j];
			check(bcm&&bcm->voter_idx==(j>=hlos_bcms[i]?1U:0U),
				"BCMs select their original HLOS or CRM voter");
		}
		qcom_icc_provider qp={.desc=desc};
		qp.provider=(icc_provider){.cells=1,.num_nodes=desc->num_nodes,.data=&qp};
		qp.provider.nodes=calloc(desc->num_nodes,sizeof(void*));
		if(!qp.provider.nodes)return ENOMEM;
		for(size_t j=0;j<desc->num_nodes;j++)qp.provider.nodes[j]=desc->nodes[j];
		for(unsigned j=0;j<2;j++){
			const qcom_icc_id_map*map=&desc->extra_downstream_ids[j];
			qcom_icc_node*node=map->node<desc->num_nodes?desc->nodes[map->node]:NULL;
			icc_endpoint endpoint={0};
			check(map->id==ids[i][j]&&node&&(!previous||
				(previous->num_links==1&&previous->link_nodes[0]==node)),
				"CRM aliases form a connected PCIe to EBI path across all three fabrics");
			check(!qcom_icc_xlate(&qp.provider,&ids[i][j],1,&endpoint)&&
				endpoint.node==node&&endpoint.tag==QCOM_ICC_TAG_ACTIVE_ONLY,
				"CRM binding translation selects its own active-only topology");
			previous=node;
		}
		uint32_t unknown=6000;
		icc_endpoint endpoint={0};
		check(qcom_icc_xlate(&qp.provider,&unknown,1,&endpoint)==ENOENT&&!endpoint.node,
			"unknown voter IDs cannot fall back to an HLOS node");
		free(qp.provider.nodes);
		if(!driver_find_by_compatible(mainline[i],strlen(mainline[i]),&match)||!match)return ENODEV;
		desc=match->data;
		check(!desc->num_extra_downstream_ids,"mainline fabric retains its original node namespace");
	}
	return 0;
}

static int parent_enable(regulator_dev*rdev){
	bool*enabled=regulator_get_drvdata(rdev);
	*enabled=true;
	return 0;
}

static int parent_disable(regulator_dev*rdev){
	bool*enabled=regulator_get_drvdata(rdev);
	*enabled=false;
	return 0;
}

static int remove_dummy(device*dev){(void)dev;return 0;}

static int test_gdsc(void){
	static const driver dummy={.id="crm-test-syscon",.remove=remove_dummy};
	static const regulator_ops ops={.enable=parent_enable,.disable=parent_disable};
	regulator_desc desc={.name="crm-test-parent",.ops=&ops};
	const driver*drv=driver_find_by_id("qcom-gdsc-regulator");
	device parent={.of={.fdt=&test.tree,.node=of_path_offset(test.tree,"/parent")},.status=DEVICE_STARTED};
	device*syscon=device_create_by_driver(&dummy),*gdsc=drv?device_create_by_driver(drv):NULL;
	uint32_t vote=BIT(2)|BIT(7),registers[]={BIT(0)|BIT(31),BIT(16)};
	device_mem mem={.base=(uintn_t)registers,.length=4};
	bool enabled=false;
	regulator_config config={.dev=&parent,.driver_data=&enabled};
	regmap_config map_config={.reg_bits=32,.val_bits=32,.reg_stride=4};
	regulator_dev*rdev;
	regulator*consumer;
	regmap*map;
	int r;
	if(!syscon||!gdsc)return ENOMEM;
	syscon->of=(of_node){.fdt=&test.tree,.node=of_path_offset(test.tree,"/collapse")};
	strlcpy(syscon->id,"crm-test-syscon",sizeof(syscon->id));
	if((r=device_register(drv_system,syscon)))return r;
	syscon->status=DEVICE_STARTED;
	map=regmap_init_mmio(syscon,&vote,sizeof(vote),&map_config);
	if(!map)return errno?:EIO;
	rdev=regulator_register(&desc,&config);
	if(!rdev)return errno?:EIO;
	gdsc->of=(of_node){.fdt=&test.tree,.node=of_path_offset(test.tree,"/gdsc")};
	gdsc->res=&mem;
	gdsc->status=DEVICE_STARTED;
	if((r=drv->probe(gdsc)))return r;
	consumer=regulator_get(&test.host,"gdsc");
	if(!consumer)return errno?:EIO;
	check(!regulator_enable(consumer)&&enabled&&vote==BIT(7)&&(registers[0]&BIT(0)),
		"GDSC enables its parent and clears the external collapse vote without altering local collapse");
	check(!regulator_disable(consumer)&&!enabled&&vote==(BIT(2)|BIT(7)),
		"GDSC disables through the external vote and releases its parent");
	regulator_put(consumer);
	if((r=drv->remove(gdsc))||(r=regulator_unregister(rdev))||
		(r=regmap_exit(map))||(r=device_unregister(syscon)))return r;
	free(gdsc->data);
	free(gdsc);
	free(syscon);
	return 0;
}

static int qcom_crm_selftest(void){
	int r=make_tree();
	if(r)return r;
	test.common[3]=0;
	check(qcom_crm_init(&test.crm,3)==ENODEV,"disabled CRM is rejected");
	test.common[3]=1;
	check(qcom_crm_init(&test.crm,4)==EINVAL,"DRV mask must fit the reported hardware clients");
	test.common[1]++;
	check(qcom_crm_init(&test.crm,3)==EINVAL,"unsupported power state layouts are rejected");
	test.common[1]--;
	test.common[1]|=31U<<27;
	check(qcom_crm_init(&test.crm,3)==EFAULT,"resource counts cannot overlap channel control registers");
	test.common[1]=(test.common[1]&~(31U<<27))|(6U<<27);
	test.crm.base_size=0x100;
	check(qcom_crm_init(&test.crm,3)==EFAULT,"register windows are bounded before IO");
	test.crm.base_size=sizeof(test.registers);
	if((r=qcom_crm_init(&test.crm,3)))return r;
	if((r=test_transactions())||(r=test_clocks())||(r=test_clients())||
		(r=test_topology())||(r=test_gdsc()))return r;
	test.acknowledge=false;
	check(qcom_crm_quiesce(&test.crm)==ETIMEDOUT&&test.crm.drvs[0].touched,
		"unconfirmed provider shutdown retains its caches for retry");
	test.registers[0x370/4]=test.registers[0x374/4];
	test.acknowledge=true;
	check(!qcom_crm_quiesce(&test.crm)&&!test.crm.drvs[0].touched&&
		!test.crm.drvs[0].perf[0]&&test.crm.drvs[0].bw[10]==(BIT(30)|BIT(29)),
		"provider shutdown confirms zero performance and bandwidth before destroying caches");
	qcom_crm_destroy(&test.crm);
	log_info("CRM self-test: %u checks, %u failures",test.checks,test.failed);
	return test.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_crm,"qcom-crm","Qualcomm CRM and CESTA providers",
	qcom_crm_selftest,SELFTEST_DEFAULT);
