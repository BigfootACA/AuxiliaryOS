/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-msm-bus"
#include"icc-rpmh/icc-rpmh.h"
#include<kernel/core/of.h>
#include"msm-bus.h"

typedef struct legacy_node{
	int offset;
	uint32_t id;
	bool selected;
	qcom_icc_node*node;
}legacy_node;

typedef struct legacy_ref{
	uint32_t handle;
	int offset;
}legacy_ref;

typedef struct legacy_tree{
	fdt tree;
	legacy_ref*refs;
	size_t count;
}legacy_tree;

static int legacy_offset(const legacy_tree*index,uint32_t handle){
	if(handle)for(size_t i=0;i<index->count;i++)
		if(index->refs[i].handle==handle)return index->refs[i].offset;
	return -1;
}

static int legacy_u32(fdt tree,int node,const char*name,uint32_t*value){
	int length;
	const fdt32_t*property=fdt_getprop(tree,node,name,&length);
	if(!property)return ENOENT;
	if(length!=sizeof(*property))return EINVAL;
	*value=fdt32_to_cpu(*property);
	return 0;
}

static const char*legacy_string(fdt tree,int node,const char*name){
	int length;
	const char*value=fdt_getprop(tree,node,name,&length);
	return value&&length>1&&memchr(value,0,(size_t)length)?value:NULL;
}

static int legacy_index(legacy_node*nodes,size_t count,int offset){
	for(size_t i=0;i<count;i++)if(nodes[i].offset==offset)return (int)i;
	return -1;
}

static int legacy_id(legacy_node*nodes,size_t count,uint32_t id){
	for(size_t i=0;i<count;i++)if(nodes[i].id==id)return (int)i;
	return -1;
}

static int legacy_label(fdt tree,legacy_node*nodes,size_t count,const char*label,uint32_t*id){
	bool found=false;
	if(!label)return EINVAL;
	for(size_t i=0;i<count;i++){
		const char*name=legacy_string(tree,nodes[i].offset,"label");
		if(!name||strcmp(name,label))continue;
		if(found)return EEXIST;
		*id=nodes[i].id;
		found=true;
	}
	return found?0:ENODEV;
}

static int legacy_select(const legacy_tree*index,legacy_node*nodes,size_t count,uint32_t source,uint32_t destination){
	fdt tree=index->tree;
	int from=legacy_id(nodes,count,source),to=legacy_id(nodes,count,destination);
	int*queue=NULL,*previous=NULL;
	size_t head=0,tail=0;
	int r=ENODEV;
	if(from<0||to<0)return ENODEV;
	queue=malloc(count*sizeof(*queue));
	previous=malloc(count*sizeof(*previous));
	if(!queue||!previous){r=ENOMEM;goto done;}
	for(size_t i=0;i<count;i++)previous[i]=-1;
	previous[from]=from;
	queue[tail++]=from;
	while(head<tail&&previous[to]<0){
		int current=queue[head++],length;
		const fdt32_t*links=fdt_getprop(tree,nodes[current].offset,"qcom,connections",&length);
		if(!links)continue;
		if(length<0||length%sizeof(*links)){r=EINVAL;goto done;}
		for(size_t i=0;i<(size_t)length/sizeof(*links);i++){
			int offset=legacy_offset(index,fdt32_to_cpu(links[i]));
			int next=legacy_index(nodes,count,offset);
			if(next<0){r=EINVAL;goto done;}
			if(previous[next]>=0)continue;
			previous[next]=current;
			queue[tail++]=next;
		}
	}
	if(previous[to]<0)goto done;
	for(int at=to;;at=previous[at]){
		nodes[at].selected=true;
		if(at==from)break;
	}
	r=0;
done:
	free(previous);
	free(queue);
	return r;
}

