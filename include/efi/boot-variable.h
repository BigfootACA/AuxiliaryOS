/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_BOOT_VARIABLE_H
#define EFI_BOOT_VARIABLE_H
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<efi/protocols/device_path.h>

#define EFI_BOOT_DATA_MAX (64U*1024U)
#define EFI_LOAD_OPTION_HEADER 6U
#define EFI_LOAD_OPTION_ACTIVE 0x00000001U
#define EFI_LOAD_OPTION_FORCE_RECONNECT 0x00000002U
#define EFI_LOAD_OPTION_HIDDEN 0x00000008U
#define EFI_LOAD_OPTION_CATEGORY 0x00001f00U
#define EFI_LOAD_OPTION_CATEGORY_BOOT 0x00000000U
#define EFI_LOAD_OPTION_CATEGORY_APP 0x00000100U
#define EFI_LOAD_OPTION_MASK (EFI_LOAD_OPTION_ACTIVE|EFI_LOAD_OPTION_FORCE_RECONNECT|\
	EFI_LOAD_OPTION_HIDDEN|EFI_LOAD_OPTION_CATEGORY)

static inline bool efi_boot_indexed(const char*name,const char*prefix){
	size_t length=strlen(prefix);
	if(strncmp(name,prefix,length)||strlen(name)!=length+4)return false;
	for(size_t i=length;i<length+4;i++)
		if(!((name[i]>='0'&&name[i]<='9')||(name[i]>='A'&&name[i]<='F')))return false;
	return true;
}

