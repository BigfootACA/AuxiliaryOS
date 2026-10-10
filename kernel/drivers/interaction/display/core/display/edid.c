/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<stdlib.h>
#include<string.h>
#include<errno.h>

struct display_edid_blob{
	unsigned refs;
	size_t size;
	uint8_t data[];
};

bool display_edid_valid(const void*data,size_t size){
	static const uint8_t header[]={0,255,255,255,255,255,255,0};
	if(!data||size<DISPLAY_EDID_BLOCK_SIZE||size>DISPLAY_EDID_MAX_SIZE||size%DISPLAY_EDID_BLOCK_SIZE)return false;
	const uint8_t*bytes=data;
	if(memcmp(bytes,header,sizeof(header))||size!=(size_t)(bytes[126]+1)*DISPLAY_EDID_BLOCK_SIZE)return false;
	for(size_t at=0;at<size;at+=DISPLAY_EDID_BLOCK_SIZE){
		uint8_t checksum=0;
		for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)checksum+=bytes[at+i];
		if(checksum)return false;
	}
	return true;
}

void display_edid_blob_put(display_edid_blob*blob){
	if(blob&&__atomic_sub_fetch(&blob->refs,1,__ATOMIC_ACQ_REL)==0)free(blob);
}

static display_edid_blob*blob_ref(display_edid_blob*blob){
	if(blob)__atomic_add_fetch(&blob->refs,1,__ATOMIC_RELAXED);
	return blob;
}

int display_endpoint_edid_update(display_endpoint*endpoint,display_edid_source source,const void*data,size_t size,uint32_t policy){
	if(!endpoint||(source!=DISPLAY_EDID_DISCOVERED&&source!=DISPLAY_EDID_OVERRIDE)||(!data&&size)||(data&&!size))return EINVAL;
	if(policy&~(DISPLAY_EDID_POLICY_DONT_OVERRIDE|DISPLAY_EDID_POLICY_HOT_PLUG))return EINVAL;
	if(source==DISPLAY_EDID_DISCOVERED&&policy)return EINVAL;
	if(size>DISPLAY_EDID_MAX_SIZE)return EPROTO;
	display_edid_blob*blob=NULL;
	if(size){
		if(!(blob=malloc(sizeof(*blob)+size)))return ENOMEM;
		blob->refs=1;
		blob->size=size;
		memcpy(blob->data,data,size);
		if(!display_edid_valid(blob->data,size)){
			display_edid_blob_put(blob);
			return EPROTO;
		}
	}
	uintn_t flags=spinlock_lock_irqsave(&endpoint->metadata_lock);
	if(!endpoint->record.connected||endpoint->edid_generation==UINT64_MAX){
		int r=endpoint->record.connected?EOVERFLOW:ENODEV;
		spinlock_unlock_irqrestore(&endpoint->metadata_lock,flags);
		display_edid_blob_put(blob);
		return r;
	}
	display_edid_blob*old;
	if(source==DISPLAY_EDID_DISCOVERED){
		old=endpoint->edid;
		endpoint->edid=blob;
	}else{
		old=endpoint->edid_override;
		endpoint->edid_override=blob;
		endpoint->edid_policy=policy;
		endpoint->override_present=size||policy;
	}
	endpoint->edid_generation++;
	spinlock_unlock_irqrestore(&endpoint->metadata_lock,flags);
	display_edid_blob_put(old);
	display_endpoint_metadata_changed(endpoint);
	return 0;
}

int display_endpoint_edid_get(display_endpoint*endpoint,display_edid_snapshot*out){
	if(!endpoint||!out)return EINVAL;
	memzero(out,sizeof(*out));
	uintn_t flags=spinlock_lock_irqsave(&endpoint->metadata_lock);
	out->discovered_ref=blob_ref(endpoint->edid);
	out->override_ref=blob_ref(endpoint->edid_override);
	out->generation=endpoint->edid_generation;
	out->policy=endpoint->edid_policy;
	out->override_present=endpoint->override_present;
	spinlock_unlock_irqrestore(&endpoint->metadata_lock,flags);
	if(out->discovered_ref){
		out->discovered=out->discovered_ref->data;
		out->discovered_size=out->discovered_ref->size;
	}
	if(out->override_ref){
		out->replacement=out->override_ref->data;
		out->replacement_size=out->override_ref->size;
	}
	bool replace=out->override_present&&out->replacement_size&&
		(!(out->policy&DISPLAY_EDID_POLICY_DONT_OVERRIDE)||!out->discovered_size);
	out->active=replace?out->replacement:out->discovered;
	out->active_size=replace?out->replacement_size:out->discovered_size;
	return 0;
}

void display_edid_snapshot_put(display_edid_snapshot*snapshot){
	if(!snapshot)return;
	display_edid_blob_put(snapshot->discovered_ref);
	display_edid_blob_put(snapshot->override_ref);
	memzero(snapshot,sizeof(*snapshot));
}
