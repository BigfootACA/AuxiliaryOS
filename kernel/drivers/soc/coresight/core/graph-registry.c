/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* CoreSight DT graph parsing and component registry. */

#define TAG "coresight"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/soc/coresight.h>
#include<platform.h>
#include"coresight-core.h"

spinlock coresight_lock_global=spinlock_initiator;
coresight_device*coresight_devices;
uint64_t coresight_trace_ids[2];

static bool coresight_name(fdt tree,int node,const char*prefix){
	const char*name=fdt_get_name(tree,node,NULL);
	size_t length;
	if(!name||!prefix)return false;
	length=strlen(prefix);
	return strncmp(name,prefix,length)==0&&(name[length]==0||name[length]=='@');
}

static bool coresight_port_name(fdt tree,int node){
	return coresight_name(tree,node,"port")||coresight_name(tree,node,"in-port")||coresight_name(tree,node,"out-port");
}

static unsigned coresight_graph_reg(fdt tree,int node){
	uint32_t value=0;
	if(fdt_getprop_u32(tree,node,"reg",0,&value)<0)value=0;
	return value;
}

static bool coresight_is_slave_port(fdt tree,int port){
	int endpoint;
	if(fdt_getprop(tree,port,"slave-mode",NULL))return true;
	fdt_for_each_subnode(endpoint,tree,port)
		if(coresight_name(tree,endpoint,"endpoint")&&fdt_getprop(tree,endpoint,"slave-mode",NULL))return true;
	return false;
}

static int coresight_remote_component(fdt tree,fdt*holder,int endpoint,coresight_connection*connection){
	uint32_t phandle;
	int remote,port,parent,component;
	if(fdt_getprop_u32(tree,endpoint,"remote-endpoint",0,&phandle)<0||!phandle)return ENOENT;
	if(of_find_node_offset_by_phandle(tree,phandle,&remote)!=0)return ENOENT;
	port=fdt_parent_offset(tree,remote);
	if(port<0||!coresight_port_name(tree,port))return EINVAL;
	parent=fdt_parent_offset(tree,port);
	if(parent<0)return EINVAL;
	if(coresight_name(tree,port,"port")&&
		(coresight_name(tree,parent,"in-ports")||coresight_name(tree,parent,"out-ports")||coresight_name(tree,parent,"ports")))
		component=fdt_parent_offset(tree,parent);
	else component=parent;
	if(component<0)return EINVAL;
	connection->holder=holder;
	connection->remote_node=component;
	connection->remote_in_port=coresight_graph_reg(tree,port);
	return 0;
}

static int coresight_count_port(fdt tree,int port){
	int endpoint,count=0;
	fdt_for_each_subnode(endpoint,tree,port)
		if(coresight_name(tree,endpoint,"endpoint")&&fdt_getprop(tree,endpoint,"remote-endpoint",NULL))count++;
	return count;
}

static int coresight_graph_count(device*dev,int*container,bool*single,bool*legacy){
	fdt tree;
	int node,count=0;
	if(!dev||!container||!single||!legacy||!(tree=of_node_get_fdt(&dev->of)))return -EINVAL;
	*container=-1;
	*single=false;
	*legacy=false;
	fdt_for_each_subnode(node,tree,dev->of.node)if(coresight_name(tree,node,"out-ports")){
		*container=node;
		break;
	}
	if(*container<0)fdt_for_each_subnode(node,tree,dev->of.node)if(coresight_name(tree,node,"out-port")){
		*container=node;
		*single=true;
		break;
	}
	if(*container<0)fdt_for_each_subnode(node,tree,dev->of.node)if(coresight_name(tree,node,"ports")){
		*container=node;
		*legacy=true;
		break;
	}
	if(*container<0){
		*container=dev->of.node;
		*legacy=true;
	}
	if(*single)return coresight_count_port(tree,*container);
	fdt_for_each_subnode(node,tree,*container){
		if(!coresight_name(tree,node,"port"))continue;
		if(*legacy&&coresight_is_slave_port(tree,node))continue;
		count+=coresight_count_port(tree,node);
	}
	return count;
}

