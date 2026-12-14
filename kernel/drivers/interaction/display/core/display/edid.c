/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<stdlib.h>
#include<string.h>
#include<errno.h>

typedef struct edid_cea_mode{
	uint8_t vic;
	display_timing timing;
}edid_cea_mode;

#define EDID_CEA(_vic,_clock,_ha,_hs,_he,_ht,_va,_vs,_ve,_vt,_flags){ \
	.vic=(_vic),\
	.timing={\
		.clock_khz=(_clock),\
		.hdisplay=(_ha),.hsync_start=(_hs),.hsync_end=(_he),.htotal=(_ht),\
		.vdisplay=(_va),.vsync_start=(_vs),.vsync_end=(_ve),.vtotal=(_vt),\
		.flags=(_flags),\
	},\
}

static const edid_cea_mode cea_modes[]={
	EDID_CEA(1,25175,640,656,752,800,480,490,492,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	EDID_CEA(2,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	EDID_CEA(3,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	EDID_CEA(4,74250,1280,1390,1430,1650,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(5,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	EDID_CEA(16,148500,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(17,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	EDID_CEA(18,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	EDID_CEA(19,74250,1280,1720,1760,1980,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(20,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	EDID_CEA(31,148500,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(32,74250,1920,2558,2602,2750,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(33,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(34,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(93,297000,3840,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(94,297000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(95,297000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(96,594000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(97,594000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(98,297000,4096,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(99,297000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(100,297000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(101,594000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	EDID_CEA(102,594000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
};

static bool timing_equal(const display_timing*a,const display_timing*b){
	uint32_t clock=a->clock_khz>b->clock_khz?
		a->clock_khz-b->clock_khz:b->clock_khz-a->clock_khz;
	/* DTD clocks are quantized to 10 kHz while CEA tables use exact clocks. */
	return clock<=10U&&a->hdisplay==b->hdisplay&&
		a->vdisplay==b->vdisplay&&a->htotal==b->htotal&&
		a->vtotal==b->vtotal&&
		(a->flags&DISPLAY_TIMING_INTERLACE)==(b->flags&DISPLAY_TIMING_INTERLACE);
}

unsigned display_edid_mode_vic(const display_timing*mode){
	if(!mode)return 0;
	for(size_t i=0;i<ARRAY_SIZE(cea_modes);i++)
		if(timing_equal(mode,&cea_modes[i].timing))return cea_modes[i].vic;
	return 0;
}

static bool timing_valid(const display_timing*timing){
	return timing->clock_khz&&timing->hdisplay&&timing->vdisplay&&
		timing->htotal>timing->hdisplay&&timing->vtotal>timing->vdisplay&&
		timing->hsync_start<timing->hsync_end&&
		timing->hsync_end<=timing->htotal&&
		timing->vsync_start<timing->vsync_end&&
		timing->vsync_end<=timing->vtotal;
}

static void timing_add(
	display_timing*timings,size_t capacity,size_t*count,
	size_t*required,const display_timing*timing,bool preferred
){
	if(!timing_valid(timing))return;
	for(size_t i=0;i<*count;i++)if(timing_equal(&timings[i],timing)){
		if(preferred)timings[i].flags|=DISPLAY_TIMING_PREFERRED;
		return;
	}
	if((*required)++>=capacity)return;
	timings[*count]=*timing;
	if(preferred)timings[*count].flags|=DISPLAY_TIMING_PREFERRED;
	(*count)++;
}

static bool parse_dtd(const uint8_t*dtd,display_timing*timing){
	uint32_t hactive,hblank,vactive,vblank,hoff,hwidth,voff,vwidth;
	if(!dtd[0]&&!dtd[1])return false;
	hactive=dtd[2]|(uint32_t)(dtd[4]&0xf0U)<<4;
	hblank=dtd[3]|(uint32_t)(dtd[4]&0x0fU)<<8;
	vactive=dtd[5]|(uint32_t)(dtd[7]&0xf0U)<<4;
	vblank=dtd[6]|(uint32_t)(dtd[7]&0x0fU)<<8;
	hoff=dtd[8]|(uint32_t)(dtd[11]&0xc0U)<<2;
	hwidth=dtd[9]|(uint32_t)(dtd[11]&0x30U)<<4;
	voff=(dtd[10]>>4)|(uint32_t)(dtd[11]&0x0cU)<<2;
	vwidth=(dtd[10]&0x0fU)|(uint32_t)(dtd[11]&0x03U)<<4;
	*timing=(display_timing){
		.clock_khz=(uint32_t)(dtd[0]|(uint16_t)dtd[1]<<8)*10U,
		.hdisplay=hactive,
		.hsync_start=hactive+hoff,
		.hsync_end=hactive+hoff+hwidth,
		.htotal=hactive+hblank,
		.vdisplay=vactive,
		.vsync_start=vactive+voff,
		.vsync_end=vactive+voff+vwidth,
		.vtotal=vactive+vblank,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC,
	};
	if((dtd[17]&0x18U)==0x18U){
		timing->flags=0;
		timing->flags|=dtd[17]&BIT(1)?DISPLAY_TIMING_PHSYNC:DISPLAY_TIMING_NHSYNC;
		timing->flags|=dtd[17]&BIT(2)?DISPLAY_TIMING_PVSYNC:DISPLAY_TIMING_NVSYNC;
	}
	if(dtd[17]&BIT(7))timing->flags|=DISPLAY_TIMING_INTERLACE;
	return timing_valid(timing);
}

static const display_timing*find_cea(uint8_t vic){
	for(size_t i=0;i<ARRAY_SIZE(cea_modes);i++)
		if(cea_modes[i].vic==vic)return &cea_modes[i].timing;
	return NULL;
}

static void parse_cta(
	const uint8_t*block,display_timing*timings,size_t capacity,
	size_t*count,size_t*required
){
	unsigned dtd=block[2];
	if(dtd&&(dtd<4||dtd>127))return;
	if(!dtd)dtd=127;
	for(unsigned at=4;at<dtd;){
		unsigned tag=block[at]>>5,length=block[at]&0x1fU;
		if(at+1U+length>dtd)return;
		if(tag==2U)for(unsigned i=0;i<length;i++){
			uint8_t svd=block[at+1U+i];
			const display_timing*cea=find_cea(svd&0x7fU);
			if(cea)timing_add(timings,capacity,count,required,cea,!!(svd&BIT(7)));
		}
		at+=1U+length;
	}
	for(unsigned at=dtd;at+18U<=127U;at+=18U){
		display_timing timing;
		if(parse_dtd(&block[at],&timing))
			timing_add(timings,capacity,count,required,&timing,false);
	}
}

static bool block_checksum(const uint8_t*block){
	uint8_t checksum=0;
	for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)checksum+=block[i];
	return checksum==0;
}

bool display_edid_is_television(const uint8_t block[DISPLAY_EDID_BLOCK_SIZE]){
	uint8_t sum=0;
	if(!block||!block_checksum(block))return false;
	if(block[0]!=0x70||block[2]>121)return false;
	/* DisplayID has its own checksum after the four-byte section header and payload. */
	for(unsigned i=1;i<=5U+block[2];i++)sum+=block[i];
	if(sum)return false;
	if(block[1]==0x20)return block[3]==3; /* Primary use: television. */
	return block[1]>=0x10&&block[1]<=0x13&&block[3]==4; /* Product type: television. */
}

static int parse_block(
	const uint8_t block[DISPLAY_EDID_BLOCK_SIZE],bool base,
	display_timing*timings,size_t capacity,size_t*count,size_t*required
){
	static const uint8_t header[]={0,255,255,255,255,255,255,0};
	if(!block||(!timings&&capacity)||!count||!required||*count>capacity)return EINVAL;
	if(!block_checksum(block))return EPROTO;
	if(base&&memcmp(block,header,sizeof(header)))return EPROTO;
	if(!memcmp(block,header,sizeof(header))){
		for(unsigned at=54;at+18U<=126U;at+=18U){
			display_timing timing;
			if(parse_dtd(&block[at],&timing))
				timing_add(timings,capacity,count,required,&timing,at==54U);
		}
	}else if(block[0]==0x02U)parse_cta(block,timings,capacity,count,required);
	return *required>capacity?ENOSPC:0;
}

int display_edid_append_timings(
	const uint8_t block[DISPLAY_EDID_BLOCK_SIZE],bool base,
	display_timing*timings,size_t capacity,size_t*count
){
	if(!count)return EINVAL;
	size_t required=*count;
	return parse_block(block,base,timings,capacity,count,&required);
}

int display_edid_timings(
	const void*data,size_t size,display_timing*timings,size_t capacity,
	size_t*written,size_t*total
){
	if(!data||!written||!total||(!timings&&capacity))return EINVAL;
	if(!display_edid_valid(data,size))return EPROTO;
	size_t count=0,required=0;
	int error=parse_block(data,true,timings,capacity,&count,&required);
	for(size_t at=DISPLAY_EDID_BLOCK_SIZE;at<size;at+=DISPLAY_EDID_BLOCK_SIZE){
		int result=parse_block(
			(const uint8_t*)data+at,false,timings,capacity,&count,&required
		);
		if(result&&!error)error=result;
	}
	*written=count;
	*total=required;
	return error;
}

int display_edid_build_modes(
	const display_timing*timings,size_t count,size_t maximum_buffer,
	display_mode*modes,size_t capacity,size_t*written,size_t*total
){
	if((!timings&&count)||(!modes&&capacity)||!written||!total)return EINVAL;
	size_t used=0,accepted=0;
	for(size_t i=0;i<count;i++){
		const display_timing*timing=&timings[i];
			if(!timing_valid(timing)||(size_t)timing->hdisplay>SIZE_MAX/4U)continue;
		size_t stride=timing->hdisplay*4U;
		if(timing->vdisplay>SIZE_MAX/stride)continue;
		size_t length=stride*timing->vdisplay;
		if(maximum_buffer&&length>maximum_buffer)continue;
		uint64_t denominator=(uint64_t)timing->htotal*timing->vtotal;
		if(!denominator)continue;
		uint64_t refresh=(uint64_t)timing->clock_khz*1000000U/denominator;
		if(timing->flags&DISPLAY_TIMING_INTERLACE)refresh*=2U;
		if(accepted++>=capacity)continue;
		modes[used]=(display_mode){
			.id=(uint32_t)used,
			.refresh_millihz=(uint32_t)MIN(refresh,UINT32_MAX),
			.width=timing->hdisplay,
			.height=timing->vdisplay,
			.stride=stride,
			.buffer_length=length,
			.format=FORMAT_BGRA8888,
			.flags=timing->flags&DISPLAY_TIMING_PREFERRED?DISPLAY_MODE_PREFERRED:0,
		};
		used++;
	}
	*written=used;
	*total=accepted;
	return accepted>used?ENOSPC:0;
}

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

int display_edid_get_refresh_range(const void*data,size_t size,
	display_edid_refresh_range*range){
	const uint8_t*base=data;
	if(!range)return EINVAL;
	*range=(display_edid_refresh_range){0};
	if(!data||!display_edid_valid(data,size))return EPROTO;
	if(base[18]!=1||base[19]<4||!(base[24]&BIT(0)))return ENOENT;
	for(unsigned at=54;at+18U<=126U;at+=18U){
		const uint8_t*descriptor=base+at;
		uint32_t min,max;
		if(descriptor[0]||descriptor[1]||descriptor[2]||descriptor[3]!=0xfdU)continue;
		if(descriptor[10]!=1U)continue;
		min=((uint32_t)descriptor[5]+((descriptor[4]&BIT(0))?255U:0U))*1000U;
		max=((uint32_t)descriptor[6]+((descriptor[4]&BIT(1))?255U:0U))*1000U;
		if(!min||!max||min>max)return EPROTO;
		range->min_millihz=min,range->max_millihz=max,range->valid=true;
		return 0;
	}
	return ENOENT;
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
	if(out->active_size)
		(void)display_edid_get_refresh_range(out->active,out->active_size,&out->range);
	return 0;
}

void display_edid_snapshot_put(display_edid_snapshot*snapshot){
	if(!snapshot)return;
	display_edid_blob_put(snapshot->discovered_ref);
	display_edid_blob_put(snapshot->override_ref);
	memzero(snapshot,sizeof(*snapshot));
}
