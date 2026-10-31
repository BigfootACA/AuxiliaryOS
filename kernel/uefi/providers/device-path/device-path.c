// SPDX-License-Identifier: LGPL-3.0-or-later
#include"device-path-private.h"
#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_from_text.h>

typedef struct device_path_state{uintn_t utilities,to_text,from_text,stubs;}device_path_state;
static const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
static const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
static const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;

static bool utf16_equal(const char16*text,const char16*name){
	while(*name&&*text==*name)text++,name++;
	return!*name&&!*text;
}

static bool utf16_starts(const char16*text,const char16*name){
	while(*name&&*text==*name)text++,name++;
	return!*name;
}

static const char16*utf16_find(const char16*text,char16 value){
	for(;*text;text++)if(*text==value)return text;
	return NULL;
}

static bool parse_hex(const char16*text,const char16*end,uint32_t*value){
	uint32_t result=0;
	if(text==end)return false;
	for(;text<end;text++){
		uint32_t digit;
		if(*text>=L'0'&&*text<=L'9')digit=*text-L'0';
		else if(*text>=L'a'&&*text<=L'f')digit=*text-L'a'+10;
		else if(*text>=L'A'&&*text<=L'F')digit=*text-L'A'+10;
		else return false;
		if(result>UINT32_MAX/16)return false;
		result=result*16+digit;
	}
	*value=result;
	return true;
}

static bool parse_number(const char16*text,const char16*end,uint32_t*value){
	bool hex=text+1<end&&text[0]==L'0'&&(text[1]==L'x'||text[1]==L'X');
	if(hex)text+=2;
	if(hex)return parse_hex(text,end,value);
	uint32_t result=0;
	if(text==end)return false;
	for(;text<end;text++){
		if(*text<L'0'||*text>L'9'||result>(UINT32_MAX-(*text-L'0'))/10)return false;
		result=result*10+*text-L'0';
	}
	*value=result;
	return true;
}

