/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gunyah-private.h"
#include<errno.h>
#include<string.h>
#include<stdlib.h>

static int regions_valid(const gh_rm_region*regions,unsigned count){
	if(!regions||!count)return EINVAL;
	for(unsigned i=0;i<count;i++){
		if(!regions[i].size||(regions[i].address&4095)||
			(regions[i].size&4095)||regions[i].address>UINT64_MAX-regions[i].size)return EINVAL;
		for(unsigned j=0;j<i;j++)if(!(regions[i].address>=regions[j].address+regions[j].size||
			regions[j].address>=regions[i].address+regions[i].size))return EINVAL;
	}
	return 0;
}

static bool acl_valid(bool lend,const gh_rm_acl*acl,unsigned count){
	if(!acl||count!=(lend?1U:2U))return false;
	for(unsigned i=0;i<count;i++)
		if(!acl[i].vmid||acl[i].vmid==UINT16_MAX||!acl[i].perm||(acl[i].perm&~7))return false;
	return lend||acl[0].vmid!=acl[1].vmid;
}

int gh_rm_parcel_validate(const gh_rm_parcel_spec*spec){
	if(!spec||!acl_valid(spec->lend,spec->acl,spec->acl_count))return EINVAL;
	if(spec->region_count>(spec->lend?1024U:GH_RM_MAX_SHARE_REGIONS))return E2BIG;
	if(spec->region_count>GH_RM_REGIONS_PER_CALL&&!spec->allow_append)return ENOTSUP;
	return regions_valid(spec->regions,spec->region_count);
}

static int encode_parcel(bool lend,uint32_t label,const gh_rm_acl*acl,unsigned acl_count,
	const gh_rm_region*regions,unsigned region_count,bool more,void*dst,size_t capacity,size_t*used,
	unsigned acl_width){
	if(used)*used=0;
	if(!dst||!used||!acl_valid(lend,acl,acl_count)||
		region_count>GH_RM_REGIONS_PER_CALL||regions_valid(regions,region_count))return EINVAL;
	if(acl_width!=2&&acl_width!=4)return EINVAL;
	if(acl_count>UINT_MAX/4||region_count>(SIZE_MAX-24-(size_t)acl_count*4)/16)return EOVERFLOW;
	size_t length=20+(size_t)acl_count*4+(size_t)region_count*16;
	if(length>GH_RM_MAX_PAYLOAD)return EMSGSIZE;
	if(capacity<length)return EMSGSIZE;
	uint8_t*p=dst;
	memset(p,0,length);
	p[2]=more?GH_RM_MEM_SHARE_FLAG_APPEND:0;
	gh_put_le32(p+4,label);
	if(acl_width==2)gh_put_le16(p+8,(uint16_t)acl_count);
	else gh_put_le32(p+8,acl_count);
	size_t cursor=12;
	for(unsigned i=0;i<acl_count;i++){
		gh_put_le16(p+cursor,acl[i].vmid);p[cursor+2]=acl[i].perm;cursor+=4;
	}
	gh_put_le16(p+cursor,(uint16_t)region_count);cursor+=4;
	for(unsigned i=0;i<region_count;i++,cursor+=16){
		gh_put_le64(p+cursor,regions[i].address);gh_put_le64(p+cursor+8,regions[i].size);
	}
	*used=length;
	return 0;
}

static int encode_parcel_modern(bool lend,uint32_t label,const gh_rm_acl*acl,unsigned acl_count,
	const gh_rm_region*regions,unsigned region_count,bool more,void*dst,size_t capacity,size_t*used){
	return encode_parcel(lend,label,acl,acl_count,regions,region_count,more,dst,capacity,used,2);
}

static int encode_parcel_legacy(bool lend,uint32_t label,const gh_rm_acl*acl,unsigned acl_count,
	const gh_rm_region*regions,unsigned region_count,bool more,void*dst,size_t capacity,size_t*used){
	return encode_parcel(lend,label,acl,acl_count,regions,region_count,more,dst,capacity,used,4);
}