static int coresight_fill_port(device*dev,int port,coresight_connection*connections,size_t count,size_t*used){
	fdt tree=of_node_get_fdt(&dev->of);
	int endpoint,r;
	unsigned out_port=coresight_graph_reg(tree,port);
	fdt_for_each_subnode(endpoint,tree,port){
		coresight_connection*connection;
		if(!coresight_name(tree,endpoint,"endpoint")||!fdt_getprop(tree,endpoint,"remote-endpoint",NULL))continue;
		if(*used>=count)return EOVERFLOW;
		connection=&connections[(*used)++];
		memzero(connection,sizeof(*connection));
		connection->local_out_port=out_port;
		if((r=coresight_remote_component(tree,dev->of.fdt,endpoint,connection))!=0)return r;
	}
	return 0;
}

int coresight_parse_graph(device*dev,coresight_connection**connections,size_t*connection_count){
	bool single,legacy;
	coresight_connection*result=NULL;
	fdt tree;
	size_t used=0;
	int container,port,count,r;
	if(!dev||!connections||!connection_count||!(tree=of_node_get_fdt(&dev->of)))return EINVAL;
	count=coresight_graph_count(dev,&container,&single,&legacy);
	if(count<0)return -count;
	if(count){
		result=zalloc((size_t)count*sizeof(*result));
		if(!result)return ENOMEM;
	}
	if(single)r=coresight_fill_port(dev,container,result,(size_t)count,&used);
	else{
		r=0;
		fdt_for_each_subnode(port,tree,container){
			if(!coresight_name(tree,port,"port"))continue;
			if(legacy&&coresight_is_slave_port(tree,port))continue;
			if((r=coresight_fill_port(dev,port,result,(size_t)count,&used))!=0)break;
		}
	}
	if(r||used!=(size_t)count){
		free(result);
		return r?:EINVAL;
	}
	*connections=result;
	*connection_count=used;
	return 0;
}

static bool coresight_ops_valid(const coresight_desc*desc){
	if(!desc||!desc->dev||!desc->ops)return false;
	switch(desc->type){
		case CORESIGHT_DEV_SOURCE:
			return desc->ops->source_enable&&desc->ops->source_disable;
		case CORESIGHT_DEV_LINK:
			return desc->ops->link_enable&&desc->ops->link_disable;
		case CORESIGHT_DEV_SINK:
			return desc->ops->sink_enable&&desc->ops->sink_disable;
		case CORESIGHT_DEV_LINKSINK:
			return desc->ops->link_enable&&desc->ops->link_disable&&desc->ops->sink_enable&&desc->ops->sink_disable;
	}
	return false;
}

coresight_device*coresight_register(const coresight_desc*desc){
	coresight_device*csdev,*iterator;
	int r;
	if(unlikely(!coresight_ops_valid(desc))){
		SETERR(EINVAL);
		return NULL;
	}
	csdev=zalloc(sizeof(*csdev));
	if(unlikely(!csdev)){
		SETERR(ENOMEM);
		return NULL;
	}
	csdev->dev=desc->dev;
	csdev->amba=desc->amba;
	csdev->type=desc->type;
	csdev->ops=desc->ops;
	csdev->private=desc->private;
	if((r=coresight_parse_graph(desc->dev,&csdev->connections,&csdev->connection_count))!=0){
		free(csdev);
		SETERR(r);
		return NULL;
	}
	spinlock_lock(&coresight_lock_global);
	for(iterator=coresight_devices;iterator;iterator=iterator->next)
		if(iterator->dev==desc->dev||(iterator->dev->of.fdt==desc->dev->of.fdt&&iterator->dev->of.node==desc->dev->of.node))break;
	if(iterator){
		spinlock_unlock(&coresight_lock_global);
		free(csdev->connections);
		free(csdev);
		SETERR(EEXIST);
		return NULL;
	}
	csdev->registered=true;
	csdev->next=coresight_devices;
	coresight_devices=csdev;
	spinlock_unlock(&coresight_lock_global);
	dev_dbg(desc->dev,"registered CoreSight component with %u output(s)",(unsigned)csdev->connection_count);
	return csdev;
}

