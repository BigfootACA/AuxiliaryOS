/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/interconnect/qcom/icc-rpmh/icc-rpmh.h"
#include"../../drivers/soc/interconnect/qcom/osm-l3.h"
#include<kernel/core/cmdline.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

typedef struct qcom_icc_expected_fabric{
	const char*compatible;
	const char*driver;
	size_t nodes,bcms;
}qcom_icc_expected_fabric;

typedef struct qcom_icc_expected_route{
	const char*source;
	const char*destination;
}qcom_icc_expected_route;

typedef struct qcom_l3_expected_fixture{
	const char*soc;
	const char*compatible;
	const char*match;
	uint32_t row_size,reg_freq_lut,reg_perf_state;
}qcom_l3_expected_fixture;

#define QCOM_ICC_FIXTURE_MAX_PROVIDERS 32U
#define QCOM_ICC_FIXTURE_MAX_NODES 2048U

typedef struct qcom_icc_provider_view{
	const qcom_icc_expected_fabric*expected;
	const qcom_icc_desc*desc;
	int node;
}qcom_icc_provider_view;

typedef struct qcom_icc_fixture_result{
	qcom_icc_provider_view providers[QCOM_ICC_FIXTURE_MAX_PROVIDERS];
	qcom_icc_node*nodes[QCOM_ICC_FIXTURE_MAX_NODES];
	size_t num_providers,num_nodes,consumers,specifiers;
}qcom_icc_fixture_result;

#include"qcom-icc-fixtures/sdm845-expected.h"
#include"qcom-icc-fixtures/sc8180x-expected.h"
#include"qcom-icc-fixtures/sm8150-expected.h"
#include"qcom-icc-fixtures/sm8250-expected.h"
#include"qcom-icc-fixtures/sc7280-expected.h"
#include"qcom-icc-fixtures/sc8280xp-expected.h"
#include"qcom-icc-fixtures/sm8350-expected.h"
#include"qcom-icc-fixtures/sm8450-expected.h"
#include"qcom-icc-fixtures/x1e80100-expected.h"
#include"qcom-icc-fixtures/glymur-expected.h"
#include"qcom-icc-fixtures/milos-expected.h"
#include"qcom-icc-fixtures/maili-expected.h"
#include"qcom-icc-fixtures/hawi-expected.h"
#include"qcom-icc-fixtures/sm8550-expected.h"
#include"qcom-icc-fixtures/sm8650-expected.h"
#include"qcom-icc-fixtures/kaanapali-expected.h"
#include"qcom-icc-fixtures/sm8750-expected.h"

extern const unsigned char _binary_maili_icc_posted_dtb_start[];
extern const unsigned char _binary_maili_icc_posted_dtb_end[];
extern const unsigned char _binary_hawi_icc_posted_dtb_start[];
extern const unsigned char _binary_hawi_icc_posted_dtb_end[];

static bool fixture_explicit(void){
	const char*line=cmdline_get();
	const char*argument=line;
	while(argument&&*argument){
		if(!strncmp(argument,"driver_selftest=",16)){
			argument+=16;
			while(*argument&&*argument!=' '){
				size_t length=strcspn(argument,", ");
				if(length==strlen("qcom-icc-dt")&&
					!strncmp(argument,"qcom-icc-dt",length))return true;
				argument+=length;
				if(*argument==',')argument++;
			}
		}
		argument=strchr(argument,' ');
		if(argument)argument++;
	}
	return false;
}