static int encode_append(uint32_t handle,const gh_rm_region*regions,unsigned count,bool last,
	void*dst,size_t capacity,size_t*used){
	if(used)*used=0;
	if(!dst||!used||handle==GH_RM_INVALID_HANDLE||count>GH_RM_REGIONS_PER_CALL||regions_valid(regions,count))return EINVAL;
	if(count>(SIZE_MAX-12)/16)return EOVERFLOW;
	size_t length=12+(size_t)count*16;
	if(length>GH_RM_MAX_PAYLOAD)return EMSGSIZE;
	if(capacity<length)return EMSGSIZE;
	uint8_t*p=dst;
	memset(p,0,length);gh_put_le32(p,handle);p[4]=last?GH_RM_MEM_APPEND_FLAG_END:0;
	gh_put_le16(p+8,(uint16_t)count);
	for(unsigned i=0;i<count;i++){gh_put_le64(p+12+i*16,regions[i].address);gh_put_le64(p+20+i*16,regions[i].size);}
	*used=length;
	return 0;
}

int gh_rm_encode_reclaim(uint32_t handle,void*dst,size_t capacity){
	if(!dst||handle==GH_RM_INVALID_HANDLE)return EINVAL;
	if(capacity<8)return EMSGSIZE;
	gh_put_le32(dst,handle);
	gh_put_le32((uint8_t*)dst+4,0);
	return 0;
}

static int encode_config(uint16_t vmid,uint16_t auth,uint32_t handle,uint64_t image_offset,
	uint64_t image_size,uint64_t dt_offset,uint64_t dt_size,void*dst,size_t capacity,size_t*used){
	if(used)*used=0;
	if(!dst||!used||!vmid||handle==GH_RM_INVALID_HANDLE||capacity<40)return capacity<40?EMSGSIZE:EINVAL;
	memset(dst,0,40);uint8_t*p=dst;
	gh_put_le16(p,vmid);gh_put_le16(p+2,auth);gh_put_le32(p+4,handle);
	gh_put_le64(p+8,image_offset);gh_put_le64(p+16,image_size);
	gh_put_le64(p+24,dt_offset);gh_put_le64(p+32,dt_size);*used=40;
	return 0;
}

static bool valid_virq(uint32_t irq){return irq>=32&&(irq<=1019||(irq>=4096&&irq<5120));}

static int decode_resources(const void*data,size_t size,gh_rm_resource*out,unsigned limit,unsigned*count){
	if(count)*count=0;
	if(!data||!out||!count||size<4)return EINVAL;
	const uint8_t*p=data;uint32_t n=gh_get_le32(p);
	if(n>limit||n>(size-4)/44||size!=4+(size_t)n*44)return EPROTO;
	gh_rm_resource*tmp=calloc(n?:1,sizeof(*tmp));
	if(!tmp)return ENOMEM;
	unsigned vcpus=0;
	for(unsigned i=0;i<n;i++){
		const uint8_t*r=p+4+i*44;unsigned type=r[0];
		if (r[1]) {
			free(tmp);
			return EPROTO;
		}
		tmp[i]=(gh_rm_resource){.type=type,.partner=gh_get_le16(r+2),.handle=gh_get_le32(r+4),
			.label=gh_get_le32(r+8),.cap=gh_get_le64(r+12),.irq_handle=gh_get_le32(r+20),
			.irq=gh_get_le32(r+24),.base=gh_get_le64(r+28),.size=gh_get_le64(r+36)};
		bool known = type == GH_RM_RESOURCE_BELL_TX || type == GH_RM_RESOURCE_BELL_RX ||
			type == GH_RM_RESOURCE_MSGQ_TX || type == GH_RM_RESOURCE_MSGQ_RX ||
			type == GH_RM_RESOURCE_VCPU || type == GH_RM_RESOURCE_MEM_EXTENT ||
			type == GH_RM_RESOURCE_ADDR_SPACE;
		if (!known) {
			free(tmp);
			return EPROTO;
		}
		bool needs_cap = type != GH_RM_RESOURCE_MEM_EXTENT &&
			type != GH_RM_RESOURCE_ADDR_SPACE;
		if (known && needs_cap && (!tmp[i].cap || tmp[i].cap == UINT64_MAX)) {
			free(tmp);
			return EPROTO;
		}
		if (tmp[i].cap)
			for (unsigned j = 0; j < i; j++)
				if (tmp[j].cap == tmp[i].cap) {
					free(tmp);
					return EPROTO;
				}
		if(type==GH_RM_RESOURCE_VCPU){
			if(!valid_virq(tmp[i].irq)||tmp[i].label>=64)return free(tmp),EPROTO;
			for(unsigned j=0;j<i;j++)if(tmp[j].type==type&&tmp[j].label==tmp[i].label)return free(tmp),EPROTO;
			for(unsigned j=0;j<i;j++)if(tmp[j].irq==tmp[i].irq)return free(tmp),EPROTO;
			vcpus++;
		}
	}
	if(n&&!vcpus){free(tmp);return EPROTO;}
	memcpy(out,tmp,(size_t)n*sizeof(*out));*count=n;free(tmp);return 0;
}