static inline int efi_boot_variable_name(const char*name,const void*guid,bool writing){
	static const uint8_t global[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	if(!name||!guid)return -EINVAL;
	if(memcmp(guid,global,sizeof(global)))return -EACCES;
	if(strcmp(name,"BootOrder")&&strcmp(name,"DriverOrder")&&strcmp(name,"BootNext")&&
		strcmp(name,"Timeout")&&strcmp(name,"OsIndications")&&
		(writing||strcmp(name,"BootCurrent"))&&
		!efi_boot_indexed(name,"Boot")&&!efi_boot_indexed(name,"Driver"))return -EACCES;
	return 0;
}

static inline int efi_boot_variable_policy(const char*name,const void*guid,uint32_t attrs,size_t size){
	int r=efi_boot_variable_name(name,guid,true);
	if(r)return r;
	if(size>EFI_BOOT_DATA_MAX||attrs&~0x7fU)return -EINVAL;
	if(attrs&0x38U)return -EACCES;
	if(!size&&!(attrs&0x40U))return attrs==0||attrs==7?0:-EINVAL;
	return (attrs&~0x40U)==7?0:-EINVAL;
}

static inline uint16_t efi_boot_u16(const uint8_t*data){
	return (uint16_t)data[0]|((uint16_t)data[1]<<8);
}

static inline bool efi_device_path_node_valid(const uint8_t*node,size_t length){
	if(!node[0]||node[0]>5||!node[1])return false;
	if(node[0]==1&&node[1]==1&&length!=6)return false;
	if(node[0]==2&&node[1]==1&&length!=12)return false;
	if(node[0]==1&&node[1]==3&&length!=sizeof(memmap_device_path))return false;
	if(node[0]==1&&node[1]==5&&length!=sizeof(controller_device_path))return false;
	if(((node[0]==1&&node[1]==4)||(node[0]==3&&node[1]==10)||
	    (node[0]==4&&node[1]==3))&&length<sizeof(vendor_device_path))return false;
	if(node[0]==3&&node[1]==MSG_MAC_ADDR_DP&&length!=sizeof(mac_addr_device_path))return false;
	if(node[0]==3&&node[1]==MSG_VLAN_DP&&length!=sizeof(vlan_device_path))return false;
	if(node[0]==3&&node[1]==MSG_IPv4_DP&&length!=sizeof(ipv4_device_path))return false;
	if(node[0]==3&&node[1]==MSG_IPv6_DP&&length!=sizeof(ipv6_device_path))return false;
	if(node[0]==4&&node[1]==MEDIA_HARDDRIVE_DP&&length!=sizeof(harddrive_device_path))return false;
	if(node[0]==4&&node[1]==MEDIA_CDROM_DP&&length!=sizeof(cdrom_device_path))return false;
	if(node[0]==4&&(node[1]==MEDIA_PROTOCOL_DP||node[1]==MEDIA_PIWG_FW_FILE_DP||
	   node[1]==MEDIA_PIWG_FW_VOL_DP)&&length!=sizeof(media_protocol_device_path))return false;
	if(node[0]==4&&node[1]==MEDIA_RELATIVE_OFFSET_RANGE_DP&&
	   length!=sizeof(media_relative_offset_range_device_path))return false;
	if(node[0]==4&&node[1]==MEDIA_RAM_DISK_DP&&length!=sizeof(media_ram_disk_device_path))return false;
	if(node[0]==3&&node[1]==MSG_URI_DP&&length<=sizeof(uri_device_path))return false;
	if(node[0]==BBS_DEVICE_PATH&&node[1]==BBS_BBS_DP){
		if(length<=sizeof(bbs_bbs_device_path)||node[length-1])return false;
		if(memchr(node+sizeof(bbs_bbs_device_path),0,
		   length-sizeof(bbs_bbs_device_path))!=node+length-1)return false;
	}
	if(node[0]==4&&node[1]==4){
		if(length<6||(length&1U))return false;
		for(size_t offset=4;offset<length;offset+=2){
			uint16_t unit=(uint16_t)node[offset]|((uint16_t)node[offset+1]<<8);
			if(!unit)return offset+2==length;
			if(unit>=0xdc00U&&unit<=0xdfffU)return false;
			if(unit>=0xd800U&&unit<=0xdbffU){
				uint16_t next;
				if(offset+4>length)return false;
				next=(uint16_t)node[offset+2]|((uint16_t)node[offset+3]<<8);
				if(next<0xdc00U||next>0xdfffU)return false;
				offset+=2;
			}
		}
		return false;
	}
	return true;
}

static inline bool efi_load_option_valid(const char*name,const void*data,size_t length){
	const uint8_t*bytes=data;
	size_t position,description_end,paths_end;
	uint32_t attributes;
	uint16_t path_length,node_length;
	bool instance=false;
	if(!bytes||length<EFI_LOAD_OPTION_HEADER)return false;
	attributes=(uint32_t)bytes[0]|((uint32_t)bytes[1]<<8)|
		((uint32_t)bytes[2]<<16)|((uint32_t)bytes[3]<<24);
	if(attributes&~EFI_LOAD_OPTION_MASK)return false;
	if(efi_boot_indexed(name,"Boot")&&(attributes&EFI_LOAD_OPTION_CATEGORY)&&
	   (attributes&EFI_LOAD_OPTION_CATEGORY)!=EFI_LOAD_OPTION_CATEGORY_APP)return false;
	path_length=(uint16_t)bytes[4]|((uint16_t)bytes[5]<<8);
	description_end=0;
	for(position=6;position+2<=length;position+=2){
		uint16_t unit=(uint16_t)bytes[position]|((uint16_t)bytes[position+1]<<8);
		if(!unit){description_end=position+2;break;}
		if(unit>=0xdc00U&&unit<=0xdfffU)return false;
		if(unit>=0xd800U&&unit<=0xdbffU){
			uint16_t next;
			if(position+4U>length)return false;
			next=(uint16_t)bytes[position+2]|((uint16_t)bytes[position+3]<<8);
			if(next<0xdc00U||next>0xdfffU)return false;
			position+=2;
		}
	}
	if(!description_end||description_end+path_length>length)return false;
	paths_end=description_end+path_length;
	for(position=description_end;position<paths_end;){
		if(position+4U>paths_end)return false;
		node_length=(uint16_t)bytes[position+2]|((uint16_t)bytes[position+3]<<8);
		if(node_length<4U||node_length>paths_end-position)return false;
		if(bytes[position]==0x7f){
			if(node_length!=4U)return false;
			if(bytes[position+1]==0xff)
				return position+4U==paths_end&&(instance||position==description_end);
			if(bytes[position+1]!=0x01||!instance)return false;
			instance=false;
		}else{
			if(!efi_device_path_node_valid(bytes+position,node_length))return false;
			instance=true;
		}
		position+=node_length;
	}
	return false;
}

/* Validate the complete value, including the old bytes of an append. */
static inline int efi_boot_variable_payload(const char*name,const void*bytes,size_t size){
	if(!bytes||size>EFI_BOOT_DATA_MAX)return -EINVAL;
	if(!strcmp(name,"BootOrder")||!strcmp(name,"DriverOrder"))return size%2?-EINVAL:0;
	if(!strcmp(name,"BootNext")||!strcmp(name,"Timeout"))return size==2?0:-EINVAL;
	if(!strcmp(name,"OsIndications"))return size==8?0:-EINVAL;
	return efi_load_option_valid(name,bytes,size)?0:-EINVAL;
}
#endif