static int fixture_read(const char*path,fdt*tree,size_t*size){
	file*source=NULL;
	void*data=NULL;
	int r=file_open(NULL,&source,path,FILE_READ);
	if(r==ENOENT){
		const unsigned char*begin,*end;
		if(!strcmp(path,"/tests/icc/maili-mainline.dtb")){
			begin=_binary_maili_icc_posted_dtb_start;
			end=_binary_maili_icc_posted_dtb_end;
		}else if(!strcmp(path,"/tests/icc/hawi-mainline.dtb")){
			begin=_binary_hawi_icc_posted_dtb_start;
			end=_binary_hawi_icc_posted_dtb_end;
		}else return r;
		if((uintptr_t)end<=(uintptr_t)begin)return EINVAL;
		*size=(uintptr_t)end-(uintptr_t)begin;
		if(!(data=mm_mem_alloc(*size)))return ENOMEM;
		memcpy(data,begin,*size);
		log_info("ICC DT: using compiled posted fixture for %s",path);
	}else{
		if(r)return r;
		r=file_read_all(source,&data,size);
		file_unref(source);
		if(r)return r;
	}
	if(*size<sizeof(struct fdt_header)||fdt_check_header(data)||
	   fdt_totalsize(data)>(int)*size){
		mm_mem_free(data);
		return EINVAL;
	}
	*tree=data;
	return 0;
}

static qcom_icc_provider_view*fixture_provider(qcom_icc_fixture_result*r,int node){
	for(size_t i=0;i<r->num_providers;i++)if(r->providers[i].node==node)return &r->providers[i];
	return NULL;
}

static qcom_icc_node*fixture_node(qcom_icc_fixture_result*r,const char*name){
	for(size_t i=0;i<r->num_nodes;i++)if(!strcmp(r->nodes[i]->name,name))return r->nodes[i];
	return NULL;
}

static void fixture_add_node(qcom_icc_fixture_result*r,qcom_icc_node*node,unsigned*good,unsigned*bad){
	if(!node)return;
	for(size_t i=0;i<r->num_nodes;i++)if(r->nodes[i]==node)return;
	if(r->num_nodes>=ARRAY_SIZE(r->nodes)){
		(*bad)++;
		log_error("ICC DT: node table overflow");
		return;
	}
	r->nodes[r->num_nodes++]=node;
	(*good)++;
}

static bool fixture_has_node(qcom_icc_fixture_result*r,qcom_icc_node*node){
	for(size_t i=0;i<r->num_nodes;i++)if(r->nodes[i]==node)return true;
	return false;
}

static void fixture_add_driver_nodes(const driver*drv,qcom_icc_fixture_result*r,
	unsigned*good,unsigned*bad){
	for(of_match*match=drv?drv->of:NULL;match&&match->compatible;match++){
		const qcom_icc_desc*desc=match->data;
		if(!desc)continue;
		for(size_t i=0;i<desc->num_nodes;i++)
			fixture_add_node(r,desc->nodes[i],good,bad);
		for(size_t i=0;i<desc->num_bcms;i++){
			qcom_icc_bcm*bcm=desc->bcms[i];
			for(size_t j=0;bcm&&j<bcm->num_nodes;j++)
				fixture_add_node(r,bcm->nodes[j],good,bad);
		}
	}
}

static bool fixture_route(qcom_icc_fixture_result*r,qcom_icc_node*source,qcom_icc_node*destination){
	qcom_icc_node**queue=zalloc(QCOM_ICC_FIXTURE_MAX_NODES*sizeof(*queue));
	size_t first=0,last=0;
	bool found=false;
	if(!queue)return false;
	if(!source||!destination||!fixture_has_node(r,source)||!fixture_has_node(r,destination))goto done;
	if(source==destination){found=true;goto done;}
	queue[last++]=source;
	while(first<last){
		qcom_icc_node*node=queue[first++];
		for(size_t i=0;i<node->num_links;i++){
			qcom_icc_node*next=node->link_nodes[i];
			bool seen=false;
			if(!next||!fixture_has_node(r,next))continue;
			if(next==destination){found=true;goto done;}
			for(size_t j=0;j<last;j++)if(queue[j]==next){seen=true;break;}
			if(seen)continue;
			if(last>=QCOM_ICC_FIXTURE_MAX_NODES)goto done;
			queue[last++]=next;
		}
	}
done:
	free(queue);
	return found;
}

