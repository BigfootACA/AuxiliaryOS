/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"gfx2d.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define CACHE_READ 1U
#define CACHE_WRITE 2U
#define CACHE_RANGES_MAX (GFX2D_MAX_OPS*8U)

typedef struct cache_view{
	const gfx_bo*bo;
	uintptr_t key;
	uint64_t first,last;
}cache_view;
typedef struct cache_region{
	uintptr_t key;
	uint64_t first,last;
	unsigned roles;
}cache_region;

static void swap(uint8_t*a,uint8_t*b,size_t size){
	for(size_t i=0;i<size;i++){uint8_t byte=a[i];a[i]=b[i];b[i]=byte;}
}
static void sift(uint8_t*base,size_t root,size_t count,size_t size,int(*compare)(const void*,const void*)){
	while(root<count/2U){
		size_t child=root*2U+1U;
		if(child+1U<count&&compare(base+child*size,base+(child+1U)*size)<0)child++;
		if(compare(base+root*size,base+child*size)>=0)break;
		swap(base+root*size,base+child*size,size);
		root=child;
	}
}
static void sort(void*base,size_t count,size_t size,int(*compare)(const void*,const void*)){
	for(size_t i=count/2U;i;i--)sift(base,i-1U,count,size,compare);
	for(size_t i=count;i>1U;i--){
		swap(base,(uint8_t*)base+(i-1U)*size,size);
		sift(base,0,i-1U,size,compare);
	}
}

static int view_compare(const void*a,const void*b){
	const cache_view*x=a,*y=b;
	if(x->key!=y->key)return x->key<y->key?-1:1;
	if(x->first!=y->first)return x->first<y->first?-1:1;
	return x->bo==y->bo?0:(uintptr_t)x->bo<(uintptr_t)y->bo?-1:1;
}
static int region_compare(const void*a,const void*b){
	const cache_region*x=a,*y=b;
	if(x->key!=y->key)return x->key<y->key?-1:1;
	if(x->first!=y->first)return x->first<y->first?-1:1;
	return x->last==y->last?0:x->last<y->last?-1:1;
}
static int range_compare(const void*a,const void*b){
	const cache_range*x=a,*y=b;
	return x->addr==y->addr?0:(uintptr_t)x->addr<(uintptr_t)y->addr?-1:1;
}
static size_t range_union(cache_range*ranges,size_t count){
	size_t used=0;
	sort(ranges,count,sizeof(*ranges),range_compare);
	for(size_t i=0;i<count;i++){
		uintptr_t first=(uintptr_t)ranges[i].addr,last=first+ranges[i].len;
		if(used&&first<=(uintptr_t)ranges[used-1].addr+ranges[used-1].len){
			uintptr_t end=(uintptr_t)ranges[used-1].addr+ranges[used-1].len;
			ranges[used-1].len=MAX(end,last)-(uintptr_t)ranges[used-1].addr;
		}else ranges[used++]=ranges[i];
	}
	return used;
}
static size_t region_union(const cache_region*regions,size_t count,unsigned role,cache_region*out){
	size_t used=0;
	for(size_t i=0;i<count;i++){
		if(!(regions[i].roles&role))continue;
		if(used&&out[used-1].key==regions[i].key&&regions[i].first<=out[used-1].last)
			out[used-1].last=MAX(out[used-1].last,regions[i].last);
		else out[used++]=regions[i];
	}
	return used;
}
static int region(const gfx_bo*bo,const struct gfx2d_rect*rect,unsigned roles,
	cache_view*view,cache_region*out){
	if(!gfx_bo_rect_valid(bo,rect))return EINVAL;
	uintptr_t address=(uintptr_t)bo->cpu;
	if(bo->size>UINTPTR_MAX-address)return EOVERFLOW;
	uint64_t base=bo->memfd?bo->offset:address;
	if(bo->size>UINT64_MAX-base)return EOVERFLOW;
	uintptr_t key=bo->memfd?(uintptr_t)(bo->memfd->private?:bo->memfd):0;
	size_t bytes=bo->format==FORMAT_A8?1:color_format_bytes(bo->format);
	uint64_t first=(uint64_t)rect->y*bo->stride+(uint64_t)rect->x*bytes;
	uint64_t last=(uint64_t)(rect->y+rect->h-1U)*bo->stride+(uint64_t)(rect->x+rect->w)*bytes;
	*view=(cache_view){.bo=bo,.key=key,.first=base,.last=base+bo->size};
	*out=(cache_region){.key=key,.first=base+first,.last=base+last,.roles=roles};
	return 0;
}
static int range_append(cache_range**ranges,size_t*count,size_t*capacity,void*addr,size_t len){
	if(*count==*capacity){
		if(*capacity==CACHE_RANGES_MAX)return ENOTSUP;
		size_t next=MIN(*capacity?*capacity*2U:16U,CACHE_RANGES_MAX);
		cache_range*grown=realloc(*ranges,next*sizeof(*grown));
		if(!grown)return ENOMEM;
		*ranges=grown,*capacity=next;
	}
	(*ranges)[(*count)++]=(cache_range){addr,len};
	return 0;
}
static int project(const cache_view*views,size_t count,const cache_region*regions,size_t n,
	cache_range**ranges,size_t*used){
	size_t begin=0,end=0,capacity=0;
	for(size_t i=0;i<count;i++){
		const cache_view*view=&views[i];
		if(!i||view->key!=views[i-1].key){
			begin=end;
			while(begin<n&&regions[begin].key<view->key)begin++;
			end=begin;
			while(end<n&&regions[end].key==view->key)end++;
		}
		size_t low=begin,high=end;
		while(low<high){
			size_t middle=low+(high-low)/2U;
			if(regions[middle].last<=view->first)low=middle+1U;else high=middle;
		}
		for(size_t j=low;j<end&&regions[j].first<view->last;j++){
			uint64_t first=MAX(view->first,regions[j].first),last=MIN(view->last,regions[j].last);
			void*addr=(uint8_t*)view->bo->cpu+(first-view->first);
			int error=range_append(ranges,used,&capacity,addr,(size_t)(last-first));
			if(error)return error;
		}
	}
	if(*used)*used=range_union(*ranges,*used);
	return 0;
}

