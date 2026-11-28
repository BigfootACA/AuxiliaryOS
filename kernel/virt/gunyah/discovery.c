/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gunyah-private.h"
#include<errno.h>
#include<string.h>

#define GH_INFO_VALID BIT(31)
#define GH_INFO_OWNER_RM 3U
#define GH_INFO_ID_RM 0U
#define GH_BOOT_MAGIC UINT32_C(0xc06b0071)

static bool range_ok(size_t offset,size_t length,size_t size){
	return offset<=size&&length<=size-offset;
}

int gh_rm_parse_info_area(const void*data,size_t size,gh_rm_endpoint*out){
	const uint8_t*bytes=data;
	uint64_t caps[2]={0};
	uint32_t virqs[2]={0},depth[2]={0},max_size[2]={0};
	unsigned found=0;
	if(!data||!out||size<16||size>1024*1024)return EINVAL;
	for(size_t cursor=0;cursor+16<=size;cursor+=16){
		uint16_t id=gh_get_le16(bytes+cursor);
		uint16_t owner=gh_get_le16(bytes+cursor+2);
		uint32_t length=gh_get_le32(bytes+cursor+4);
		uint32_t offset=gh_get_le32(bytes+cursor+8);
		uint32_t flags=gh_get_le32(bytes+cursor+12);
		if(!id&&!owner&&!length&&!offset&&!flags)break;
		if(!(flags&GH_INFO_VALID)||owner!=GH_INFO_OWNER_RM||id!=GH_INFO_ID_RM||found)return EPROTO;
		if(!length||length<40||!range_ok(offset,length,size)||offset<16)return EPROTO;
		const uint8_t*p=bytes+offset;
		if(length<40||gh_get_le64(p)==UINT64_MAX||gh_get_le64(p+8)==UINT64_MAX||
			!gh_get_le64(p)||!gh_get_le64(p+8))return EPROTO;
		caps[0]=gh_get_le64(p);caps[1]=gh_get_le64(p+8);
		virqs[0]=gh_get_le32(p+16);virqs[1]=gh_get_le32(p+20);
		depth[0]=gh_get_le32(p+24);depth[1]=gh_get_le32(p+32);
		max_size[0]=gh_get_le32(p+28);max_size[1]=gh_get_le32(p+36);
		if(caps[0]==caps[1]||virqs[0]==virqs[1]||!virqs[0]||!virqs[1]||
			virqs[0]>=4096||virqs[1]>=4096||!depth[0]||!depth[1]||
			max_size[0]<GH_RM_PACKET_SIZE||max_size[1]<GH_RM_PACKET_SIZE)return EPROTO;
		found=1;
	}
	if(!found)return ENODEV;
	*out=(gh_rm_endpoint){.source_tag=GH_RM_IO_SOURCE_INFO_AREA,
		.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ,.tx_cap=caps[0],.rx_cap=caps[1],
		.tx_virq=virqs[0],.rx_virq=virqs[1],.tx_depth=depth[0],.rx_depth=depth[1],
		.tx_max_size=max_size[0],.rx_max_size=max_size[1]};
	return 0;
}

int gh_rm_parse_boot_info(const void*data,size_t size,gh_rm_boot_info*out){
	const uint8_t*p=data;
	if(!data||!out||size<88)return EINVAL;
	uint32_t magic=gh_get_le32(p),version=gh_get_le32(p+4),length=gh_get_le32(p+8),count=gh_get_le32(p+20);
	if(magic!=GH_BOOT_MAGIC||version!=1||length<88||length>size||count>4)return EPROTO;
	gh_rm_boot_info result={.version=version,.size=length,.dtbo_count=count};
	for(unsigned i=0;i<count;i++){
		uint64_t base=gh_get_le64(p+24+i*16),span=gh_get_le64(p+32+i*16);
		if(!base||!span||span>64*1024||base>UINT64_MAX-span)return EPROTO;
		for(unsigned j=0;j<i;j++)if(result.dtbo[j].base==base||
			!(base+span<=result.dtbo[j].base||result.dtbo[j].base+result.dtbo[j].size<=base))return EPROTO;
		result.dtbo[i]=(typeof(result.dtbo[i])){.base=base,.size=span};
	}
	*out=result;
	return 0;
}

bool gh_rm_endpoint_equal(const gh_rm_endpoint*a,const gh_rm_endpoint*b){
	return a&&b&&!memcmp(a,b,sizeof(*a));
}