static int fixture_validate(fdt tree,const qcom_icc_expected_fabric*expected,size_t count,
	qcom_icc_fixture_result*result,bool report){
	unsigned good=0,bad=0;
	memzero(result,sizeof(*result));
	#define fixture_check(c,...) do{ \
		if(c)good++; \
		else{bad++;if(report)log_error("ICC DT: " __VA_ARGS__);} \
	}while(0)
	for(size_t i=0;i<count;i++){
		const qcom_icc_expected_fabric*e=&expected[i];
		const qcom_icc_desc*desc;
		const driver*drv;
		of_match*match=NULL;
		int node=fdt_node_offset_by_compatible(tree,-1,e->compatible);
		fixture_check(node>=0,"missing fabric %s",e->compatible);
		if(node<0)continue;
		fixture_check(fdt_node_offset_by_compatible(tree,node,e->compatible)<0,
			"duplicate fabric %s",e->compatible);
		drv=driver_find_by_node(tree,node,&match);
		fixture_check(drv&&!strcmp(drv->id,e->driver),"wrong driver for %s",e->compatible);
		fixture_check(match&&match->data,"missing match data for %s",e->compatible);
		if(!match||!match->data)continue;
		desc=match->data;
		fixture_check(desc->num_nodes==e->nodes,"wrong node count for %s",e->compatible);
		fixture_check(desc->num_bcms==e->bcms,"wrong BCM count for %s",e->compatible);
		fixture_check(result->num_providers<ARRAY_SIZE(result->providers),
			"too many fabrics for %s",e->compatible);
		if(result->num_providers<ARRAY_SIZE(result->providers))
			result->providers[result->num_providers++]=(qcom_icc_provider_view){
				.expected=e,.desc=desc,.node=node,
			};
		fixture_add_driver_nodes(drv,result,&good,&bad);
	}
	for(size_t i=0;i<result->num_providers;i++){
		const qcom_icc_provider_view*p=&result->providers[i];
		fixture_check(p->desc->num_nodes<=QCOM_ICC_FIXTURE_MAX_NODES,
			"fabric %s exceeds node fixture limit",p->expected->compatible);
	}
	for(size_t i=0;i<result->num_providers;i++){
		const qcom_icc_provider_view*p=&result->providers[i];
		for(size_t j=0;j<p->desc->num_bcms;j++)
			fixture_check(p->desc->bcms[j]&&p->desc->bcms[j]->name&&*p->desc->bcms[j]->name,
				"invalid BCM in %s",p->expected->compatible);
	}
	for(size_t i=0;i<result->num_nodes;i++){
		qcom_icc_node*node=result->nodes[i];
		fixture_check(node->name&&*node->name,"unnamed node in %s",expected[0].compatible);
		fixture_check(node->channels&&node->buswidth,"zero width on %s",node->name);
		fixture_check(node->num_links<=QCOM_ICC_MAX_LINKS,"too many links on %s",node->name);
		for(size_t j=0;j<node->num_links;j++)
			fixture_check(node->link_nodes[j]&&fixture_has_node(result,node->link_nodes[j]),
				"unresolved link on %s",node->name);
		for(size_t j=0;j<node->num_bcms;j++){
			qcom_icc_bcm*bcm=node->bcms[j];
			bool member=false;
			for(size_t k=0;bcm&&k<bcm->num_nodes;k++)if(bcm->nodes[k]==node)member=true;
			fixture_check(bcm&&member,"invalid BCM membership on %s",node->name);
		}
	}
	for(size_t i=0;i<result->num_providers;i++){
		const qcom_icc_provider_view*p=&result->providers[i];
		int length;
		const fdt32_t*voters=fdt_getprop(tree,p->node,"qcom,bcm-voters",&length);
		if(voters){
			fixture_check(length>0&&!(length%sizeof(*voters)),"bad voter list on %s",
				p->expected->compatible);
			for(int j=0;voters&&j<length/(int)sizeof(*voters);j++){
				int voter=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(voters[j]));
				fixture_check(voter>=0&&fdt_node_check_compatible(tree,voter,"qcom,bcm-voter")==0,
					"bad voter phandle on %s",p->expected->compatible);
			}
		}
	}
	/* Local ID zero is valid and must continue to select array slot zero. */
	for(size_t i=0;i<result->num_providers;i++){
		const qcom_icc_provider_view*p=&result->providers[i];
		qcom_icc_provider qp={.desc=p->desc};
		icc_provider provider={
			.cells=2,.nodes=(void**)p->desc->nodes,.num_nodes=p->desc->num_nodes,.data=&qp,
		};
		icc_endpoint endpoint={0};
		uint32_t args[2]={0,QCOM_ICC_TAG_ALWAYS};
		if(!p->desc->nodes[0])continue;
		fixture_check(!qcom_icc_xlate(&provider,args,ARRAY_SIZE(args),&endpoint)&&
			endpoint.node==p->desc->nodes[0],"local ID zero failed on %s",p->expected->compatible);
	}
	int depth=0;
	for(int node=fdt_next_node(tree,0,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		of_node consumer={.fdt=&tree,.node=node};
		int arguments;
		if(!fdt_is_enabled(tree,node))continue;
		if(!fdt_getprop(tree,node,"interconnects",NULL))continue;
		arguments=of_count_phandle_with_args(&consumer,"interconnects","#interconnect-cells");
		fixture_check(arguments>=0&&!(arguments%2),"invalid interconnect list on node %d",node);
		if(arguments<0||arguments%2)continue;
		result->consumers++;
		for(int index=0;index<arguments;index+=2){
			of_phandle_args source,destination;
			qcom_icc_provider_view*source_provider;
			qcom_icc_provider_view*destination_provider;
			qcom_icc_provider source_qp,destination_qp;
			icc_provider source_api,destination_api;
			icc_endpoint source_endpoint={0},destination_endpoint={0};
			uint32_t tags;
			int r=of_parse_phandle_with_args(&consumer,"interconnects","#interconnect-cells",index,&source);
			if(!r)r=of_parse_phandle_with_args(
				&consumer,"interconnects","#interconnect-cells",index+1,&destination);
			fixture_check(!r,"cannot parse interconnect pair on node %d",node);
			if(r)continue;
			source_provider=fixture_provider(result,source.node.node);
			destination_provider=fixture_provider(result,destination.node.node);
			if(!source_provider||!destination_provider)continue;
			source_qp=(qcom_icc_provider){.desc=source_provider->desc};
			destination_qp=(qcom_icc_provider){.desc=destination_provider->desc};
			source_api=(icc_provider){.cells=source.args_count,.nodes=(void**)source_provider->desc->nodes,
				.num_nodes=source_provider->desc->num_nodes,.data=&source_qp};
			destination_api=(icc_provider){.cells=destination.args_count,
				.nodes=(void**)destination_provider->desc->nodes,
				.num_nodes=destination_provider->desc->num_nodes,.data=&destination_qp};
			r=qcom_icc_xlate(&source_api,source.args,source.args_count,&source_endpoint);
			if(!r)r=qcom_icc_xlate(
				&destination_api,destination.args,destination.args_count,&destination_endpoint);
			fixture_check(!r,"cannot translate consumer %d pair %d",node,index/2);
			if(r)continue;
			tags=source_endpoint.tag|destination_endpoint.tag;
			fixture_check(!(tags&~0xfU),
				"unknown interconnect tag %#x/%#x (%u/%u cells) on %s",source_endpoint.tag,
				destination_endpoint.tag,source.args_count,destination.args_count,
				fdt_get_name(tree,node,NULL));
			fixture_check(fixture_route(result,source_endpoint.node,destination_endpoint.node),
				"no fabric route for consumer %d pair %d",node,index/2);
			result->specifiers++;
		}
	}
	#undef fixture_check
	return (int)bad;
}

