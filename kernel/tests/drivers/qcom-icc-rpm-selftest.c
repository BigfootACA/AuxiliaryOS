/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/interconnect/qcom/icc-rpm/qcom-icc-rpm.h"
#include"../../drivers/soc/interconnect/qcom/icc-rpm/sdm660-data.h"
#include"qcom-smd-rpm-fake.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>

static uint32_t rpm_icc_le32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

static const qcom_icc_rpm_node*node_by_id(const qcom_icc_rpm_desc*desc,uint16_t id){
	for(unsigned i=0;i<desc->num_nodes;i++)
		if(desc->nodes[i]&&desc->nodes[i]->id==id)return desc->nodes[i];
	return NULL;
}

static const qcom_icc_rpm_node*node_by_global_id(uint16_t id){
	for(size_t i=0;i<QCOM_ICC_RPM_FABRICS;i++){
		const qcom_icc_rpm_desc*desc=qcom_icc_rpm_of_match[i].data;
		const qcom_icc_rpm_node*node;
		if(desc&&(node=node_by_id(desc,id)))return node;
	}
	return NULL;
}

static const qcom_smd_rpm_fake_transfer*last_transfer(qcom_smd_rpm_fake*fake,
	uint32_t type,uint32_t id,int state){
	const qcom_smd_rpm_fake_transfer*last=NULL;
	for(unsigned i=0;i<qcom_smd_rpm_fake_count(fake);i++){
		const qcom_smd_rpm_fake_transfer*transfer=qcom_smd_rpm_fake_get(fake,i);
		if(transfer->resource_type==type&&transfer->resource_id==id&&
		   transfer->state==state)last=transfer;
	}
	return last;
}

static void fixture_attach(qcom_icc_rpm_data*data,qcom_smd_rpm_fake*fake,
	const qcom_icc_rpm_desc*desc){
	memset(data,0,sizeof(*data));
	data->desc=desc;
	data->num_nodes=desc->num_nodes;
	data->state=zalloc(data->num_nodes*sizeof(*data->state));
	data->rpm=qcom_smd_rpm_fake_handle(fake);
	data->provider=(icc_provider){.data=data,.nodes=(void**)desc->nodes,.num_nodes=data->num_nodes};
	mutex_init(&data->lock,"qcom-icc-rpm-test");
	data->registered=true;
}

static void fixture_init(qcom_icc_rpm_data*data,qcom_smd_rpm_fake*fake,
	const qcom_icc_rpm_desc*desc){
	memset(data,0,sizeof(*data));
	if(qcom_smd_rpm_fake_init(fake,"icc-rpm-test"))return;
	fixture_attach(data,fake,desc);
}

static void fixture_cleanup(qcom_icc_rpm_data*data){
	qcom_icc_rpm_request*request=data->requests;
	while(request){
		qcom_icc_rpm_request*next=request->next;
		free(request->nodes);
		free(request);
		request=next;
	}
	free(data->state);
}

static int run_request(qcom_icc_rpm_data*data,const qcom_icc_rpm_node*source,
	const qcom_icc_rpm_node*destination,const void*cookie,uint32_t average,
	uint32_t peak,uint32_t tag){
	icc_endpoint src={.provider=&data->provider,.node=(void*)source,.tag=tag};
	icc_endpoint dst={.provider=&data->provider,.node=(void*)destination,.tag=tag};
	return qcom_icc_rpm_set(&data->provider,cookie,&src,&dst,average,peak,false);
}

static const uint16_t test_source_links[]={0x6601};
static const uint16_t test_middle_links[]={0x6602};
static const qcom_icc_rpm_node test_source={
	.name="source",.id=0x6600,.channels=1,.buswidth=1,.num_links=1,
	.links=test_source_links,.mas_rpm_id=301,.slv_rpm_id=-1,
};
static const qcom_icc_rpm_node test_middle={
	.name="middle",.id=0x6601,.channels=1,.buswidth=1,.num_links=1,
	.links=test_middle_links,.mas_rpm_id=302,.slv_rpm_id=303,
};
static const qcom_icc_rpm_node test_destination={
	.name="destination",.id=0x6602,.channels=1,.buswidth=1,
	.mas_rpm_id=-1,.slv_rpm_id=304,
};
static const qcom_icc_rpm_node*const test_nodes[]={
	&test_source,&test_middle,&test_destination
};
static const qcom_icc_rpm_desc test_desc={
	.compatible="test,multi-hop",.nodes=test_nodes,.num_nodes=3,
};

