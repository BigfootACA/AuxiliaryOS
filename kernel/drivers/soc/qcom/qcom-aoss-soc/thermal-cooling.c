/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm AOSS voltage-floor cooling devices. */

#define TAG "qcom-aoss-qmp"
#include"qcom-aoss-soc.h"

static int qmp_cooling_get_max_state(thermal_cooling_device*cooling,unsigned*state){
	qmp_cooling_resource*resource=cooling?cooling->private:NULL;
	if(unlikely(!resource||!state))return EINVAL;
	*state=1U;
	return 0;
}

static int qmp_cooling_get_cur_state(thermal_cooling_device*cooling,unsigned*state){
	qmp_cooling_resource*resource=cooling?cooling->private:NULL;
	if(unlikely(!resource||!state))return EINVAL;
	*state=resource->state?1U:0U;
	return 0;
}

static int qmp_cooling_set_cur_state(thermal_cooling_device*cooling,unsigned state){
	qmp_cooling_resource*resource=cooling?cooling->private:NULL;
	bool enabled;
	int r;
	if(unlikely(!resource||!resource->handle||state>1U))return EINVAL;
	enabled=state!=0;
	if(resource->state==enabled)return 0;
	r=qmp_send(resource->handle,"{class: volt_flr, event:zero_temp, res:%s, value:%s}",resource->resource,enabled?"on":"off");
	if(!r)resource->state=enabled;
	return r;
}

static const thermal_cooling_device_ops qmp_cooling_ops={
	.get_max_state=qmp_cooling_get_max_state,
	.get_cur_state=qmp_cooling_get_cur_state,
	.set_cur_state=qmp_cooling_set_cur_state,
};

static bool qmp_cooling_resource_valid(const char*name){
	return name&&(!strcmp(name,"cx")||!strcmp(name,"mx")||!strcmp(name,"ebi"));
}

int qmp_cooling_register(qmp*handle){
	qmp_cooling_resource*resource;
	uint32_t cells;
	fdt tree;
	int child,length,r;
	const char*name;
	if(unlikely(!handle||!handle->dev))return EINVAL;
	if(handle->cooling_count)return EEXIST;
	if(!(tree=of_node_get_fdt(&handle->dev->of)))return ENODEV;
	fdt_for_each_subnode(child,tree,handle->dev->of.node){
		if(!fdt_is_enabled(tree,child))continue;
		if(fdt_getprop_u32(tree,child,"#cooling-cells",0,&cells)<0)continue;
		if(cells!=2U){
			r=EINVAL;
			goto fail;
		}
		name=fdt_get_name(tree,child,&length);
		if(length<=0||!qmp_cooling_resource_valid(name)){
			r=EINVAL;
			goto fail;
		}
		if(handle->cooling_count>=ARRAY_SIZE(handle->cooling)){
			r=ENOSPC;
			goto fail;
		}
		resource=&handle->cooling[handle->cooling_count];
		resource->handle=handle;
		resource->resource=name;
		resource->child.of=(of_node){
			.fdt=handle->dev->of.fdt,
			.node=child,
		};
		resource->child.parent=handle->dev;
		resource->child.status=DEVICE_STARTED;
		resource->child.data=resource;
		r=snprintf(resource->child.id,sizeof(resource->child.id),"%s:%s",handle->dev->id,name);
		if(r<0||(size_t)r>=sizeof(resource->child.id)){
			r=ENAMETOOLONG;
			goto fail;
		}
		resource->cooling=(thermal_cooling_device){
			.name=resource->child.id,
			.dev=&resource->child,
			.ops=&qmp_cooling_ops,
			.private=resource,
		};
		if((r=thermal_cooling_device_register(&resource->cooling))!=0)goto fail;
		handle->cooling_count++;
	}
	return 0;
fail:
	(void)qmp_cooling_unregister(handle);
	return r;
}

int qmp_cooling_unregister(qmp*handle){
	qmp_cooling_resource*resource;
	int r;
	if(unlikely(!handle))return EINVAL;
	while(handle->cooling_count){
		resource=&handle->cooling[handle->cooling_count-1U];
		if(resource->cooling.registered&&(r=thermal_cooling_device_unregister(&resource->cooling))!=0)return r;
		memset(resource,0,sizeof(*resource));
		handle->cooling_count--;
	}
	return 0;
}
