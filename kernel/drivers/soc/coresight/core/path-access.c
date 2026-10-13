/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* CoreSight path lifecycle, trace IDs and component access control. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>
#include<platform.h>
#include"coresight-core.h"

static bool coresight_path_contains(coresight_path*path,size_t count,coresight_device*csdev){
	for(size_t index=0;index<count;index++)if(path->devices[index]==csdev)return true;
	return false;
}

static bool coresight_path_dfs(coresight_device*current,coresight_device*sink,coresight_path*path,size_t depth){
	if(depth>=CORESIGHT_MAX_PATH||coresight_path_contains(path,depth,current))return false;
	path->devices[depth]=current;
	if((sink&&current==sink)||(!sink&&current->type==CORESIGHT_DEV_SINK)){
		path->count=depth+1U;
		return true;
	}
	for(size_t index=0;index<current->connection_count;index++){
		coresight_connection*connection=&current->connections[index];
		coresight_device*next=coresight_find_node_locked(connection->holder,connection->remote_node);
		if(!next||depth+1U>=CORESIGHT_MAX_PATH)continue;
		path->out_ports[depth]=connection->local_out_port;
		path->in_ports[depth+1U]=connection->remote_in_port;
		if(coresight_path_dfs(next,sink,path,depth+1U))return true;
	}
	if(!sink&&current->type==CORESIGHT_DEV_LINKSINK){
		path->count=depth+1U;
		return true;
	}
	path->devices[depth]=NULL;
	return false;
}

coresight_path*coresight_build_path(coresight_device*source,coresight_device*sink){
	coresight_path*path;
	bool found;
	int error=ENOENT;
	if(unlikely(!source||source==sink)){
		SETERR(EINVAL);
		return NULL;
	}
	path=zalloc(sizeof(*path));
	if(unlikely(!path)){
		SETERR(ENOMEM);
		return NULL;
	}
	spinlock_lock(&coresight_lock_global);
	if(!source->registered||source->type!=CORESIGHT_DEV_SOURCE||
		(sink&&(!sink->registered||(sink->type!=CORESIGHT_DEV_SINK&&sink->type!=CORESIGHT_DEV_LINKSINK))))found=false;
	else found=coresight_path_dfs(source,sink,path,0);
	if(found)for(size_t index=0;index<path->count;index++)if(path->devices[index]->active_paths==UINT_MAX){
		found=false;
		error=EOVERFLOW;
		break;
	}
	if(found)for(size_t index=0;index<path->count;index++)path->devices[index]->active_paths++;
	spinlock_unlock(&coresight_lock_global);
	if(!found){
		free(path);
		SETERR(error);
		return NULL;
	}
	return path;
}

static bool coresight_path_active(const coresight_path*path){
	for(size_t index=0;index<path->count;index++)if(path->active[index])return true;
	return false;
}

int coresight_disable_path(coresight_path*path){
	int first=0,r;
	if(unlikely(!path||path->count<2U))return EINVAL;
	if(path->active[0]){
		r=path->devices[0]->ops->source_disable(path->devices[0]);
		if(!r)path->active[0]=false;
		else first=r;
	}
	for(size_t index=1;index+1U<path->count;index++)if(path->active[index]){
		r=path->devices[index]->ops->link_disable(path->devices[index],path->in_ports[index],path->out_ports[index]);
		if(!r)path->active[index]=false;
		else if(!first)first=r;
	}
	if(path->active[path->count-1U]){
		size_t index=path->count-1U;
		r=path->devices[index]->ops->sink_disable(path->devices[index],path->in_ports[index]);
		if(!r)path->active[index]=false;
		else if(!first)first=r;
	}
	return first;
}

int coresight_enable_path(coresight_path*path){
	int original,r;
	size_t sink;
	if(unlikely(!path||path->count<2U))return EINVAL;
	if(coresight_path_active(path))return EALREADY;
	sink=path->count-1U;
	r=path->devices[sink]->ops->sink_enable(path->devices[sink],path->in_ports[sink]);
	if(r)return r;
	path->active[sink]=true;
	for(size_t index=sink;index-->1U;){
		r=path->devices[index]->ops->link_enable(path->devices[index],path->in_ports[index],path->out_ports[index]);
		if(r)goto rollback;
		path->active[index]=true;
	}
	r=path->devices[0]->ops->source_enable(path->devices[0]);
	if(r)goto rollback;
	path->active[0]=true;
	return 0;
rollback:
	original=r;
	(void)coresight_disable_path(path);
	return original;
}

