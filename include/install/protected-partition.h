/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_INCLUDE_INSTALL_PROTECTED_PARTITION_H
#define AUXILIARYOS_INCLUDE_INSTALL_PROTECTED_PARTITION_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define INSTALL_PARTITION_GUID_SIZE 16U
#define INSTALL_PARTITION_GUID_TEXT_SIZE 37U

typedef enum install_partition_class{
	INSTALL_PARTITION_NORMAL=0,
	INSTALL_PARTITION_INSTALL_TARGET,
	INSTALL_PARTITION_ALWAYS_DENY,
}install_partition_class;

typedef struct install_partition_authorization{
	bool verified;
	const char *const *allow_labels;
	size_t allow_label_count;
	/* -1 means no slot restriction, 0 is _a, 1 is _b. */
	int active_slot;
}install_partition_authorization;

static inline bool install_protected_partition_guid_format(
	const uint8_t guid[INSTALL_PARTITION_GUID_SIZE],
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE]
){
	static const char hex[]="0123456789abcdef";
	size_t at=0;
	if(!guid||!text)return false;
#define INSTALL_PUT(_value) do{unsigned int value=(_value);\
	text[at++]=hex[(value>>4)&15U];text[at++]=hex[value&15U];}while(0)
	INSTALL_PUT(guid[3]);INSTALL_PUT(guid[2]);INSTALL_PUT(guid[1]);
	INSTALL_PUT(guid[0]);text[at++]='-';
	INSTALL_PUT(guid[5]);INSTALL_PUT(guid[4]);text[at++]='-';
	INSTALL_PUT(guid[7]);INSTALL_PUT(guid[6]);text[at++]='-';
	INSTALL_PUT(guid[8]);INSTALL_PUT(guid[9]);text[at++]='-';
	for(size_t i=10;i<16;i++)INSTALL_PUT(guid[i]);
#undef INSTALL_PUT
	text[at]=0;
	return true;
}

static inline bool install_protected_partition_guid_is_zero(
	const uint8_t guid[INSTALL_PARTITION_GUID_SIZE]
){
	uint8_t any=0;
	if(!guid)return true;
	for(size_t i=0;i<INSTALL_PARTITION_GUID_SIZE;i++)any|=guid[i];
	return !any;
}

static inline int install_protected_partition_hex(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static inline bool install_protected_partition_guid_parse(const char *text,
	uint8_t guid[INSTALL_PARTITION_GUID_SIZE]
){
	size_t length;
	char clean[INSTALL_PARTITION_GUID_TEXT_SIZE];
	if(!text||!guid)return false;
	length=0;
	while(text[length])length++;
	if(length==INSTALL_PARTITION_GUID_TEXT_SIZE+1&&text[0]=='{'&&
		text[length-1]=='}')text++,length-=2;
	if(length!=INSTALL_PARTITION_GUID_TEXT_SIZE-1)return false;
	for(size_t i=0;i<length;i++)clean[i]=text[i];
	clean[length]=0;
	if(clean[8]!='-'||clean[13]!='-'||clean[18]!='-'||clean[23]!='-')
		return false;
#define INSTALL_PAIR(_text,_index) do{int high=install_protected_partition_hex((_text)[0]);\
	int low=install_protected_partition_hex((_text)[1]);\
	if(high<0||low<0){return false;}\
	guid[_index]=(uint8_t)((high<<4)|low);}while(0)
	INSTALL_PAIR(clean+6,0);INSTALL_PAIR(clean+4,1);
	INSTALL_PAIR(clean+2,2);INSTALL_PAIR(clean+0,3);
	INSTALL_PAIR(clean+11,4);INSTALL_PAIR(clean+9,5);
	INSTALL_PAIR(clean+16,6);INSTALL_PAIR(clean+14,7);
	INSTALL_PAIR(clean+19,8);INSTALL_PAIR(clean+21,9);
	for(size_t i=0;i<6;i++)INSTALL_PAIR(clean+24+i*2U,10U+i);
#undef INSTALL_PAIR
	return true;
}

static inline bool install_protected_partition_name_equal(const char *name,
	size_t length,const char *value
){
	size_t value_length=0;
	if(!name)return false;
	while(value[value_length])value_length++;
	if(value_length!=length)return false;
	for(size_t i=0;i<length;i++){
		unsigned char left=(unsigned char)name[i];
		unsigned char right=(unsigned char)value[i];
		if(left>='A'&&left<='Z')left=(unsigned char)(left-'A'+'a');
		if(right>='A'&&right<='Z')right=(unsigned char)(right-'A'+'a');
		if(left!=right)return false;
	}
	return true;
}