static void destroy(efi_domain*domain,void*data){
	device_path_state*state=data;
	if(state->utilities)efi_protocol_remove_handle(domain,state->utilities);
	if(state->to_text)efi_protocol_remove_handle(domain,state->to_text);
	if(state->from_text)efi_protocol_remove_handle(domain,state->from_text);
	if(state->utilities)(void)efi_domain_free_owned(domain,state->utilities,1);
	if(state->to_text)(void)efi_domain_free_owned(domain,state->to_text,1);
	if(state->from_text)(void)efi_domain_free_owned(domain,state->from_text,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static uintn_t path_size(const uint8_t*path,size_t limit,size_t*length,bool*multiple){
	size_t offset=0;
	bool found=false;
	*length=0;
	if(multiple)*multiple=false;
	while(offset<limit){
		efi_device_path_protocol node;
		if(limit-offset<sizeof(node))return 0;
		memcpy(&node,path+offset,sizeof(node));
		if(node.length<sizeof(node)||node.length>limit-offset)return 0;
		offset+=node.length;
		if(node.type==DEVICE_PATH_TYPE_END&&node.sub_type==DEVICE_PATH_SUB_TYPE_END){
			if(!found)return offset;
			*length=offset;
			return offset;
		}
		if(node.type==DEVICE_PATH_TYPE_END&&node.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END){
			if(multiple)*multiple=true;
			found=true;
		}
	}
	return 0;
}

static uintn_t allocate_result(efi_domain*domain,const void*data,size_t size){
	uintn_t address=0;
	if(efi_domain_allocate_pool(domain,efi_loader_data,size,&address)!=EFI_SUCCESS)return 0;
	if(mm_copy_to_user(domain->mm,address,data,size)){efi_domain_free_pool(domain,address);return 0;}
	return address;
}

static uintn_t duplicate_path(efi_domain*domain,const uint8_t*path,size_t limit){
	size_t size;bool unused;
	if(!path_size(path,limit,&size,&unused))return 0;
	return allocate_result(domain,path,size);
}

static uintn_t append_path(efi_domain*domain,const uint8_t*left,size_t left_limit,const uint8_t*right,size_t right_limit){
	size_t left_size,right_size;bool left_multiple,right_multiple;
	if(!path_size(left,left_limit,&left_size,&left_multiple)||!path_size(right,right_limit,&right_size,&right_multiple))return 0;
	size_t total=left_size+right_size-sizeof(efi_device_path_protocol);
	uint8_t*buffer=malloc(total);
	if(!buffer)return 0;
	memcpy(buffer,left,left_size-sizeof(efi_device_path_protocol));
	memcpy(buffer+left_size-sizeof(efi_device_path_protocol),right,right_size);
	uintn_t result=allocate_result(domain,buffer,total);
	free(buffer);
	return result;
}

static uintn_t append_node(efi_domain*domain,const uint8_t*path,size_t limit,const uint8_t*node,size_t node_limit){
	if(node_limit<sizeof(efi_device_path_protocol))return 0;
	efi_device_path_protocol header;
	memcpy(&header,node,sizeof(header));
	if(header.length!=node_limit||header.type==DEVICE_PATH_TYPE_END)return 0;
	size_t path_bytes;bool path_multiple;
	if(!path_size(path,limit,&path_bytes,&path_multiple))return 0;
	size_t total=path_bytes+node_limit-sizeof(efi_device_path_protocol);
	uint8_t*buffer=malloc(total);
	if(!buffer)return 0;
	memcpy(buffer,path,path_bytes-sizeof(efi_device_path_protocol));
	memcpy(buffer+path_bytes-sizeof(efi_device_path_protocol),node,node_limit);
	memcpy(buffer+total-sizeof(efi_device_path_protocol),path+path_bytes-sizeof(efi_device_path_protocol),sizeof(efi_device_path_protocol));
	uintn_t result=allocate_result(domain,buffer,total);
	free(buffer);
	return result;
}

static uintn_t append_instance(efi_domain*domain,const uint8_t*left,size_t left_limit,const uint8_t*right,size_t right_limit){
	size_t left_size,right_size;bool left_multiple,right_multiple;
	if(!path_size(left,left_limit,&left_size,&left_multiple)||!path_size(right,right_limit,&right_size,&right_multiple))return 0;
	size_t total=left_size+right_size-sizeof(efi_device_path_protocol);
	uint8_t*buffer=malloc(total);
	if(!buffer)return 0;
	memcpy(buffer,left,left_size-sizeof(efi_device_path_protocol));
	uintn_t at=left_size-sizeof(efi_device_path_protocol);
	efi_device_path_protocol instance={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_INSTANCE_END,sizeof(instance)};
	memcpy(buffer+at,&instance,sizeof(instance));
	memcpy(buffer+at+sizeof(instance),right,right_size);
	uintn_t result=allocate_result(domain,buffer,total);
	free(buffer);
	return result;
}

static uintn_t next_instance(efi_domain*domain,uintn_t*address,size_t limit,size_t*size){
	if(!address||!size)return 0;
	const uint8_t*path=(void*)*address;
	size_t offset=0,total;
	bool multiple=false;
	if(!path_size(path,limit,&total,&multiple))return 0;
	while(offset<total){
		efi_device_path_protocol node;
		memcpy(&node,path+offset,sizeof(node));
		if(node.type==DEVICE_PATH_TYPE_END&&node.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END){
			size_t length=offset+node.length;
			*size=length;
			*address=allocate_result(domain,path,length);
			return *address;
		}
		offset+=node.length;
	}
	return 0;
}

static efi_status utilities_invoke(efi_domain*domain,unsigned method,const uint64_t*args){
	if(method>=DEVICE_PATH_UTILITIES_METHOD_COUNT)return EFI_UNSUPPORTED;
	size_t length;
	if(!efi_provider_user_range(domain->mm,args[1],sizeof(uint8_t),VM_READ))return EFI_INVALID_PARAMETER;
	if(!path_size((const uint8_t*)args[1],EFI_PATH_MAX_BYTES,&length,NULL))return EFI_INVALID_PARAMETER;
	uintn_t result=0;
	switch(method){
		case 0:return length;
		case 1:result=duplicate_path(domain,(void*)args[1],EFI_PATH_MAX_BYTES);break;
		case 2:result=append_path(domain,(void*)args[1],EFI_PATH_MAX_BYTES,(void*)args[2],EFI_PATH_MAX_BYTES);break;
		case 3:result=append_node(domain,(void*)args[1],EFI_PATH_MAX_BYTES,(void*)args[2],((efi_device_path_protocol*)args[2])->length);break;
		case 4:result=append_instance(domain,(void*)args[1],EFI_PATH_MAX_BYTES,(void*)args[2],EFI_PATH_MAX_BYTES);break;
		case 5:result=next_instance(domain,(uintn_t*)args[1],EFI_PATH_MAX_BYTES,(size_t*)args[2]);break;
		case 6:return path_size((void*)args[1],EFI_PATH_MAX_BYTES,&length,NULL)&&length&&(bool)args[2];
		case 7:{uint8_t created[sizeof(efi_device_path_protocol)+2]={args[1],args[2],args[3]};result=allocate_result(domain,created,sizeof(created));break;}
	}
	return result?result:EFI_OUT_OF_RESOURCES;
}

static bool node_text(const uint8_t*node,char16*text,size_t capacity){
	efi_device_path_protocol header;
	memcpy(&header,node,sizeof(header));
	size_t units=0;
	#define APPEND(value) do{const char16*copy=(value);while(*copy){if(units+1>=capacity)return false;text[units++]=*copy++;}}while(0)
	#define HEX(value,zeros) do{uint32_t number=(value);const char16 digits[]=L"0123456789abcdef";unsigned start=units;for(int shift=28;shift>=0;shift-=4){if(units+1>=capacity)return false;text[units++]=(char16)digits[(number>>shift)&15];}if(!zeros){while(start+1<units&&text[start]==L'0')start++;if(start>units){start=units;}}else{}}while(0)
	if(header.type==DEVICE_PATH_TYPE_END){
		if(header.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END)APPEND(L",");
		else if(header.sub_type==DEVICE_PATH_SUB_TYPE_END)APPEND(L"End");
		else APPEND(L"End,");
		goto finish;
	}
	if(header.type==DEVICE_PATH_TYPE_HARDWARE_DEVICE&&header.sub_type==1&&header.length==sizeof(header)+2){
		uint16_t device,function;
		memcpy(&device,node+sizeof(header),2);
		memcpy(&function,node+sizeof(header)+2,2);
		APPEND(L"Pci(0x");HEX(device,false);APPEND(L",0x");HEX(function,false);APPEND(L")");
		goto finish;
	}
	APPEND(L"Path(0x");HEX(header.type,true);APPEND(L",0x");HEX(header.sub_type,true);APPEND(L")");
finish:
	text[units]=0;
	#undef APPEND
	#undef HEX
	return true;
}

static uintn_t text_node(efi_domain*domain,const uint8_t*node,size_t limit){
	efi_device_path_protocol header;
	if(limit<sizeof(header)||!efi_provider_user_range(domain->mm,(uintn_t)node,limit,VM_READ))return 0;
	memcpy(&header,node,sizeof(header));
	if(header.length<sizeof(header)||header.length>limit)return 0;
	char16 text[128];
	if(!node_text(node,text,ARRAY_SIZE(text)))return 0;
	return allocate_result(domain,text,(wcslen(text)+1)*sizeof(char16));
}

static uintn_t to_text(efi_domain*domain,const uint8_t*path,size_t limit){
	size_t size;bool multiple;
	if(!path_size(path,limit,&size,&multiple))return 0;
	char16 text[256];
	size_t units=0,offset=0;
	while(offset<size){
		efi_device_path_protocol header;
		memcpy(&header,path+offset,sizeof(header));
		char16 node[64];
		if(!node_text(path+offset,node,ARRAY_SIZE(node))||wcslen(node)>=ARRAY_SIZE(text)-units)return 0;
		if(units&&node[0]!=L',')text[units++]=L'/';
		units+=wcslen(node);
		memcpy(text+units-wcslen(node),node,wcslen(node)*sizeof(char16));
		offset+=header.length;
	}
	text[units]=0;
	return allocate_result(domain,text,(units+1)*sizeof(char16));
}

static uintn_t text_to_node(efi_domain*domain,const char16*text,size_t limit){
	if(!text||!limit||!efi_provider_user_range(domain->mm,(uintn_t)text,limit*sizeof(char16),VM_READ))return 0;
	size_t units=0;
	while(units<limit&&text[units])units++;
	if(units==limit)return 0;
	const char16*open=utf16_find(text,L'(');
	if(!open||open!=text+(utf16_equal(text,L"Pci")?3:0))return 0;
	const char16*close=utf16_find(open+1,L')');
	if(!close||close[1])return 0;
	uint32_t first=0,second=0;
	if(utf16_starts(text,L"Pci")){
		const char16*comma=utf16_find(open+1,L',');
		if(!comma||!parse_number(open+1,comma,&first)||!parse_number(comma+1,close,&second))return 0;
		uint8_t node[sizeof(efi_device_path_protocol)+2];
		efi_device_path_protocol header={DEVICE_PATH_TYPE_HARDWARE_DEVICE,1,sizeof(node)};
		memcpy(node,&header,sizeof(header));
		memcpy(node+sizeof(header),&first,2);
		memcpy(node+sizeof(header)+2,&second,2);
		return allocate_result(domain,node,sizeof(node));
	}
	return 0;
}

static uintn_t text_to_path(efi_domain*domain,const char16*text,size_t limit){
	if(!text||!limit)return 0;
	const char16*separator=text;
	size_t units=0;
	while(units<limit&&text[units])units++;
	if(units==limit)return 0;
	uint8_t nodes[1024];
	size_t total=0;
	while(separator){
		const char16*end=utf16_find(separator,L'/');
		size_t node_units=end?end-separator:units-(separator-text);
		uintn_t node=text_to_node(domain,separator,node_units);
		if(!node)return 0;
		efi_device_path_protocol header;
		mm_copy_from_user(domain->mm,&header,node,sizeof(header));
		if(total+header.length+sizeof(header)>sizeof(nodes)){efi_domain_free_pool(domain,node);return 0;}
		mm_copy_from_user(domain->mm,nodes+total,node,header.length);
		efi_domain_free_pool(domain,node);
		total+=header.length;
		separator=end?end+1:NULL;
	}
	if(!total)return 0;
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(nodes+total,&end,sizeof(end));
	total+=sizeof(end);
	return allocate_result(domain,nodes,total);
}

static unsigned provider_argument_count(unsigned method){
	switch(method){
		case 2:case 3:case 4:case 5:return 3;
		case 7:return 4;
		case 8:case 9:return 3;
		case 10:case 11:return 1;
		default:return 2;
	}
}

static efi_status provider_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)data;
	if(method<DEVICE_PATH_UTILITIES_METHOD_COUNT)return utilities_invoke(domain,method,args);
	if(method==8)return text_node(domain,(void*)args[1],EFI_PATH_MAX_BYTES);
	if(method==9)return to_text(domain,(void*)args[1],EFI_PATH_MAX_BYTES);
	if(method==10)return text_to_node(domain,(void*)args[1],EFI_PATH_MAX_BYTES/sizeof(char16));
	if(method==11)return text_to_path(domain,(void*)args[1],EFI_PATH_MAX_BYTES/sizeof(char16));
	return EFI_UNSUPPORTED;
}

