/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk-chain"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/vdisk.h>
#include"vdisk-private.h"

int vdisk_chain_resolve(vdisk_image*image,const vdisk_open_options*options,
	unsigned depth,vdisk_source*const*ancestors,unsigned ancestor_count){
	vdisk_source*parent_source=NULL;
	vdisk_image*parent=NULL;
	const vdisk_format*fmt=NULL;
	vdisk_open_options popts;
	int r;
	if(!image||!options)return EINVAL;
	if(!image->has_backing)return 0;
	if(!image->backing_file[0])return EINVAL;
	if(depth>=options->max_depth)return EINVAL;
	if(!image->backing_format[0])return EINVAL;
	if(!(fmt=vdisk_format_find(image->backing_format)))return EINVAL;
	if((r=vdisk_source_open_relative(image->source,image->backing_file,
	   false,&parent_source)))return r;
	for(vdisk_image*at=image;at;at=at->parent){
		if(vdisk_source_same(parent_source,at->source)){
			vdisk_source_close(parent_source);
			return EUCLEAN;
		}
	}
	for(unsigned i=0;i<ancestor_count;i++){
		if(vdisk_source_same(parent_source,ancestors[i])){
			vdisk_source_close(parent_source);
			return EUCLEAN;
		}
	}
	popts=*options;
	popts.read_only=true;
	popts.allow_parent=true;
	r=vdisk_open_chain_at(parent_source,image->backing_format,&popts,depth,ancestors,
		ancestor_count,&parent);
	if(r){
		vdisk_source_close(parent_source);
		return r;
	}
	if(image->virtual_size<parent->virtual_size){
		vdisk_close(parent);
		return EINVAL;
	}
	image->parent=parent;
	return 0;
}