static inline bool install_protected_partition_name_matches(const char *label,
	size_t label_length
){
	static const char*const names[]={
		"rpmb","persist","modem","modemst1","modemst2","fsg","fsc",
		"keymaster","keymint","gatekeeper","tee","trustzone","tz","tzsc",
		"spuservice","spunvm","abl","xbl","xbl_config","xbl_ramdump",
		"xbl_sc","xbl_sc_logs","aop","aop_config","hyp","devcfg","qupfw",
		"uefisecapp","imagefv","shrm","cpucp","cpucp_dtb","ddr","cdt",
		"secdata","storsec","toolsfv","devinfo","frp","keystore","dsp",
		"bootloader","pvmfw","soccp_debug","soccp_dcd","pdp","pdp_cdb","mdcompress",
		"connsec","dpm","qweslicstore","qmcs",
	};
	size_t first=0,last=label_length;
	if(!label||!label_length)return false;
	while(first<last&&(label[first]==' '||label[first]=='\t'||
		label[first]=='\r'||label[first]=='\n'))first++;
	while(last>first&&(label[last-1]==' '||label[last-1]=='\t'||
		label[last-1]=='\r'||label[last-1]=='\n'))last--;
	if(last>first+2U&&label[last-2U]=='_'&&
		(label[last-1U]=='a'||label[last-1U]=='A'||
		 label[last-1U]=='b'||label[last-1U]=='B'))last-=2;
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++)
		if(install_protected_partition_name_equal(label+first,last-first,names[i]))
			return true;
	return false;
}

static inline bool install_protected_partition_type_matches(
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	static const char*const types[]={
		"a11d2a7c-d82a-4c2f-8a01-1805240e6626",
		"a053aa7f-40b8-4b1c-ba08-2f68ac71a4f4",
		"e1a6a689-0c8d-4cc6-b4e8-55a4320fbd8a",
		"bd6928a1-4ce0-a038-4f3a-1495e3eddffb",
		"f65d4b16-343d-4e25-aafc-be99b6556a6d",
		"21d1219f-2ed1-4ab4-930a-41a16ae75f7f",
		"be8a7e08-1b7a-4cae-993a-d5b7fb55b3c2",
		"17911177-c9e6-4372-933c-804b678e666f",
		"cb74ca22-2f0d-4b82-a1d6-c4213f348d73",
		"1e8615bd-6d8c-41ad-b3ea-50e8bf40e43f",
		"741813d2-8c87-4465-8c69-032c771ccce7",
		"d69e90a5-4cab-0071-f6df-ab977f141a7f",
		"3d12f234-c882-4b46-a20c-17d52c8fc03d",
		"6cb747f1-c2ef-4092-add0-ca39f79c7af4",
		"7efe5010-2a1a-4a1a-b8bc-990257813512",
		"0382f197-e41f-4e84-b18b-0b564aead875",
		"6c6018bc-4fbe-40c5-b148-4bcb1db23748",
		"57213a2b-39de-4184-97de-645d37913e4e",
		"f26e5b94-3eec-489e-bdda-0ffe33ab82a8",
		"6e5554c2-eaf7-4e75-bf14-ba2e3cc13d3c",
		"95825ee7-01dd-4a7c-a9ee-8c37b997fec4",
		"88ce4b5f-616e-4549-b875-565dad984951",
		"d67cc91f-b88a-43fa-9b3a-12ef5a1892dc",
		"bf795a2c-f2ea-4110-85ea-95cc43fe1532",
		"4d65ef4c-6b68-4563-80b5-2b079a9e649b",
		"23bc2066-6df0-4869-b84d-84b6247e3c53",
		"39f567c2-cbaa-4378-a88a-f1912512ce10",
		"c49242aa-4c04-43c5-9e81-817af9c23ad5",
		"358740b1-34bd-4e4c-9656-3454f0a8fdd9",
		"7bab3c93-5f73-4d02-b8cb-5b9f899d29a8",
		"65addcf4-0c5c-4d9a-ac2d-d90b5cbfcd03",
		"97745aba-135a-44c3-9adc-05616173c24c",
		"bc0330eb-3410-4951-a617-03898dbe3372",
		"02db45fe-ad1b-4cb6-aecc-0042c637defa",
		"165bd6bc-9250-4ac8-95a7-a93f4a440066",
		"76cfc7ef-039d-4e2c-b81e-4dd8c2cb2a93",
		"c6a5a9f5-86cd-4bea-a2ca-6c58644b0da8",
		"6a716f7c-b68a-4977-9afe-452be73594a6",
		"478dea49-abe9-4391-85df-bf4bc2eb08f6",
		"e42e2b4c-33b0-429b-b1ef-d341c547022c",
		"91fdd2b9-8ed3-4176-bc42-260f2e34d04a",
		"f7eecb66-781a-439a-8955-70e12ed4a7a0",
		"a7a4f43a-888f-4913-8c2b-e1bc64bce08f",
	};
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE];
	if(!install_protected_partition_guid_format(type_guid,text))return true;
	for(size_t i=0;i<sizeof(types)/sizeof(*types);i++)
		if(install_protected_partition_name_equal(text,
			INSTALL_PARTITION_GUID_TEXT_SIZE-1U,types[i]))
			return true;
	return false;
}