static int legacy_nodes(const legacy_tree*index,legacy_node*records,size_t count,qcom_icc_legacy_provider*provider){
	fdt tree=index->tree;
	size_t selected=0;
	for(size_t i=0;i<count;i++)if(records[i].selected)selected++;
	provider->nodes=zalloc(selected*sizeof(*provider->nodes));
	provider->ids=zalloc(selected*sizeof(*provider->ids));
	if(!provider->nodes||!provider->ids)return ENOMEM;
	provider->desc.nodes=provider->nodes;
	provider->desc.downstream_ids=provider->ids;
	for(size_t i=0;i<count;i++)if(records[i].selected){
		uint32_t width,ports=1,fabric;
		int node=records[i].offset,length;
		const fdt32_t*links=fdt_getprop(tree,node,"qcom,connections",&length);
		if(links&&(length<0||length%sizeof(*links)))return EINVAL;
		size_t num_links=links?(size_t)length/sizeof(*links):0;
		if(num_links>QCOM_ICC_MAX_LINKS)return EOVERFLOW;
		if(legacy_u32(tree,node,"qcom,buswidth",&width)||!width||width>UINT16_MAX)return EINVAL;
		int r=legacy_u32(tree,node,"qcom,agg-ports",&ports);
		if((r&&r!=ENOENT)||!ports||ports>UINT16_MAX)return EINVAL;
		if(legacy_u32(tree,node,"qcom,bus-dev",&fabric))return EINVAL;
		int fab=legacy_offset(index,fabric);
		if(fab<0||!fdt_getprop(tree,fab,"qcom,fab-dev",NULL))return EINVAL;
		qcom_icc_node*entry=zalloc(sizeof(*entry)+num_links*sizeof(*entry->link_nodes));
		if(!entry)return ENOMEM;
		entry->name=legacy_string(tree,node,"label");
		entry->buswidth=(uint16_t)width,entry->channels=(uint16_t)ports;
		records[i].node=entry;
		size_t at=provider->desc.num_nodes++;
		provider->nodes[at]=entry;
		provider->ids[at]=(qcom_icc_id_map){.id=(uint16_t)records[i].id,.node=(uint16_t)at};
		provider->desc.num_downstream_ids++;
		if(!entry->name)return EINVAL;
	}
	for(size_t i=0;i<count;i++)if(records[i].selected){
		int length;
		const fdt32_t*links=fdt_getprop(tree,records[i].offset,"qcom,connections",&length);
		if(!links)continue;
		for(size_t j=0;j<(size_t)length/sizeof(*links);j++){
			int next=legacy_index(records,count,legacy_offset(index,fdt32_to_cpu(links[j])));
			if(next<0)return EINVAL;
			if(records[next].selected)
				records[i].node->link_nodes[records[i].node->num_links++]=records[next].node;
		}
	}
	return 0;
}

static const qcom_icc_bcm*legacy_template(const qcom_icc_legacy_config*config,const char*name){
	for(const of_match*match=config->templates;match&&match->compatible;match++){
		const qcom_icc_desc*desc=match->data;
		for(size_t i=0;desc&&i<desc->num_bcms;i++)
			if(desc->bcms[i]&&!strcmp(desc->bcms[i]->name,name))return desc->bcms[i];
	}
	return NULL;
}

static int legacy_bcms(const legacy_tree*index,int parent,legacy_node*records,size_t count,qcom_icc_legacy_provider*provider,const qcom_icc_legacy_config*config){
	fdt tree=index->tree;
	for(size_t i=0;i<count;i++)if(records[i].selected){
		int length;
		const fdt32_t*refs=fdt_getprop(tree,records[i].offset,"qcom,bcms",&length);
		if(!refs)continue;
		if(length<0||length%sizeof(*refs)||(size_t)length/sizeof(*refs)>QCOM_ICC_MAX_BCM_PER_NODE)return EINVAL;
		for(size_t j=0;j<(size_t)length/sizeof(*refs);j++){
			int node=legacy_offset(index,fdt32_to_cpu(refs[j]));
			if(node<0||of_parent_offset(tree,node)!=parent||!fdt_getprop(tree,node,"qcom,bcm-dev",NULL))return EINVAL;
		}
	}
	provider->bcms=zalloc(QCOM_ICC_MAX_BCMS*sizeof(*provider->bcms));
	if(!provider->bcms)return ENOMEM;
	provider->desc.bcms=provider->bcms;
	for(int node=fdt_first_subnode(tree,parent);node>=0;node=fdt_next_subnode(tree,node)){
		if(!fdt_getprop(tree,node,"qcom,bcm-dev",NULL))continue;
		uint32_t handle=fdt_get_phandle(tree,node);
		bool members[QCOM_ICC_MAX_LINKS]={0};
		size_t num_members=0;
		if(provider->desc.num_nodes>ARRAY_SIZE(members))return EOVERFLOW;
		for(size_t i=0;i<count;i++)if(records[i].selected){
			int length;
			const fdt32_t*refs=fdt_getprop(tree,records[i].offset,"qcom,bcms",&length);
			if(!refs)continue;
			if(length<0||length%sizeof(*refs))return EINVAL;
			for(size_t j=0;j<(size_t)length/sizeof(*refs);j++)if(fdt32_to_cpu(refs[j])==handle){
				for(size_t k=0;k<provider->desc.num_nodes;k++)if(provider->nodes[k]==records[i].node){
					if(!members[k])members[k]=true,num_members++;
					break;
				}
			}
		}
		if(!num_members)continue;
		uint32_t rsc;
		if(legacy_u32(tree,node,"qcom,rscs",&rsc))return EINVAL;
		int rsc_node=legacy_offset(index,rsc);
		const char*rsc_name=legacy_string(tree,rsc_node,"label");
		if(!rsc_name||strcmp(rsc_name,"apps_rsc"))return ENOTSUP;
		const char*name=legacy_string(tree,node,"qcom,bcm-name");
		const qcom_icc_bcm*template=name?legacy_template(config,name):NULL;
		if(!template)return ENODEV;
		if(provider->desc.num_bcms>=QCOM_ICC_MAX_BCMS)return EOVERFLOW;
		qcom_icc_bcm*bcm=zalloc(sizeof(*bcm)+num_members*sizeof(*bcm->nodes));
		if(!bcm)return ENOMEM;
		bcm->name=name,bcm->vote_scale=template->vote_scale;
		bcm->keepalive=template->keepalive,bcm->enable_mask=template->enable_mask;
		for(size_t i=0;i<provider->desc.num_nodes;i++)if(members[i])bcm->nodes[bcm->num_nodes++]=provider->nodes[i];
		provider->bcms[provider->desc.num_bcms++]=bcm;
	}
	return provider->desc.num_bcms?0:ENODEV;
}