static int create(efi_domain*domain,void**data){
	device_path_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*data=state;
	efi_status status=efi_provider_stubs_create(
		domain,EFI_PROVIDER_DEVICE_PATH_UTILITIES,
		DEVICE_PATH_UTILITIES_METHOD_COUNT+DEVICE_PATH_TO_TEXT_METHOD_COUNT+DEVICE_PATH_FROM_TEXT_METHOD_COUNT,
		&state->stubs
	);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->utilities);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->to_text);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->from_text);
	if(status!=EFI_SUCCESS)goto fail;
	efi_device_path_utilities_protocol utilities={0};
	efi_device_path_to_text_protocol to_text={0};
	efi_device_path_from_text_protocol from_text={0};
	utilities.get_device_path_size=(void*)(state->stubs+0*EFI_PROVIDER_STUB_SIZE);
	utilities.duplicate_device_path=(void*)(state->stubs+1*EFI_PROVIDER_STUB_SIZE);
	utilities.append_device_path=(void*)(state->stubs+2*EFI_PROVIDER_STUB_SIZE);
	utilities.append_device_node=(void*)(state->stubs+3*EFI_PROVIDER_STUB_SIZE);
	utilities.append_device_path_instance=(void*)(state->stubs+4*EFI_PROVIDER_STUB_SIZE);
	utilities.get_next_device_path_instance=(void*)(state->stubs+5*EFI_PROVIDER_STUB_SIZE);
	utilities.is_device_path_multi_instance=(void*)(state->stubs+6*EFI_PROVIDER_STUB_SIZE);
	utilities.create_device_node=(void*)(state->stubs+7*EFI_PROVIDER_STUB_SIZE);
	to_text.convert_device_node_to_text=(void*)(state->stubs+8*EFI_PROVIDER_STUB_SIZE);
	to_text.convert_device_path_to_text=(void*)(state->stubs+9*EFI_PROVIDER_STUB_SIZE);
	from_text.convert_text_to_device_node=(void*)(state->stubs+10*EFI_PROVIDER_STUB_SIZE);
	from_text.convert_text_to_device_path=(void*)(state->stubs+11*EFI_PROVIDER_STUB_SIZE);
	if(mm_copy_to_user(domain->mm,state->utilities,&utilities,sizeof(utilities))||
		mm_copy_to_user(domain->mm,state->to_text,&to_text,sizeof(to_text))||
		mm_copy_to_user(domain->mm,state->from_text,&from_text,sizeof(from_text)))goto fail;
	efi_protocol_binding bindings[]={{utilities_guid,state->utilities},{to_text_guid,state->to_text},{from_text_guid,state->from_text}};
	if(efi_protocol_install_many(domain,&state->utilities,bindings,3,false,false,NULL,NULL)!=EFI_SUCCESS)goto fail;
	return 0;
fail:
	destroy(domain,state);
	*data=NULL;
	return EIO;
}

static const efi_provider_ops device_path_provider={
	.type=EFI_PROVIDER_DEVICE_PATH_UTILITIES,.create=create,.destroy=destroy,
	.argument_count=provider_argument_count,.invoke=provider_invoke,
};
REGISTER_EFI_PROVIDER(device_path_provider);
