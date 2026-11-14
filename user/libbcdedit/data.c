/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Object and element tables follow the public Boot Configuration Data
 * element format: four class bits, four format bits and a 24-bit subtype.
 */

#include"bcd-internal.h"
#include<string.h>
#include<strings.h>
#include<errno.h>
#include<sys/random.h>

const bcd_guid_entry bcd_guids[]={
	{"bootmgr",{{0x9d,0xea,0x86,0x2c,0x5c,0xdd,0x4e,0x70,0xac,0xc1,0xf3,0x2b,0x34,0x4d,0x47,0x95}}},
	{"fwbootmgr",{{0xa5,0xa3,0x0f,0xa2,0x3d,0x06,0x4e,0x9f,0xb5,0xf4,0xa0,0x1d,0xf9,0xd1,0xfc,0xba}}},
	{"memdiag",{{0xb2,0x72,0x1d,0x73,0x1d,0xb4,0x4c,0x62,0xbf,0x78,0xc5,0x48,0xa8,0x80,0x14,0x2d}}},
	{"resume",{{0x14,0x7a,0xa5,0x09,0x03,0x58,0x44,0x73,0xb8,0x3b,0xd9,0x50,0xdd,0xa0,0x06,0x15}}},
	{"ntldr",{{0x46,0x6f,0x5a,0x88,0x0a,0xf2,0x4f,0x76,0x90,0x38,0x09,0x5b,0x17,0x0d,0xc2,0x1c}}},
	{"current",{{0xfa,0x92,0x64,0x93,0x6f,0x1c,0x41,0x93,0xa4,0x14,0x58,0xf0,0xb2,0x45,0x6d,0x1e}}},
	{"badmemory",{{0x51,0x89,0xb2,0x5c,0x55,0x58,0x4b,0xf2,0xbc,0xa4,0x28,0x9b,0x11,0xbd,0x29,0xe2}}},
	{"bootloadersettings",{{0x6e,0xfb,0x52,0xbf,0x17,0x66,0x41,0xdb,0xa6,0xb3,0x0e,0xe5,0xef,0xf7,0x2b,0xd7}}},
	{"dbgsettings",{{0x46,0x36,0x85,0x6e,0x54,0x0f,0x41,0x70,0xa1,0x30,0xa8,0x47,0x76,0xf4,0xc6,0x54}}},
	{"emssettings",{{0x0c,0xe4,0x99,0x1b,0xe6,0xb3,0x4b,0x16,0xb2,0x3c,0x5e,0x0d,0x92,0x50,0xe5,0xd9}}},
	{"globalsettings",{{0x7e,0xa2,0xe1,0xac,0x2e,0x61,0x47,0x28,0xaa,0xa3,0x89,0x6d,0x9d,0x0a,0x9f,0x0e}}},
	{"resumeloadersettings",{{0x1a,0xfa,0x9c,0x49,0x16,0xab,0x4a,0x5c,0x90,0x1b,0x21,0x28,0x02,0xda,0x94,0x60}}},
	{"hypervisorsettings",{{0x7f,0xf6,0x07,0xe0,0x43,0x95,0x11,0xdb,0xb0,0xde,0x08,0x00,0x20,0x0c,0x9a,0x66}}},
	{0},
};

const bcd_object_type_entry bcd_object_types[]={
	{0x10000000,"Inherit"},{0x10100000,"Firmware"},
	{0x10100001,"Firmware-FWBootMgr"},{0x10100002,"Firmware-BootMgr"},
	{0x101fffff,"Firmware-Firmware"},{0x10200000,"Boot"},
	{0x10200003,"Boot-OSLoader"},{0x10200004,"Boot-Resume"},
	{0x10200005,"Boot-MemDiag"},{0x10300000,"Legacy"},
	{0x10300006,"Legacy-NtLdr"},{0x10300007,"Legacy-SetupLdr"},
	{0x10300008,"Legacy-BootSector"},{0x10400000,"RealMode"},
	{0x10400008,"RealMode-BootSector"},{0x10400009,"RealMode-Startup"},
	{0x1020000a,"RealMode-BootApp"},{0x20000000,"Inherit"},
	{0x20100000,"Inherit-Any"},{0x20200001,"Inherit-FWBootMgr"},
	{0x20200002,"Inherit-BootMgr"},{0x20200003,"Inherit-OSLoader"},
	{0x20200004,"Inherit-Resume"},{0x20200005,"Inherit-MemDiag"},
	{0x20200006,"Inherit-NtLdr"},{0x20200008,"Inherit-BootSector"},
	{0x20300000,"Inherit-Device"},{0x30000000,"Device"},{0},
};

#define BCD_ELEMENT_CLASS_LIMIT 8
static const bcd_element_class_desc*element_classes[BCD_ELEMENT_CLASS_LIMIT];
static size_t element_class_count;

int bcd_element_class_register(const bcd_element_class_desc*element_class){
	if(!element_class||!element_class->entries)return -EINVAL;
	if(element_class_count==BCD_ELEMENT_CLASS_LIMIT)return -ENOMEM;
	for(size_t i=0;i<element_class_count;i++)
		if(element_classes[i]==element_class)return -EEXIST;
	element_classes[element_class_count++]=element_class;
	return 0;
}