void qcom_icc_legacy_free(qcom_icc_legacy_provider*provider){
	if(!provider||provider->core.registered)return;
	for(size_t i=0;i<provider->desc.num_bcms;i++)free(provider->bcms[i]);
	for(size_t i=0;i<provider->desc.num_nodes;i++)free(provider->nodes[i]);
	free(provider->bcms);
	free(provider->nodes);
	free(provider->ids);
	free(provider->paths);
	memzero(provider,sizeof(*provider));
}

int qcom_icc_legacy_parse(device*dev,qcom_icc_legacy_provider*provider,const qcom_icc_legacy_config*config){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	legacy_node*records=NULL;
	legacy_tree index={.tree=tree};
	size_t count=0,capacity=0,children=0;
	int r=EINVAL;
	if(!tree||!provider||!config||!config->paths||!config->num_paths)return EINVAL;
	if(config->num_paths>SIZE_MAX/sizeof(*provider->paths))return EOVERFLOW;
	if(provider->core.registered||provider->nodes||provider->bcms||provider->ids||provider->paths)return EBUSY;
	for(int node=fdt_first_subnode(tree,dev->of.node);node>=0;node=fdt_next_subnode(tree,node)){
		children++;
		if(fdt_getprop(tree,node,"qcom,bus-dev",NULL))capacity++;
	}
	if(!capacity||children>UINT16_MAX)return EINVAL;
	if(!(records=zalloc(capacity*sizeof(*records))))return ENOMEM;
	if(!(index.refs=zalloc(children*sizeof(*index.refs)))){free(records);return ENOMEM;}
	for(int node=fdt_first_subnode(tree,dev->of.node);node>=0;node=fdt_next_subnode(tree,node)){
		uint32_t handle=fdt_get_phandle(tree,node);
		if(handle){
			if(legacy_offset(&index,handle)>=0)goto done;
			index.refs[index.count++]=(legacy_ref){.handle=handle,.offset=node};
		}
		if(!fdt_getprop(tree,node,"qcom,bus-dev",NULL))continue;
		uint32_t id;
		if(legacy_u32(tree,node,"cell-id",&id)||id>UINT16_MAX)goto done;
		if(legacy_id(records,count,id)>=0)goto done;
		size_t at=count++;
		while(at&&records[at-1].id>id){records[at]=records[at-1];at--;}
		records[at]=(legacy_node){.offset=node,.id=id};
	}
	if(!(provider->paths=zalloc(config->num_paths*sizeof(*provider->paths)))){r=ENOMEM;goto done;}
	for(size_t i=0;i<config->num_paths;i++){
		const qcom_icc_legacy_route*route=&config->paths[i];
		qcom_icc_legacy_path*path=&provider->paths[i];
		if(!route->name){r=EINVAL;goto done;}
		if((r=legacy_label(tree,records,count,route->master,&path->master))||
			(r=legacy_label(tree,records,count,route->slave,&path->slave))||
			(r=legacy_label(tree,records,count,route->source,&path->source))||
			(r=legacy_label(tree,records,count,route->destination,&path->destination)))goto done;
		path->name=route->name;
		if((r=legacy_select(&index,records,count,path->source,path->destination))!=0)goto done;
	}
	if((r=legacy_nodes(&index,records,count,provider))!=0)goto done;
	if((r=legacy_bcms(&index,dev->of.node,records,count,provider,config))!=0)goto done;
	provider->desc.legacy_paths=provider->paths;
	provider->desc.num_legacy_paths=config->num_paths;
done:
	free(index.refs);
	free(records);
	if(r)qcom_icc_legacy_free(provider);
	return r;
}

int qcom_icc_legacy_probe(device*dev,const qcom_icc_legacy_config*config){
	qcom_icc_legacy_provider*provider=dev?dev->data:NULL;
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int r;
	if(!provider||!tree||!config||fdt_node_check_compatible(tree,0,config->soc))return ENODEV;
	if((r=qcom_icc_legacy_parse(dev,provider,config))!=0)return r;
	if((r=qcom_icc_rpmh_probe_desc(dev,&provider->desc))!=0)qcom_icc_legacy_free(provider);
	return r;
}

int qcom_icc_legacy_remove(device*dev){
	qcom_icc_legacy_provider*provider=dev?dev->data:NULL;
	int r;
	if(!provider)return EINVAL;
	if((r=qcom_icc_rpmh_remove(dev))!=0)return r;
	qcom_icc_legacy_free(provider);
	return 0;
}