static inline bool install_protected_partition_install_name_matches(
	const char *label,size_t label_length
){
	static const char*const names[]={
		"boot","init_boot","vendor_boot","dtbo","vbmeta","vbmeta_system",
		"vbmeta_vendor","recovery","super","metadata","uefi","esp",
		"efi","xbootldr",
	};
	size_t first=0,last=label_length;
	if(!label||!label_length)return false;
	while(first<last&&(label[first]==' '||label[first]=='\t'||
		label[first]=='\r'||label[first]=='\n'))first++;
	while(last>first&&(label[last-1]==' '||label[last-1]=='\t'||
		label[last-1]=='\r'||label[last-1]=='\n'))last--;
	if(last>first+2U&&label[last-2U]=='_'&&
		(label[last-1U]=='a'||label[last-1U]=='A'||
		 label[last-1U]=='b'||label[last-1U]=='B'))last-=2;
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++)
		if(install_protected_partition_name_equal(label+first,last-first,names[i]))
			return true;
	return false;
}

static inline bool install_protected_partition_install_type_matches(
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	static const char*const types[]={
		"20117f86-e985-4357-b9ee-374bc1d8487d",
		"24d0d418-d31d-4d8d-ac2c-4d4305188450",
		"4b7a15d6-322c-42ac-8110-88b7da0c5d77",
		"6d286a7f-9f1e-46b3-acf4-96a0591fe66f",
		"e5b0f3f7-6606-43da-bce1-84dc0a239ddd",
		"d504d6db-fa92-4853-b59e-c7f292e2ea19",
		"400ffdcd-22e0-47e7-9a23-f16ed9382388",
		"9f234b5b-0efb-4313-8e4c-0af1f605536b",
		"77036cd4-03d5-42bb-8ed1-37e5a88baa34",
		"c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
		"bc13c2ff-59e6-4262-a352-b275fd6f7172",
	};
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE];
	if(!install_protected_partition_guid_format(type_guid,text))return false;
	for(size_t i=0;i<sizeof(types)/sizeof(*types);i++)
		if(install_protected_partition_name_equal(text,
			INSTALL_PARTITION_GUID_TEXT_SIZE-1U,types[i]))
			return true;
	return false;
}

static inline int install_protected_partition_slot(const char *label,
	size_t label_length
){
	if(!label||label_length<3U||label[label_length-2U]!='_')return -1;
	if(label[label_length-1U]=='a'||label[label_length-1U]=='A')return 0;
	if(label[label_length-1U]=='b'||label[label_length-1U]=='B')return 1;
	return -1;
}

static inline install_partition_class install_protected_partition_classify(
	const char *label,size_t label_length,
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	if(install_protected_partition_name_matches(label,label_length))
		return INSTALL_PARTITION_ALWAYS_DENY;
	if(install_protected_partition_install_name_matches(label,label_length))
		return INSTALL_PARTITION_INSTALL_TARGET;
	if(type_guid){
		if(install_protected_partition_type_matches(type_guid))
			return INSTALL_PARTITION_ALWAYS_DENY;
		if(install_protected_partition_install_type_matches(type_guid))
			return INSTALL_PARTITION_INSTALL_TARGET;
	}
	return INSTALL_PARTITION_NORMAL;
}

static inline bool install_protected_partition_authorized(const char *label,
	size_t label_length,const install_partition_authorization *authorization
){
	int slot;
	if(!authorization||!authorization->verified||!label)return false;
	slot=install_protected_partition_slot(label,label_length);
	if(slot>=0&&(authorization->active_slot<0||
		authorization->active_slot==slot))return false;
	for(size_t i=0;i<authorization->allow_label_count;i++)
		if(authorization->allow_labels&&authorization->allow_labels[i]&&
			install_protected_partition_name_equal(label,label_length,
				authorization->allow_labels[i]))return true;
	return false;
}

#endif