static int fixture_routes(const qcom_icc_expected_route*routes,size_t count,qcom_icc_fixture_result*result){
	unsigned passed=0,failed=0;
	for(size_t i=0;i<count;i++){
		qcom_icc_node*source=fixture_node(result,routes[i].source);
		qcom_icc_node*destination=fixture_node(result,routes[i].destination);
		if(fixture_route(result,source,destination))passed++;
		else{
			failed++;
			log_error("ICC DT: no %s to %s route",routes[i].source,routes[i].destination);
		}
	}
	log_info("ICC DT: %u expected routes passed",passed);
	return (int)failed;
}

static int fixture_mutations(fdt tree,const qcom_icc_expected_fabric*expected,size_t count,
	qcom_icc_fixture_result*result){
	unsigned passed=0,failed=0;
	int size=fdt_totalsize(tree),depth=0;
	void*copy=zalloc(size);
	if(!copy)return 1;
	memcpy(copy,tree,size);
	fdt mutant=copy;
	for(int node=fdt_next_node(tree,0,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		int length;
		of_node consumer={.fdt=&tree,.node=node};
		of_phandle_args source,destination;
		qcom_icc_provider_view*source_provider,*destination_provider;
		if(!fdt_is_enabled(tree,node))continue;
		const struct fdt_property*property=fdt_get_property(tree,node,"interconnects",&length);
		if(!property||length<2*(int)sizeof(fdt32_t))continue;
		if(of_parse_phandle_with_args(&consumer,"interconnects","#interconnect-cells",0,&source))
			continue;
		if(of_parse_phandle_with_args(&consumer,"interconnects","#interconnect-cells",1,&destination))
			continue;
		source_provider=fixture_provider(result,source.node.node);
		destination_provider=fixture_provider(result,destination.node.node);
		if(!source_provider||!destination_provider)continue;
		fdt32_t*values=(fdt32_t*)(uintptr_t)property->data;
		values=(fdt32_t*)(uintptr_t)fdt_get_property(mutant,node,"interconnects",NULL)->data;
		values[1]=cpu_to_fdt32(0x7fffffffU);
		if(fixture_validate(mutant,expected,count,result,false)>0)passed++;
		else{failed++;log_error("ICC DT: an out-of-range consumer ID was accepted");}
		break;
	}
	memcpy(copy,tree,size);
	for(size_t i=0;i<count;i++){
		int node=fdt_node_offset_by_compatible(mutant,-1,expected[i].compatible);
		int length;
		if(node<0||!fdt_getprop(mutant,node,"qcom,bcm-voters",&length))continue;
		if(length!=sizeof(fdt32_t)||fdt_setprop_inplace_u32(mutant,node,"qcom,bcm-voters",0xdeadbeefU)){
			failed++;
			break;
		}
		if(fixture_validate(mutant,expected,count,result,false)>0)passed++;
		else{failed++;log_error("ICC DT: an invalid voter phandle was accepted");}
		break;
	}
	free(copy);
	log_info("ICC DT: %u mutation checks passed, %u failed",passed,failed);
	return (int)failed;
}

static int fixture_soc(const char*soc,const qcom_icc_expected_fabric*expected,size_t expected_count,
	const qcom_icc_expected_route*routes,size_t route_count,unsigned*passed,unsigned*failed){
	char path[64];
	fdt tree=NULL;
	size_t size=0;
	qcom_icc_fixture_result*result=zalloc(sizeof(*result));
	int errors=0,r;
	snprintf(path,sizeof(path),"/tests/icc/%s-mainline.dtb",soc);
	if(!result)return ENOMEM;
	if((r=fixture_read(path,&tree,&size))!=0){
		if(r==ENOENT&&!fixture_explicit()){
			log_info("ICC DT: %s external DT not tested",soc);
			free(result);
			return 0;
		}
		log_error("ICC DT: cannot load %s: %s",path,strerror(r));
		(*failed)++;
		free(result);
		return r;
	}
	errors+=fixture_validate(tree,expected,expected_count,result,true);
	errors+=fixture_routes(routes,route_count,result);
	errors+=fixture_mutations(tree,expected,expected_count,result);
	if(errors){
		(*failed)++;
		log_error("ICC DT: %s has %d errors",soc,errors);
	}else{
		(*passed)++;
		log_info("ICC DT: %s %zu providers, %zu nodes, %zu consumers, %zu paths, %zu bytes",
			soc,result->num_providers,result->num_nodes,result->consumers,result->specifiers,size);
	}
	mm_mem_free(tree);
	free(result);
	return errors?EIO:0;
}

static int fixture_l3_soc(const qcom_l3_expected_fixture*expected,
	unsigned*passed,unsigned*failed){
	char path[64];
	fdt tree=NULL;
	size_t size=0,required=0;
	uint64_t base=0,length=0;
	uint32_t cells=0;
	const driver*drv;
	of_match*match=NULL;
	unsigned good=0,bad=0;
	int errors=0,r;
	snprintf(path,sizeof(path),"/tests/icc/%s-mainline.dtb",expected->soc);
	if((r=fixture_read(path,&tree,&size))!=0){
		if(r==ENOENT&&!fixture_explicit()){
			log_info("ICC L3 DT: %s external DT not tested",expected->soc);
			return 0;
		}
		log_error("ICC L3 DT: cannot load %s: %s",path,strerror(r));
		(*failed)++;
		return r;
	}
	#define l3_check(c,...) do{ \
		if(c)good++; \
		else{bad++;log_error("ICC L3 DT: " __VA_ARGS__);} \
	}while(0)
	int node=fdt_node_offset_by_compatible(tree,-1,expected->compatible);
	l3_check(node>=0,"missing L3 node %s",expected->compatible);
	if(node>=0){
		of_node l3_node={.fdt=&tree,.node=node};
		drv=driver_find_by_node(tree,node,&match);
		l3_check(drv&&!strcmp(drv->id,"qcom-osm-l3"),
			"wrong driver for %s",expected->compatible);
		l3_check(match&&match->compatible&&!strcmp(match->compatible,expected->match),
			"%s matched %s, expected %s",expected->compatible,
			match&&match->compatible?match->compatible:"nothing",expected->match);
		l3_check(of_get_reg(&l3_node,0,&base,&length)&&length>0,
			"invalid L3 reg on %s",expected->soc);
		l3_check(!of_read_u32(&l3_node,"#interconnect-cells",&cells)&&cells==1,
			"wrong L3 cell count on %s",expected->soc);
		l3_check(!qcom_l3_layout_range(expected->reg_freq_lut,expected->row_size,
			expected->reg_perf_state,&required),"invalid L3 layout on %s",expected->soc);
		l3_check(length>=required,"L3 reg too small on %s: %llu < %zu",
			expected->soc,(unsigned long long)length,required);
	}
	#undef l3_check
	if(bad){
		(*failed)++;
		log_error("ICC L3 DT: %s has %u errors",expected->soc,bad);
		errors=1;
	}else{
		(*passed)++;
		log_info("ICC L3 DT: %s matched %s with %llu-byte reg",expected->soc,
			expected->match,(unsigned long long)length);
	}
	mm_mem_free(tree);
	(void)good;
	return errors?EIO:0;
}