int coresight_unregister(coresight_device*csdev){
	coresight_device**at;
	if(unlikely(!csdev))return EINVAL;
	spinlock_lock(&coresight_lock_global);
	if(!csdev->registered){
		spinlock_unlock(&coresight_lock_global);
		return ENOENT;
	}
	if(csdev->active_paths){
		spinlock_unlock(&coresight_lock_global);
		return EBUSY;
	}
	for(at=&coresight_devices;*at&&*at!=csdev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&coresight_lock_global);
		return ENOENT;
	}
	*at=csdev->next;
	csdev->registered=false;
	csdev->next=NULL;
	spinlock_unlock(&coresight_lock_global);
	free(csdev->connections);
	free(csdev);
	return 0;
}

device*coresight_get_device(coresight_device*csdev){
	return csdev?csdev->dev:NULL;
}

amba_device*coresight_get_amba(coresight_device*csdev){
	return csdev?csdev->amba:NULL;
}

void*coresight_get_private(coresight_device*csdev){
	return csdev?csdev->private:NULL;
}

coresight_dev_type coresight_get_type(coresight_device*csdev){
	return csdev?csdev->type:CORESIGHT_DEV_SOURCE;
}

static bool coresight_connection_targets(const coresight_connection*connection,const coresight_device*target){
	return connection->holder==target->dev->of.fdt&&connection->remote_node==target->dev->of.node;
}

static bool coresight_upstream_visited(coresight_device*const*visited,size_t count,coresight_device*csdev){
	for(size_t index=0;index<count;index++)if(visited[index]==csdev)return true;
	return false;
}

static int coresight_find_upstream_locked(
	coresight_device*target,unsigned in_port,bool filter_port,
	const char*compatible,coresight_device**visited,size_t depth,
	coresight_device**found
){
	coresight_device*candidate;
	if(depth>=CORESIGHT_MAX_PATH)return EOVERFLOW;
	visited[depth]=target;
	for(candidate=coresight_devices;candidate;candidate=candidate->next){
		if(!candidate->registered||coresight_upstream_visited(visited,depth+1U,candidate))continue;
		for(size_t index=0;index<candidate->connection_count;index++){
			coresight_connection*connection=&candidate->connections[index];
			int r;
			if(!coresight_connection_targets(connection,target)||(filter_port&&connection->remote_in_port!=in_port))continue;
			if(of_is_compatible(&candidate->dev->of,compatible)){
				if(*found&&*found!=candidate)return EEXIST;
				*found=candidate;
				continue;
			}
			r=coresight_find_upstream_locked(candidate,0,false,compatible,visited,depth+1U,found);
			if(r&&r!=ENOENT)return r;
		}
	}
	return *found?0:ENOENT;
}

int coresight_find_upstream(coresight_device*csdev,unsigned in_port,const char*compatible,coresight_device**result){
	coresight_device*visited[CORESIGHT_MAX_PATH],*found=NULL;
	int r;
	if(unlikely(!csdev||!compatible||!*compatible||!result))return EINVAL;
	*result=NULL;
	spinlock_lock(&coresight_lock_global);
	if(!csdev->registered)r=ENODEV;
	else r=coresight_find_upstream_locked(csdev,in_port,true,compatible,visited,0,&found);
	spinlock_unlock(&coresight_lock_global);
	if(!r)*result=found;
	return r;
}

coresight_device*coresight_find_node_locked(fdt*holder,int node){
	coresight_device*iterator;
	for(iterator=coresight_devices;iterator;iterator=iterator->next)
		if(iterator->registered&&iterator->dev->of.fdt==holder&&iterator->dev->of.node==node)return iterator;
	return NULL;
}