static const uint16_t rollback_links[]={0x6700};
static const qcom_icc_rpm_node rollback_node={
	.name="rollback",.id=0x6700,.channels=1,.buswidth=4,.num_links=1,
	.links=rollback_links,.mas_rpm_id=401,.slv_rpm_id=402,
};
static const qcom_icc_rpm_node*const rollback_nodes[]={&rollback_node};
static const qcom_icc_rpm_clk rollback_bus_clk={
	.resource_type=QCOM_RPM_CLK_BUS,.clock_id=0x1234,.branch=false,
};
static const qcom_icc_rpm_desc rollback_desc={
	.compatible="test,rollback",.nodes=rollback_nodes,.num_nodes=1,
	.bus_clk=&rollback_bus_clk,
};

static qcom_icc_rpm_request*find_request(qcom_icc_rpm_data*data,const void*cookie){
	for(qcom_icc_rpm_request*request=data->requests;request;request=request->next)
		if(request->cookie==cookie)return request;
	return NULL;
}

static int qcom_icc_rpm_selftest(void){
	static const unsigned expected[]={11,8,36,3,22,17};
	qcom_icc_rpm_data*data=malloc(sizeof(*data));
	qcom_smd_rpm_fake*fake=malloc(sizeof(*fake));
	const qcom_icc_rpm_desc*desc=&sdm660_a2noc;
	const qcom_icc_rpm_node*source=desc->nodes[0];
	const qcom_icc_rpm_node*destination=desc->nodes[10];
	const qcom_icc_rpm_node**route=NULL;
	size_t route_count=0;
	const qcom_smd_rpm_fake_transfer*transfer;
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond)passed++;\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	check(QCOM_ICC_RPM_FABRICS==6,"provide six SDM660 RPM fabric bindings");
	check(sdm660_a2noc.num_nodes==expected[0]&&sdm660_bimc.num_nodes==expected[1]&&
		sdm660_cnoc.num_nodes==expected[2]&&sdm660_gnoc.num_nodes==expected[3]&&
		sdm660_mnoc.num_nodes==expected[4]&&sdm660_snoc.num_nodes==expected[5],
		"export every SDM660 fabric node table");
	for(size_t i=0;i<QCOM_ICC_RPM_FABRICS;i++){
		const qcom_icc_rpm_desc*it=qcom_icc_rpm_of_match[i].data;
		bool complete=true;
		check(it&&it->compatible&&!strcmp(it->compatible,qcom_icc_rpm_of_match[i].compatible),
			"bind each fabric compatible to its descriptor");
		check(!it||it->num_nodes==expected[i],"match the mainline fabric node counts");
		if(!it)continue;
		for(unsigned n=0;n<it->num_nodes;n++){
			const qcom_icc_rpm_node*node=it->nodes[n];
			if(!node)continue;
			for(unsigned l=0;l<node->num_links;l++)
				if(!node_by_global_id(node->links[l]))complete=false;
		}
		check(complete,"resolve every interconnect link to a fabric node");
	}
	if(!data||!fake)return ENOMEM;
	fixture_init(data,fake,desc);
	check(data->state&&source&&destination&&
		!qcom_icc_rpm_route(data,source,destination,&route,&route_count)&&
		route_count==2&&route[0]==source&&route[1]==destination,
		"resolve the A2NOC master to its slave route");
	free(route);
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,source,destination,(const void*)0x1000,1000,1000,0),
		"commit a default-tag bandwidth request");
	check(qcom_smd_rpm_fake_count(fake)>=4,"send RPM master and slave bandwidth votes");
	if(qcom_smd_rpm_fake_count(fake)>=2){
		transfer=qcom_smd_rpm_fake_get(fake,0);
		check(transfer&&transfer->resource_type==QCOM_ICC_RPM_BUS_MASTER_REQ&&
			transfer->resource_id==59&&transfer->count==12&&
			rpm_icc_le32(transfer->data)==QCOM_ICC_RPM_KEY_BW&&
			rpm_icc_le32(transfer->data+4)==4&&
			rpm_icc_le32(transfer->data+8)==1000000,
			"convert kB/s to the RPM master bandwidth request");
		transfer=qcom_smd_rpm_fake_get(fake,1);
		check(transfer&&transfer->state==QCOM_ICC_RPM_SLEEP_STATE&&
			rpm_icc_le32(transfer->data+8)==1000000,
			"vote the same sleep bandwidth for a default tag");
	}
	check(!run_request(data,desc->nodes[2],destination,(const void*)0x2000,2000,2000,0),
		"add a second master to the same slave");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_SLAVE_REQ,143,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==3000000,
		"aggregate both masters at the shared slave");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,desc->nodes[2],destination,(const void*)0x2000,0,0,0),
		"release the second master");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_SLAVE_REQ,143,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"restore the remaining master bandwidth");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,source,destination,(const void*)0x1000,0,0,0),
		"release the first master");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,source,destination,(const void*)0x3000,1000,1000,QCOM_ICC_RPM_ACTIVE_TAG),
		"commit an active-only tagged request");
	check(qcom_smd_rpm_fake_count(fake)>=2&&
		rpm_icc_le32(qcom_smd_rpm_fake_get(fake,1)->data+8)==0,
		"keep active-only requests out of the sleep state");
	check(run_request(data,source,destination,(const void*)0x4000,0,0,0)==0,
		"ignore a release for an unknown path");
	fixture_cleanup(data);
	fixture_attach(data,fake,&test_desc);
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&test_source,&test_destination,(const void*)0x5000,
		1000,1000,0),"commit a multi-hop request");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,302,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"vote the intermediate master bandwidth");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_SLAVE_REQ,303,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"vote the intermediate slave bandwidth");
	check(!run_request(data,&test_source,&test_destination,(const void*)0x5000,
		0,0,0),"release the multi-hop request");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,302,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==0,
		"clear the intermediate master bandwidth");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_SLAVE_REQ,303,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==0,
		"clear the intermediate slave bandwidth");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&test_source,&test_destination,(const void*)0x6000,
		2000,3000,QCOM_ICC_RPM_ACTIVE_TAG),"commit a request for rollback");
	qcom_smd_rpm_fake_set_error(fake,EIO);
	check(run_request(data,&test_source,&test_destination,(const void*)0x6000,
		0,0,0)==EIO,"report a failed release");
	{
		qcom_icc_rpm_request*request=find_request(data,(const void*)0x6000);
		check(request&&request->average==2000&&request->peak==3000&&
			request->tag==QCOM_ICC_RPM_ACTIVE_TAG,
			"restore the request after a failed release");
		check(data->registered&&data->state[0].sum_avg[0]==2000&&
			data->state[0].max_peak[0]==3000,
			"restore the aggregate after a failed release");
	}
	qcom_smd_rpm_fake_set_error(fake,0);
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&test_source,&test_destination,(const void*)0x6000,
		0,0,0),"retry the failed release");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,301,0);
	check(!find_request(data,(const void*)0x6000)&&transfer&&
		rpm_icc_le32(transfer->data+8)==0,
		"drop the request after a successful release");
	fixture_cleanup(data);
	fixture_attach(data,fake,&rollback_desc);
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		1000,1000,0),"commit the pre-rollback aggregate");
	check(qcom_smd_rpm_fake_count(fake)==6,
		"write both node contexts and both bus contexts");
	qcom_smd_rpm_fake_reset(fake);
	qcom_smd_rpm_fake_fail_once(fake,2,EIO);
	check(run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		0,0,0)==EIO,"fail the release after the first route write");
	{
		qcom_icc_rpm_request*request=find_request(data,(const void*)0x7000);
		check(request&&request->average==1000&&request->peak==1000,
			"preserve the request through release rollback");
		check(data->state[0].sum_avg[0]==1000&&
			data->state[0].max_peak[0]==1000,
			"restore the software aggregate before hardware rollback");
	}
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,401,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"restore the master vote after a failed release");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_SLAVE_REQ,402,1);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"restore the sleep slave vote after a failed release");
	transfer=last_transfer(fake,rollback_bus_clk.resource_type,
		rollback_bus_clk.clock_id,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==250,
		"restore the active bus clock after a failed release");
	check(qcom_smd_rpm_fake_count(fake)==7,
		"roll back every affected RPM resource");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		1500,1500,0),"commit after the failed release");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,401,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1500000,
		"a later request sees the preserved aggregate");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		0,0,0),"release the recovered request");
	qcom_smd_rpm_fake_reset(fake);
	check(!run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		1000,1000,0),"recommit the rollback baseline");
	qcom_smd_rpm_fake_reset(fake);
	qcom_smd_rpm_fake_fail_once(fake,5,EIO);
	check(run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		2000,2000,0)==EIO,"fail after the last route write");
	transfer=last_transfer(fake,QCOM_ICC_RPM_BUS_MASTER_REQ,401,1);
	check(transfer&&rpm_icc_le32(transfer->data+8)==1000000,
		"restore both node contexts after the last route write");
	transfer=last_transfer(fake,rollback_bus_clk.resource_type,
		rollback_bus_clk.clock_id,1);
	check(transfer&&rpm_icc_le32(transfer->data+8)==250,
		"restore both bus contexts after the last route write");
	check(qcom_smd_rpm_fake_count(fake)==10,
		"append the complete rollback after the failed commit");
	qcom_smd_rpm_fake_reset(fake);
	qcom_smd_rpm_fake_fail_once(fake,6,EIO);
	check(run_request(data,&rollback_node,&rollback_node,(const void*)0x7000,
		2000,2000,0)==EIO,"fail after the first bus-clock write");
	transfer=last_transfer(fake,rollback_bus_clk.resource_type,
		rollback_bus_clk.clock_id,0);
	check(transfer&&rpm_icc_le32(transfer->data+8)==250,
		"rewrite a bus clock already programmed by the failed commit");
	fixture_cleanup(data);
	free(data);
	qcom_smd_rpm_fake_reset(fake);
	{
		qcom_icc_rpm_data*probe=zalloc(sizeof(*probe));
		device dev;
		of_match match={"qcom,sdm660-a2noc",qcom_icc_rpm_of_match[0].data};
		uint8_t storage[512];
		fdt tree=storage;
		icc_endpoint endpoint;
		int node;
		memset(&dev,0,sizeof(dev));
		strncpy(dev.id,"icc-rpm-test",sizeof(dev.id)-1);
		dev.status=DEVICE_STARTED;
		dev.parent=&fake->provider;
		dev.data=probe;
		if(fdt_create_empty_tree(tree,512))return EINVAL;
		node=fdt_add_subnode(tree,0,"interconnect");
		if(node<0||fdt_setprop_u32(tree,node,"phandle",1)<0||
		   fdt_setprop_u32(tree,node,"#interconnect-cells",1)<0)return EINVAL;
		dev.of=(of_node){.fdt=&tree,.node=node,.match=&match};
		check(probe&&qcom_icc_rpm_probe(&dev)==0&&probe->provider.registered,
			"probe a mainline SDM660 A2NOC device");
		check(probe&&probe->provider.cells==1&&
			!icc_provider_onecell_xlate(&probe->provider,(const uint32_t[]){0},1,&endpoint)&&
			endpoint.node==(void*)probe->desc->nodes[0],
			"translate an interconnect cell to the mainline node table");
		check(probe&&icc_provider_onecell_xlate(&probe->provider,(const uint32_t[]){11},1,&endpoint)!=0,
			"reject an interconnect cell outside the fabric");
		check(probe&&qcom_icc_rpm_remove(&dev)==0,"remove the probed RPM interconnect provider");
		free(probe);
	}
	qcom_smd_rpm_fake_cleanup(fake);
	free(fake);
	log_info("=== Qualcomm SDM660 RPM interconnect self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_icc_rpm,"qcom-icc-rpm","Qualcomm RPM interconnect self test",qcom_icc_rpm_selftest,SELFTEST_DEFAULT);
