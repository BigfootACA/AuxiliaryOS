/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<kernel/interaction/display/gfx2d.h>

struct gfx_bo_mapping{
	gfx_bo_mapping*bo_next,*engine_next;
	gfx_bo*bo;
	gfx2d_engine*engine;
	void*private;
	bool write;
};

static mutex mapping_lock=mutex_initiator("gfx2d-mapping");

int gfx2d_map_bo(gfx2d_engine*engine,gfx_bo*bo,bool write,void**out){
	gfx_bo_mapping*mapping;
	int error=0;
	if((bo->memfd||bo->dma)&&write&&!bo->writable)return EACCES;
	if (write && (error = gfx_bo_scanout_write_check(bo)))
		return error;
	if(!engine->ops->persistent_maps||(!bo->memfd&&!bo->dma))return engine->ops->map(engine,bo,write,out);
	mutex_lock_uninterruptible(&mapping_lock);
	for(mapping=bo->mappings;mapping;mapping=mapping->bo_next)
		if(mapping->engine==engine&&mapping->write==write)goto found;
	if(!(mapping=zalloc(sizeof(*mapping)))){error=ENOMEM;goto out;}
	*mapping=(gfx_bo_mapping){.bo=bo,.engine=engine,.write=write};
	error=engine->ops->map(engine,bo,mapping->write,&mapping->private);
	if(error){free(mapping);goto out;}
	mapping->bo_next=bo->mappings,bo->mappings=mapping;
	mapping->engine_next=engine->mappings,engine->mappings=mapping;
found:
	*out=mapping->private;
out:
	mutex_unlock(&mapping_lock);
	return error;
}

void gfx2d_unmap_bo(gfx2d_engine*engine,gfx_bo*bo,bool write,void*private){
	if(!engine->ops->persistent_maps||(!bo->memfd&&!bo->dma))engine->ops->unmap(engine,bo,write,private);
}

static void release(gfx_bo_mapping*mapping){
	gfx_bo_mapping**link;
	for(link=&mapping->bo->mappings;*link&&*link!=mapping;link=&(*link)->bo_next);
	if(*link)*link=mapping->bo_next;
	for(link=&mapping->engine->mappings;*link&&*link!=mapping;link=&(*link)->engine_next);
	if(*link)*link=mapping->engine_next;
	mapping->engine->ops->unmap(mapping->engine,mapping->bo,mapping->write,mapping->private);
	free(mapping);
}

void gfx_bo_release_mappings(gfx_bo*bo){
	mutex_lock_uninterruptible(&mapping_lock);
	while(bo->mappings)release(bo->mappings);
	mutex_unlock(&mapping_lock);
}

void gfx2d_engine_release_mappings(gfx2d_engine*engine){
	mutex_lock_uninterruptible(&mapping_lock);
	while(engine->mappings)release(engine->mappings);
	mutex_unlock(&mapping_lock);
}