void adreno_gfx_cache_plan_free(adreno_gfx_cache_plan*plan){
	free(plan->read),free(plan->write),free(plan->clean);
	*plan=(adreno_gfx_cache_plan){0};
}

int adreno_gfx_cache_plan_build(const gfx2d_binding*ops,size_t count,adreno_gfx_cache_plan*plan){
	cache_view*views=NULL;
	cache_region*regions=NULL,*read=NULL,*write=NULL;
	size_t used=0,unique=0;
	int error=ENOMEM;
	if(!plan)return EINVAL;
	*plan=(adreno_gfx_cache_plan){0};
	if((!ops&&count)||count>GFX2D_MAX_OPS)return EINVAL;
	if(!count)return 0;
	bool cached=false;
	for(size_t i=0;i<count;i++){
		const gfx2d_op*op=ops[i].op;
		if((error=gfx2d_validate(op)))return error;
		cached|=(op->src&&!op->src->uncached)||!op->dst->uncached;
	}
	if(!cached)return 0;
	views=calloc(count*2U,sizeof(*views));
	regions=calloc(count*2U,sizeof(*regions));
	read=calloc(count*2U,sizeof(*read)),write=calloc(count*2U,sizeof(*write));
	if(!views||!regions||!read||!write)goto out;
	for(size_t i=0;i<count;i++){
		const gfx2d_op*op=ops[i].op;
		if(op->src&&!op->src->uncached&&!op->src->cpu_managed){
			if((error=region(op->src,&op->cmd.from,CACHE_READ,&views[used],&regions[used])))goto out;
			used++;
		}
		if(!op->dst->uncached&&!op->dst->cpu_managed){
			unsigned roles=CACHE_WRITE;
			if(op->cmd.op==GFX2D_BLEND||op->cmd.op>=GFX2D_ROUND_RECT)roles|=CACHE_READ;
			if((error=region(op->dst,&op->cmd.to,roles,&views[used],&regions[used])))goto out;
			used++;
		}
	}
	sort(views,used,sizeof(*views),view_compare);
	for(size_t i=0;i<used;i++)if(!unique||views[i].bo!=views[unique-1].bo)views[unique++]=views[i];
	sort(regions,used,sizeof(*regions),region_compare);
	size_t reads=region_union(regions,used,CACHE_READ,read),writes=region_union(regions,used,CACHE_WRITE,write);
	if((error=project(views,unique,read,reads,&plan->read,&plan->reads))||
		(error=project(views,unique,write,writes,&plan->write,&plan->writes)))goto out;
	/* Preserve dirty bytes in partial destination lines before GPU ownership. */
	size_t cleans=plan->reads+plan->writes;
	if(!(plan->clean=calloc(cleans+count*2U,sizeof(*plan->clean)))){error=ENOMEM;goto out;}
	if(plan->reads)memcpy(plan->clean,plan->read,plan->reads*sizeof(*plan->clean));
	if(plan->writes)memcpy(plan->clean+plan->reads,plan->write,plan->writes*sizeof(*plan->clean));
	for(size_t i=0;i<count;i++)for(unsigned side=0;side<2;side++){
		const gfx_bo*bo=side?ops[i].op->dst:ops[i].op->src;
		if(!bo||!bo->cpu_managed)continue;
		if(bo->cpu_error){error=bo->cpu_error;goto out;}
		if(!bo->gpu_dirty)plan->clean[cleans++]=(cache_range){bo->cpu,bo->size};
	}
	plan->cleans=range_union(plan->clean,cleans);
	error=0;
out:
	free(views),free(regions),free(read),free(write);
	if(error)adreno_gfx_cache_plan_free(plan);
	return error;
}