const bcd_guid_entry*bcd_guid_find_name(const char*name){
	size_t length;
	if(!name)return NULL;
	length=strlen(name);
	if(length>2&&name[0]=='{'&&name[length-1]=='}')name++,length-=2;
	for(size_t i=0;bcd_guids[i].name;i++)
		if(strlen(bcd_guids[i].name)==length&&
			!strncasecmp(name,bcd_guids[i].name,length))return &bcd_guids[i];
	return NULL;
}

const bcd_guid_entry*bcd_guid_find_value(const bcd_guid*guid){
	if(!guid)return NULL;
	for(size_t i=0;bcd_guids[i].name;i++)
		if(!memcmp(&bcd_guids[i].guid,guid,sizeof(*guid)))return &bcd_guids[i];
	return NULL;
}

const bcd_object_type_entry*bcd_object_type_find(uint32_t type){
	for(size_t i=0;bcd_object_types[i].name;i++)
		if(bcd_object_types[i].type==type)return &bcd_object_types[i];
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_find(uint32_t type){
	for(size_t table=0;table<element_class_count;table++)
		for(const bcd_element_type_entry*entry=element_classes[table]->entries;entry->name;entry++)
			if(entry->type==type)return entry;
	return NULL;
}

const bcd_object_type_entry*bcd_object_type_find_name(const char*name){
	static const struct{const char*name;uint32_t type;}aliases[]={
		{"BOOTSECTOR",0x10300008},{"OSLOADER",0x10200003},
		{"RESUME",0x10200004},{"MEMDIAG",0x10200005},
		{"NTLDR",0x10300006},{"SETUPLDR",0x10300007},
		{"FWBOOTMGR",0x10100001},{"BOOTMGR",0x10100002},
		{"STARTUP",0x10400009},{"BOOTAPP",0x1020000a},
		{"DEVICE",0x30000000},{0,0},
	};
	if(!name)return NULL;
	for(size_t i=0;aliases[i].name;i++)
		if(!strcasecmp(name,aliases[i].name))
			return bcd_object_type_find(aliases[i].type);
	for(size_t i=0;bcd_object_types[i].name;i++)
		if(!strcasecmp(name,bcd_object_types[i].name))
			return &bcd_object_types[i];
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_find_name(const char*name){
	static const struct{const char*name;uint32_t type;}aliases[]={
		{"device",0x11000001},{"path",0x12000002},
		{"description",0x12000004},{"locale",0x12000005},
		{"osdevice",0x21000001},
		{"systemroot",0x22000002},{0,0},
	};
	if(!name)return NULL;
	for(size_t i=0;aliases[i].name;i++)
		if(!strcasecmp(name,aliases[i].name))
			return bcd_element_type_find(aliases[i].type);
	for(size_t table=0;table<element_class_count;table++)
		for(const bcd_element_type_entry*entry=element_classes[table]->entries;entry->name;entry++)
			if(!strcasecmp(name,entry->name))return entry;
	return NULL;
}

const char*bcd_guid_name(const bcd_guid*guid){
	const bcd_guid_entry*entry=bcd_guid_find_value(guid);
	return entry?entry->name:NULL;
}

static bool bcd_element_class_match(
	const bcd_element_class_desc*element_class,uint32_t object,bool specific
){
	if((element_class->objects[0]!=0)!=specific)return false;
	if(!specific)return true;
	for(size_t index=0;index<4;index++)
		if(element_class->objects[index]==object)return true;
	return false;
}

const bcd_element_type_entry*bcd_element_type_for_object(uint32_t object,const char*name){
	const bcd_element_type_entry*alias=bcd_element_type_find_name(name);
	if(!alias)return NULL;
	for(size_t pass=0;pass<2;pass++)
		for(size_t table=0;table<element_class_count;table++){
			if(!bcd_element_class_match(element_classes[table],object,pass==0))
				continue;
			for(const bcd_element_type_entry*entry=element_classes[table]->entries;entry->name;entry++)
				if(!strcasecmp(alias->name,entry->name))return entry;
		}
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_for_value(uint32_t object,uint32_t type){
	for(size_t pass=0;pass<2;pass++)
		for(size_t table=0;table<element_class_count;table++){
			if(!bcd_element_class_match(element_classes[table],object,pass==0))
				continue;
			for(const bcd_element_type_entry*entry=element_classes[table]->entries;entry->name;entry++)
				if(entry->type==type)return entry;
		}
	return NULL;
}

bool bcd_object_type_parse(const char*name,uint32_t*type){
	const bcd_object_type_entry*entry=bcd_object_type_find_name(name);
	if(!entry||!type)return false;
	*type=entry->type;
	return true;
}

bool bcd_element_type_parse(const char*name,uint32_t*type){
	const bcd_element_type_entry*entry=bcd_element_type_find_name(name);
	if(!entry||!type)return false;
	*type=entry->type;
	return true;
}

bool bcd_guid_generate(bcd_guid*guid){
	if(!guid||getrandom(guid->bytes,sizeof(guid->bytes),0)!=sizeof(guid->bytes))
		return false;
	guid->bytes[6]=(guid->bytes[6]&0x0f)|0x40;
	guid->bytes[8]=(guid->bytes[8]&0x3f)|0x80;
	return true;
}