static int decode_note(uint32_t id,const void*data,size_t size,gh_rm_note*out){
	if(!data||!out)return EINVAL;
	const uint8_t*p=data;*out=(gh_rm_note){.id=id};
	if(id==GH_RM_VM_STATUS){
		if(size!=8||gh_get_le16(p+2)||p[6]||p[7]||p[4]>GH_RM_VM_STATUS_RESET_FAILED||p[4]==7)return EPROTO;
		out->vmid=gh_get_le16(p);out->tag=p[4];return 0;
	}
	if(id==GH_RM_VM_EXITED){
		if(size<8||gh_get_le32(p+4)!=size-8)return EPROTO;
		out->vmid=gh_get_le16(p);out->tag=9;return 0;
	}
	if(id==GH_RM_MEM_ACCEPTED||id==GH_RM_MEM_RELEASED){
		if(size!=12||gh_get_le16(p+6)||gh_get_le32(p)==UINT32_MAX)return EPROTO;
		out->handle=gh_get_le32(p);out->vmid=gh_get_le16(p+4);out->tag=gh_get_le32(p+8);return 0;
	}
	if(id==GH_RM_MEM_SHARED){
		gh_rm_message message={.data=(uint8_t*)data,.capacity=size,.size=size,.id=id,
			.type=3,.complete=true};
		gh_rm_memory_note note;
		int result=gh_rm_memory_notification(&message,&note);
		if(result)return result;
		*out=(gh_rm_note){.id=id,.handle=note.handle,.vmid=note.vmid,.tag=note.tag,.label=note.label};
		return 0;
	}
	return ENOTSUP;
}

const gh_rm_codec gh_rm_codec_common={.kind=GH_RM_WIRE_COMMON_V1,.acl_width=2,
	.accept=&gh_rm_fixed_accept_v1,
	.encode_parcel=encode_parcel_modern,.encode_append=encode_append,.encode_config=encode_config,
	.decode_resources=decode_resources,.decode_note=decode_note};
const gh_rm_codec gh_rm_codec_modern={.kind=GH_RM_WIRE_MODERN,.acl_width=2,
	.accept=&gh_rm_fixed_accept_v1,
	.encode_parcel=encode_parcel_modern,.encode_append=encode_append,.encode_config=encode_config,
	.decode_resources=decode_resources,.decode_note=decode_note};
const gh_rm_codec gh_rm_codec_legacy={.kind=GH_RM_WIRE_LEGACY,.acl_width=4,
	.accept=&gh_rm_fixed_accept_v1,
	.encode_parcel=encode_parcel_legacy,.encode_append=encode_append,.encode_config=encode_config,
	.decode_resources=decode_resources,.decode_note=decode_note};

const gh_rm_codec*gh_rm_codec_for_entry(enum gh_entry entry){
	return entry==GH_ENTRY_RAW?&gh_rm_codec_legacy:&gh_rm_codec_common;
}
