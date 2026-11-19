/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<install-partition.h>
#include<ctype.h>
#include<errno.h>
#include<string.h>

static const char*const protected_names[]={
	"rpmb",
	"persist",
	"modem",
	"modemst1",
	"modemst2",
	"fsg",
	"fsc",
	"keymaster",
	"keymint",
	"gatekeeper",
	"tee",
	"trustzone",
	"tz",
	"tzsc",
	"spuservice",
	"spunvm",
	"abl",
	"xbl",
	"xbl_config",
	"xbl_ramdump",
	"xbl_sc",
	"xbl_sc_logs",
	"aop",
	"aop_config",
	"hyp",
	"devcfg",
	"qupfw",
	"uefisecapp",
	"imagefv",
	"shrm",
	"cpucp",
	"cpucp_dtb",
	"ddr",
	"cdt",
	"secdata",
	"storsec",
	"toolsfv",
	"devinfo",
	"frp",
	"keystore",
	"dsp",
	"boot",
	"init_boot",
	"vendor_boot",
	"dtbo",
	"vbmeta",
	"vbmeta_system",
	"vbmeta_vendor",
	"recovery",
	"bootloader",
	"uefi",
	"super",
	"metadata",
	"pvmfw",
	"soccp_debug",
	"soccp_dcd",
	"pdp",
	"pdp_cdb",
	"mdcompress",
	"connsec",
	"dpm",
	"qweslicstore",
	"qmcs",
};

static const char*const protected_types[]={
	"20117f86-e985-4357-b9ee-374bc1d8487d",
	"24d0d418-d31d-4d8d-ac2c-4d4305188450",
	"4b7a15d6-322c-42ac-8110-88b7da0c5d77",
	"6d286a7f-9f1e-46b3-acf4-96a0591fe66f",
	"e5b0f3f7-6606-43da-bce1-84dc0a239ddd",
	"d504d6db-fa92-4853-b59e-c7f292e2ea19",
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
	"400ffdcd-22e0-47e7-9a23-f16ed9382388",
	"9f234b5b-0efb-4313-8e4c-0af1f605536b",
	"77036cd4-03d5-42bb-8ed1-37e5a88baa34",
	"c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
	"bc13c2ff-59e6-4262-a352-b275fd6f7172",
};

static bool ascii_space(unsigned char c){
	return c==' '||c=='\t'||c=='\r'||c=='\n';
}

static bool name_equal(const char*name,size_t length,const char*value){
	size_t i;
	if(!name||strlen(value)!=length)return false;
	for(i=0;i<length;i++){
		unsigned char left=(unsigned char)name[i];
		unsigned char right=(unsigned char)value[i];
		if(left>='A'&&left<='Z')left=(unsigned char)(left-'A'+'a');
		if(right>='A'&&right<='Z')right=(unsigned char)(right-'A'+'a');
		if(left!=right)return false;
	}
	return true;
}

bool install_partition_name_protected_n(const char *label,size_t label_length){
	size_t first=0,last=label_length;
	if(!label||!label_length)return false;
	while(first<last&&ascii_space((unsigned char)label[first]))first++;
	while(last>first&&ascii_space((unsigned char)label[last-1]))last--;
	if(last>first+2&&label[last-2]=='_'&&
		(label[last-1]=='a'||label[last-1]=='A'||
		 label[last-1]=='b'||label[last-1]=='B'))last-=2;
	for(size_t i=0;i<sizeof(protected_names)/sizeof(*protected_names);i++)
		if(name_equal(label+first,last-first,protected_names[i]))return true;
	return false;
}

bool install_partition_name_protected(const char *label){
	return label&&install_partition_name_protected_n(label,strlen(label));
}

int install_partition_guid_format(
	const uint8_t guid[INSTALL_PARTITION_GUID_SIZE],
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE]
){
	static const char hex[]="0123456789abcdef";
	size_t at=0;
	if(!guid||!text)return -(errno=EINVAL);
#define PUT(_value) do{unsigned value=(_value);text[at++]=hex[(value>>4)&15U];\
	text[at++]=hex[value&15U];}while(0)
	PUT(guid[3]);PUT(guid[2]);PUT(guid[1]);PUT(guid[0]);text[at++]='-';
	PUT(guid[5]);PUT(guid[4]);text[at++]='-';
	PUT(guid[7]);PUT(guid[6]);text[at++]='-';
	PUT(guid[8]);PUT(guid[9]);text[at++]='-';
	for(size_t i=10;i<16;i++)PUT(guid[i]);
#undef PUT
	text[at]=0;
	return 0;
}

static int hex_value(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static int parse_pair(const char*text,uint8_t*out){
	int high=hex_value(text[0]),low=hex_value(text[1]);
	if(high<0||low<0)return -(errno=EINVAL);
	*out=(uint8_t)((high<<4)|low);
	return 0;
}

int install_partition_guid_parse(const char *text,
	uint8_t guid[INSTALL_PARTITION_GUID_SIZE]
){
	size_t length;
	char clean[INSTALL_PARTITION_GUID_TEXT_SIZE];
	if(!text||!guid)return -(errno=EINVAL);
	length=strlen(text);
	if(length==INSTALL_PARTITION_GUID_TEXT_SIZE+1&&text[0]=='{'&&
		text[length-1]=='}')text++,length-=2;
	if(length!=INSTALL_PARTITION_GUID_TEXT_SIZE-1)return -(errno=EINVAL);
	for(size_t i=0;i<length;i++)clean[i]=text[i];
	clean[length]=0;
	if(clean[8]!='-'||clean[13]!='-'||clean[18]!='-'||clean[23]!='-')
		return -(errno=EINVAL);
	if(parse_pair(clean+6,&guid[0])||parse_pair(clean+4,&guid[1])||
		parse_pair(clean+2,&guid[2])||parse_pair(clean+0,&guid[3])||
		parse_pair(clean+11,&guid[4])||parse_pair(clean+9,&guid[5])||
		parse_pair(clean+16,&guid[6])||parse_pair(clean+14,&guid[7])||
		parse_pair(clean+19,&guid[8])||parse_pair(clean+21,&guid[9]))
		return -(errno=EINVAL);
	for(size_t i=0;i<6;i++)
		if(parse_pair(clean+24+i*2,&guid[10+i]))return -(errno=EINVAL);
	return 0;
}

bool install_partition_type_protected(
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE];
	if(!type_guid||install_partition_guid_format(type_guid,text)<0)return true;
	for(size_t i=0;i<sizeof(protected_types)/sizeof(*protected_types);i++)
		if(name_equal(text,strlen(text),protected_types[i]))return true;
	return false;
}

int install_partition_check(const install_partition_identity*identity,
	const install_partition_guid_set*unique_deny
){
	if(!identity||!identity->label||!identity->label_length||
		!identity->type_guid||(unique_deny&&unique_deny->count&&
		!unique_deny->guids))return -(errno=EINVAL);
	if(unique_deny&&unique_deny->count>SIZE_MAX/16U)
		return -(errno=EINVAL);
	if(!identity->has_parent)return -(errno=EPERM);
	if(install_partition_name_protected_n(identity->label,
		identity->label_length)||
		install_partition_type_protected(identity->type_guid))
		return -(errno=EPERM);
	if(unique_deny&&identity->unique_guid)
		for(size_t i=0;i<unique_deny->count;i++)
			if(!memcmp(identity->unique_guid,unique_deny->guids+i*16U,16U))
				return -(errno=EPERM);
	return 0;
}