static const qcom_l3_expected_fixture qcom_l3_expected[]={
	{"sdm845","qcom,sdm845-osm-l3","qcom,sdm845-osm-l3",
		QCOM_OSM_LUT_ROW_SIZE,QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_REG_PERF_STATE},
	{"sm8150","qcom,sm8150-osm-l3","qcom,sm8150-osm-l3",
		QCOM_OSM_LUT_ROW_SIZE,QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_REG_PERF_STATE},
	{"sc8180x","qcom,sc8180x-osm-l3","qcom,sc8180x-osm-l3",
		QCOM_OSM_LUT_ROW_SIZE,QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_REG_PERF_STATE},
	{"sm8250","qcom,sm8250-epss-l3","qcom,sm8250-epss-l3",
		QCOM_EPSS_LUT_ROW_SIZE,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_REG_PERF_STATE},
	{"sc7280","qcom,sc7280-epss-l3","qcom,sc7280-epss-l3",
		QCOM_EPSS_LUT_ROW_SIZE,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_REG_PERF_STATE},
	{"sc8280xp","qcom,sc8280xp-epss-l3","qcom,epss-l3",
		QCOM_EPSS_LUT_ROW_SIZE,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_REG_L3_VOTE},
	{"sm8550","qcom,sm8550-epss-l3","qcom,epss-l3",
		QCOM_EPSS_LUT_ROW_SIZE,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_REG_L3_VOTE},
	{"sm8650","qcom,sm8650-epss-l3","qcom,epss-l3",
		QCOM_EPSS_LUT_ROW_SIZE,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_REG_L3_VOTE},
};