int coresight_release_path(coresight_path*path){
	if(unlikely(!path))return EINVAL;
	if(coresight_path_active(path))return EBUSY;
	spinlock_lock(&coresight_lock_global);
	for(size_t index=0;index<path->count;index++){
		if(unlikely(!path->devices[index]->active_paths)){
			spinlock_unlock(&coresight_lock_global);
			return EINVAL;
		}
		path->devices[index]->active_paths--;
	}
	spinlock_unlock(&coresight_lock_global);
	free(path);
	return 0;
}

coresight_device*coresight_path_sink(coresight_path*path){
	return path&&path->count?path->devices[path->count-1U]:NULL;
}

size_t coresight_sink_read(coresight_path*path,size_t offset,void*buffer,size_t length){
	coresight_device*sink=coresight_path_sink(path);
	if(unlikely(!sink||(!buffer&&length)||!sink->ops->sink_read)){
		SETERR(EINVAL);
		return 0;
	}
	return sink->ops->sink_read(sink,offset,buffer,length);
}

int coresight_trace_id_get(void){
	int result=-ENOSPC;
	spinlock_lock(&coresight_lock_global);
	for(unsigned id=1;id<=0x6fU;id++){
		unsigned word=id/64U,bit=id%64U;
		if(coresight_trace_ids[word]&BIT(bit))continue;
		coresight_trace_ids[word]|=BIT(bit);
		result=(int)id;
		break;
	}
	spinlock_unlock(&coresight_lock_global);
	return result;
}

void coresight_trace_id_put(unsigned trace_id){
	if(!trace_id||trace_id>0x6fU)return;
	spinlock_lock(&coresight_lock_global);
	coresight_trace_ids[trace_id/64U]&=~BIT(trace_id%64U);
	spinlock_unlock(&coresight_lock_global);
}

void coresight_unlock(void*base){
	if(!base)return;
	mmio_write32((uint8_t*)base+0xfb0U,CORESIGHT_UNLOCK_KEY);
	mem_barrier();
}

void coresight_lock(void*base){
	if(!base)return;
	mem_barrier();
	mmio_write32((uint8_t*)base+0xfb0U,0);
}

int coresight_claim(void*base){
	uint32_t tags;
	int r=0;
	if(unlikely(!base))return EINVAL;
	coresight_unlock(base);
	tags=mmio_read32((uint8_t*)base+0xfa4U)&3U;
	if(tags){
		r=EBUSY;
		goto done;
	}
	mmio_write32((uint8_t*)base+0xfa0U,2U);
	mem_barrier();
	if((mmio_read32((uint8_t*)base+0xfa4U)&3U)!=2U){
		mmio_write32((uint8_t*)base+0xfa4U,2U);
		r=EBUSY;
	}
done:
	coresight_lock(base);
	return r;
}

void coresight_disclaim(void*base){
	if(!base)return;
	coresight_unlock(base);
	mmio_write32((uint8_t*)base+0xfa4U,2U);
	coresight_lock(base);
}

int coresight_claim_device(coresight_device*csdev){
	amba_device*amba;
	if(unlikely(!csdev||!(amba=csdev->amba)))return EINVAL;
	return coresight_claim(amba->base);
}

void coresight_disclaim_device(coresight_device*csdev){
	amba_device*amba;
	if(!csdev||!(amba=csdev->amba))return;
	coresight_disclaim(amba->base);
}

int coresight_wait_bits(void*base,unsigned offset,uint32_t mask,uint32_t value){
	if(unlikely(!base||!mask||(value&~mask)))return EINVAL;
	for(unsigned count=0;count<100000U;count++){
		if((mmio_read32((uint8_t*)base+offset)&mask)==value)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}
