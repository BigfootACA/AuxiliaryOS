// SPDX-License-Identifier: GPL-2.0-only
/*
 * Firmware load and secure boot through TrustZone PAS (design §4.1, D5).
 * An upstream node carries the load region as memory-region 0: the image is
 * found as a remote processor finds its own (default paths, then the
 * firmware partitions by base name, .mbn falling back to split .mdt), loaded
 * by the MDT loader and authenticated. A vendor (qcom,msm-vidc) tree gives
 * the image to a qcom,pil-tz-generic node with the same PAS id instead; the
 * remote processor driver owns that node, so it boots and stops the image
 * here. Either way the content-protection windows from the SoC table follow
 * (§16 answer 1). No-TZ boot (a video-firmware child) is not supported.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/firmware/firmware.h>
#include<kernel/soc/qcom/firmware.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/soc/qcom/scm.h>
#include"vcodec-internal.h"

static int lookup_partitions(remoteproc*rproc,const firmware**fw,const char*name){
	return qcom_request_firmware_partitions(fw,name,rproc->dev);
}

static const remoteproc_ops lookup_ops={.request_firmware=lookup_partitions};

int vcodec_firmware_protect(const vcodec_soc*soc){
	if(!soc)return EINVAL;
	if(!soc->cp.cp_size)return 0;
	return qcom_scm_mem_protect_video_var(soc->cp.cp_start,soc->cp.cp_size,soc->cp.nonpixel_start,soc->cp.nonpixel_size);
}

/* The enabled qcom,pil-tz-generic node with this PAS id. */
static int pil_node(fdt tree,uint32_t pas_id){
	int found=-FDT_ERR_NOTFOUND;
	for(int node=fdt_node_offset_by_compatible(tree,-1,"qcom,pil-tz-generic");node>=0;
		node=fdt_node_offset_by_compatible(tree,node,"qcom,pil-tz-generic")){
		int length;
		const fdt32_t*id=fdt_getprop(tree,node,"qcom,pas-id",&length);
		if(!fdt_is_enabled(tree,node)||!id||length!=(int)sizeof(*id)||fdt32_to_cpu(*id)!=pas_id)continue;
		if(found>=0)return -FDT_ERR_BADSTRUCTURE;
		found=node;
	}
	return found;
}

static int get_remote(vcodec_core*core,fdt tree){
	int node=pil_node(tree,core->soc->pas_id);
	device*owner;
	if(node==-FDT_ERR_BADSTRUCTURE)return EEXIST;
	if(node<0)return ENODEV;
	owner=device_find_by_node(tree,node);
	if(!owner||owner->status!=DEVICE_STARTED)return EPROBE_DEFER;
	core->fw.remote=remoteproc_get_by_device(owner);
	return core->fw.remote?0:EPROBE_DEFER;
}

static int get_region(vcodec_core*core){
	of_phandle_args args;
	uint64_t base,size;
	int r;
	if((r=of_parse_phandle_with_fixed_args(&core->dev->of,"memory-region",0,0,&args)))return r;
	if((r=of_reserved_memory_claim(&args.node)))return r;
	if(!of_get_reg(&args.node,0,&base,&size)||!size)return EINVAL;
	if(base>UINT64_MAX-size||base>UINTN_MAX||size>SIZE_MAX||(base|size)&(PAGE_SIZE-1U))return ERANGE;
	core->fw.mem_phys=base,core->fw.mem_size=(size_t)size;
	return qcom_scm_pas_context_init(&core->fw.pas,core->dev,core->soc->pas_id,base,(size_t)size);
}

int vcodec_firmware_get(vcodec_core*core){
	fdt tree;
	int r;
	if(!core||!core->dev||!core->soc)return EINVAL;
	if(!(tree=of_node_get_fdt(&core->dev->of)))return EINVAL;
	if(fdt_subnode_offset(tree,core->dev->of.node,"video-firmware")>=0){
		dev_warn(core->dev,"video firmware without TrustZone is not supported");
		return ENOTSUP;
	}
	memzero(&core->fw,sizeof(core->fw));
	core->fw.lookup.dev=core->dev;
	core->fw.lookup.name=core->soc->name;
	core->fw.lookup.ops=&lookup_ops;
	if(fdt_getprop(tree,core->dev->of.node,"memory-region",NULL))r=get_region(core);
	else r=get_remote(core,tree);
	if(r&&r!=EPROBE_DEFER)dev_warn(core->dev,"no firmware region or PAS %u remote processor: %s",core->soc->pas_id,strerror(r));
	if(r)vcodec_firmware_put(core);
	return r;
}

void vcodec_firmware_put(vcodec_core*core){
	if(!core)return;
	vcodec_firmware_unload(core);
	if(core->fw.remote)remoteproc_put(core->fw.remote),core->fw.remote=NULL;
	if(core->fw.pas.dev)qcom_scm_pas_context_cleanup(&core->fw.pas);
	memzero(&core->fw.pas,sizeof(core->fw.pas));
}

/* The remote processor driver loads its own image; look first, so a missing one stays quiet. */
static int load_remote(vcodec_core*core){
	remoteproc*rproc=core->fw.remote;
	const firmware*fw=NULL;
	int r=remoteproc_request_firmware(rproc,&fw,rproc->firmware_name,rproc->firmware_fallback_name);
	release_firmware(fw);
	if(r)return r;
	return remoteproc_boot(rproc);
}

static int load_direct(vcodec_core*core){
	memory_map_flags flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	const char*name=core->platform.firmware?:core->soc->firmware;
	const firmware*fw=NULL;
	void*memory;
	int r;
	if((r=remoteproc_request_firmware(&core->fw.lookup,&fw,name,core->soc->firmware)))return r;
	if(!(memory=vmap_phys((uintn_t)core->fw.mem_phys,core->fw.mem_size,MEM_RESERVED,flags))){
		release_firmware(fw);
		return errno?:ENOMEM;
	}
	r=qcom_mdt_pas_load(&core->fw.pas,fw,name,memory,NULL);
	/* Unmapped before the secure world takes the region over. */
	vfree(memory);
	release_firmware(fw);
	if(!r)r=qcom_scm_pas_prepare_and_auth_reset(&core->fw.pas);
	qcom_scm_pas_metadata_release(&core->fw.pas);
	return r;
}

int vcodec_firmware_load(vcodec_core*core){
	int r;
	if(!core||!core->soc)return EINVAL;
	if(core->fw.running)return 0;
	if(core->fw.remote)r=load_remote(core);
	else if(core->fw.pas.dev)r=load_direct(core);
	else r=ENODEV;
	if(r)return r;
	core->fw.running=true;
	if((r=vcodec_firmware_protect(core->soc))){
		dev_warn(core->dev,"content-protection windows refused: %s",strerror(r));
		vcodec_firmware_unload(core);
	}
	return r;
}

/* Linux qcom_pas_set_remote_state: state 1 resumes, 0 suspends. */
int vcodec_firmware_set_state(bool resume,uint32_t id){
	return qcom_scm_set_remote_state(resume?1U:0U,id);
}

void vcodec_firmware_unload(vcodec_core*core){
	int r;
	if(!core||!core->fw.running)return;
	if(core->fw.remote)r=remoteproc_shutdown(core->fw.remote);
	else r=qcom_scm_pas_shutdown(core->soc->pas_id);
	if(r)dev_warn(core->dev,"PAS %u shutdown: %s",core->soc->pas_id,strerror(r));
	core->fw.running=false;
}