static int qcom_icc_dt_selftest(void){
	unsigned passed=0,failed=0;
	int r=fixture_soc("sdm845",sdm845_expected_fabrics,ARRAY_SIZE(sdm845_expected_fabrics),
		sdm845_expected_routes,ARRAY_SIZE(sdm845_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sc8180x",sc8180x_expected_fabrics,ARRAY_SIZE(sc8180x_expected_fabrics),
		sc8180x_expected_routes,ARRAY_SIZE(sc8180x_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8150",sm8150_expected_fabrics,ARRAY_SIZE(sm8150_expected_fabrics),
		sm8150_expected_routes,ARRAY_SIZE(sm8150_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8250",sm8250_expected_fabrics,ARRAY_SIZE(sm8250_expected_fabrics),
		sm8250_expected_routes,ARRAY_SIZE(sm8250_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sc7280",sc7280_expected_fabrics,ARRAY_SIZE(sc7280_expected_fabrics),
		sc7280_expected_routes,ARRAY_SIZE(sc7280_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sc8280xp",sc8280xp_expected_fabrics,
		ARRAY_SIZE(sc8280xp_expected_fabrics),sc8280xp_expected_routes,
		ARRAY_SIZE(sc8280xp_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8350",sm8350_expected_fabrics,ARRAY_SIZE(sm8350_expected_fabrics),
		sm8350_expected_routes,ARRAY_SIZE(sm8350_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8450",sm8450_expected_fabrics,ARRAY_SIZE(sm8450_expected_fabrics),
		sm8450_expected_routes,ARRAY_SIZE(sm8450_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("x1e80100",x1e80100_expected_fabrics,
		ARRAY_SIZE(x1e80100_expected_fabrics),x1e80100_expected_routes,
		ARRAY_SIZE(x1e80100_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("glymur",glymur_expected_fabrics,ARRAY_SIZE(glymur_expected_fabrics),
		glymur_expected_routes,ARRAY_SIZE(glymur_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("milos",milos_expected_fabrics,ARRAY_SIZE(milos_expected_fabrics),
		milos_expected_routes,ARRAY_SIZE(milos_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("maili",maili_expected_fabrics,ARRAY_SIZE(maili_expected_fabrics),
		maili_expected_routes,ARRAY_SIZE(maili_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("hawi",hawi_expected_fabrics,ARRAY_SIZE(hawi_expected_fabrics),
		hawi_expected_routes,ARRAY_SIZE(hawi_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8550",sm8550_expected_fabrics,ARRAY_SIZE(sm8550_expected_fabrics),
		sm8550_expected_routes,ARRAY_SIZE(sm8550_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8650",sm8650_expected_fabrics,ARRAY_SIZE(sm8650_expected_fabrics),
		sm8650_expected_routes,ARRAY_SIZE(sm8650_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("kaanapali",kaanapali_expected_fabrics,
		ARRAY_SIZE(kaanapali_expected_fabrics),kaanapali_expected_routes,
		ARRAY_SIZE(kaanapali_expected_routes),&passed,&failed);
	if(!r)r=fixture_soc("sm8750",sm8750_expected_fabrics,ARRAY_SIZE(sm8750_expected_fabrics),
		sm8750_expected_routes,ARRAY_SIZE(sm8750_expected_routes),&passed,&failed);
	for(size_t i=0;i<ARRAY_SIZE(qcom_l3_expected);i++){
		int l3=fixture_l3_soc(&qcom_l3_expected[i],&passed,&failed);
		if(l3&&!r)r=l3;
	}
	log_info("=== Qualcomm interconnect DT self test: %u passed, %u failed ===",passed,failed);
	return r?r:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_icc_dt,"qcom-icc-dt",
	"Qualcomm interconnect device tree binding and route self test",qcom_icc_dt_selftest,SELFTEST_DEFAULT);
