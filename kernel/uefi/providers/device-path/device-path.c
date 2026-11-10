// SPDX-License-Identifier: LGPL-3.0-or-later
#include"device-path-private.h"
#include"../call-private.h"
#include"../../execution/execution-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_from_text.h>

typedef struct device_path_state{uintn_t utilities,to_text,from_text,stubs;}device_path_state;
typedef struct text_buffer{char16*data;size_t units,capacity;efi_status error;}text_buffer;
static const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
static const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
static const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;

static bool path_size(const uint8_t*path,size_t limit,size_t*length,bool*multiple){
	size_t size=0;
	bool multi=false;
	if(!path||efi_path_validate(path,limit,&size,&multi))return false;
	*length=size;
	if(multiple)*multiple=multi;
	return true;
}

static uintn_t allocate_result(efi_domain*domain,const void*data,size_t size,efi_status*status){
	uintn_t address=0;
	if(!size){*status=EFI_INVALID_PARAMETER;return 0;}
	*status=efi_domain_allocate_pool(domain,efi_bs_data,size,&address);
	if(*status!=EFI_SUCCESS)return 0;
	if(mm_copy_to_user(domain->mm,address,data,size)){
		efi_domain_free_pool(domain,address);
		*status=EFI_INVALID_PARAMETER;
		return 0;
	}
	return address;
}

static bool read_path(efi_domain*domain,uintn_t address,uint8_t**path,size_t*size,efi_status*status){
	*path=NULL;
	*size=0;
	if(!address)return true;
	efi_status read=efi_protocol_read_path(domain,address,(void**)path,size);
	if(read!=EFI_SUCCESS)*status=read;
	return read==EFI_SUCCESS;
}

static uint8_t*read_node(efi_domain*domain,uintn_t address,size_t*length,efi_status*status){
	efi_device_path_protocol header;
	if(!address||!efi_provider_user_range(domain->mm,address,sizeof(header),VM_READ)||
		mm_copy_from_user(domain->mm,&header,address,sizeof(header))||
		header.length<sizeof(header))return NULL;
	if(!efi_provider_user_range(domain->mm,address,header.length,VM_READ))return NULL;
	uint8_t*node=malloc(header.length);
	if(!node){*status=EFI_OUT_OF_RESOURCES;return NULL;}
	if(mm_copy_from_user(domain->mm,node,address,header.length)){
		free(node);
		return NULL;
	}
	if(efi_path_validate_node(node,header.length)){
		free(node);
		return NULL;
	}
	*length=header.length;
	return node;
}

static char16*read_text(efi_domain*domain,uintn_t address,size_t*units,efi_status*status){
	size_t maximum=EFI_PATH_MAX_BYTES/sizeof(char16),count=0;
	char16*buffer=malloc(EFI_PATH_MAX_BYTES);
	if(!buffer){*status=EFI_OUT_OF_RESOURCES;return NULL;}
	if(!address)goto fail;
	if(address>UINTN_MAX-(maximum-1)*sizeof(char16))goto fail;
	while(count<maximum){
		char16 value;
		if(mm_copy_from_user(domain->mm,&value,address+count*sizeof(value),sizeof(value)))goto fail;
		if(!value)break;
		buffer[count++]=value;
	}
	if(count==maximum)goto fail;
	buffer[count]=0;
	*units=count;
	return buffer;
fail:
	free(buffer);
	return NULL;
}

static bool text_reserve(text_buffer*b,size_t extra){
	size_t required=b->units+extra+1;
	if(required<=b->capacity)return true;
	if(required>EFI_PATH_MAX_BYTES/sizeof(char16)){b->error=EFI_INVALID_PARAMETER;return false;}
	size_t capacity=MAX(required,b->capacity?b->capacity*2:64);
	capacity=MIN(capacity,EFI_PATH_MAX_BYTES/sizeof(char16));
	char16*data=realloc(b->data,capacity*sizeof(*data));
	if(!data){b->error=EFI_OUT_OF_RESOURCES;return false;}
	b->data=data;
	b->capacity=capacity;
	return true;
}

static bool text_units(text_buffer*b,const char16*text,size_t units){
	if(!text_reserve(b,units))return false;
	memcpy(b->data+b->units,text,units*sizeof(*text));
	b->units+=units;
	b->data[b->units]=0;
	return true;
}

static bool text_value(text_buffer*b,const char16*text){
	return text_units(b,text,wcslen(text));
}

static bool text_character(text_buffer*b,char16 value){
	return text_units(b,&value,1);
}

static bool text_hex(text_buffer*b,uint32_t value,unsigned width){
	char16 digits[8];
	unsigned count=0;
	if(width){
		for(unsigned i=0;i<width&&i<ARRAY_SIZE(digits);i++){
			unsigned digit=(value>>((width-1-i)*4))&15;
			digits[count++]=(char16)(digit<10?L'0'+digit:L'a'+digit-10);
		}
	}else{
		for(int shift=28;shift>=0;shift-=4){
			unsigned digit=(value>>shift)&15;
			if(!count&&!digit&&shift)continue;
			digits[count++]=(char16)(digit<10?L'0'+digit:L'a'+digit-10);
		}
		if(!count)digits[count++]=L'0';
	}
	return text_units(b,digits,count);
}

static bool text_decimal(text_buffer*b,uint32_t value){
	char16 digits[10];
	unsigned count=0;
	do{
		digits[count++]=(char16)(L'0'+value%10);
		value/=10;
	}while(value);
	for(unsigned i=0;i<count/2;i++){
		char16 swap=digits[i];
		digits[i]=digits[count-1-i];
		digits[count-1-i]=swap;
	}
	return text_units(b,digits,count);
}

static bool node_text(text_buffer*b,const uint8_t*node,size_t length){
	efi_device_path_protocol header;
	if(length<sizeof(header))return false;
	memcpy(&header,node,sizeof(header));
	if(header.length<sizeof(header)||header.length>length)return false;
	if(header.type==DEVICE_PATH_TYPE_END){
		if(header.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END)return text_value(b,L",");
		if(header.sub_type==DEVICE_PATH_SUB_TYPE_END)return text_value(b,L"End");
	}
	if(header.type==DEVICE_PATH_TYPE_HARDWARE_DEVICE&&header.sub_type==1&&header.length==6){
		uint8_t function=node[4],device=node[5];
		return text_value(b,L"Pci(0x")&&text_hex(b,device,0)&&text_value(b,L",0x")&&
			text_hex(b,function,0)&&text_value(b,L")");
	}
	if(header.type==2&&header.sub_type==1&&header.length==12){
		uint32_t hid,uid;
		memcpy(&hid,node+4,sizeof(hid));
		memcpy(&uid,node+8,sizeof(uid));
		if(hid==0x0a0341d0)return text_value(b,L"PciRoot(0x")&&text_hex(b,uid,0)&&text_character(b,L')');
		return text_value(b,L"Acpi(0x")&&text_hex(b,hid,0)&&text_value(b,L",0x")&&
			text_hex(b,uid,0)&&text_character(b,L')');
	}
	if(header.type==4&&header.sub_type==4)return text_value(b,L"File(")&&
		text_units(b,(const void*)(node+4),(header.length-6)/sizeof(char16))&&text_character(b,L')');
	if(!text_value(b,L"Path(")||!text_decimal(b,header.type)||!text_character(b,L',')||
		!text_decimal(b,header.sub_type))return false;
	for(size_t i=sizeof(header);i<header.length;i++){
		if(i==sizeof(header)&&!text_character(b,L','))return false;
		if(!text_hex(b,node[i],2))return false;
	}
	return text_character(b,L')');
}

static uintn_t path_text(efi_domain*domain,const uint8_t*path,size_t size,efi_status*status){
	text_buffer text={0};
	uintn_t result=0;
	size_t offset=0;
	if(!text_reserve(&text,0)){*status=EFI_OUT_OF_RESOURCES;return 0;}
	text.data[0]=0;
	while(offset+sizeof(efi_device_path_protocol)<=size){
		efi_device_path_protocol header;
		memcpy(&header,path+offset,sizeof(header));
		if(header.type==DEVICE_PATH_TYPE_END&&header.sub_type==DEVICE_PATH_SUB_TYPE_END)break;
		if(text.units&&!(header.type==DEVICE_PATH_TYPE_END&&
			header.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END)&&
			text.data[text.units-1]!=L','&&!text_character(&text,L'/'))goto done;
		if(header.length<sizeof(header)||header.length>size-offset||
			!node_text(&text,path+offset,header.length))goto done;
		offset+=header.length;
	}
	result=allocate_result(domain,text.data,(text.units+1)*sizeof(char16),status);
done:
	if(text.error)*status=text.error;
	free(text.data);
	return result;
}

static bool text_equal(const char16*text,size_t units,const char16*name){
	if(units!=wcslen(name))return false;
	for(size_t i=0;i<units;i++){
		char16 left=text[i],right=name[i];
		if(left>=L'A'&&left<=L'Z')left+=L'a'-L'A';
		if(right>=L'A'&&right<=L'Z')right+=L'a'-L'A';
		if(left!=right)return false;
	}
	return true;
}

static const char16*text_find(const char16*text,const char16*end,char16 value){
	for(;text<end;text++)if(*text==value)return text;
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
		if(*text<L'0'||*text>L'9'||result>(UINT32_MAX-(uint32_t)(*text-L'0'))/10)return false;
		result=result*10+(uint32_t)(*text-L'0');
	}
	*value=result;
	return true;
}

static uintn_t text_to_node(efi_domain*domain,const char16*text,size_t units,efi_status*status){
	const char16*end=text+units;
	const char16*open=text_find(text,end,L'(');
	const char16*close=open?text_find(open+1,end,L')'):NULL;
	if(!open||open==text||!close||close!=end-1)return 0;
	size_t name_units=open-text;
	if(text_equal(text,name_units,L"File")){
		size_t payload=close-open-1;
		if(payload>(UINT16_MAX-6)/sizeof(char16))return 0;
		size_t length=6+payload*sizeof(char16);
		uint8_t*node=calloc(length,1);
		if(!node){*status=EFI_OUT_OF_RESOURCES;return 0;}
		efi_device_path_protocol header={4,4,length};
		memcpy(node,&header,sizeof(header));
		memcpy(node+4,open+1,payload*sizeof(char16));
		uintn_t result=allocate_result(domain,node,length,status);
		free(node);
		return result;
	}
	if(text_equal(text,name_units,L"PciRoot")||text_equal(text,name_units,L"Acpi")){
		uint32_t hid=0x0a0341d0,uid;
		const char16*comma=text_find(open+1,close,L',');
		if(text_equal(text,name_units,L"PciRoot")){
			if(!parse_number(open+1,close,&uid))return 0;
		}else if(!comma||!parse_number(open+1,comma,&hid)||!parse_number(comma+1,close,&uid))return 0;
		uint8_t node[12]={2,1,sizeof(node)};
		memcpy(node+4,&hid,sizeof(hid));
		memcpy(node+8,&uid,sizeof(uid));
		return allocate_result(domain,node,sizeof(node),status);
	}
	if(text_equal(text,name_units,L"Pci")){
		const char16*comma=text_find(open+1,close,L',');
		uint32_t device,function;
		if(!comma||!parse_number(open+1,comma,&device)||!parse_number(comma+1,close,&function)||
			device>31||function>7)return 0;
		uint8_t node[6]={DEVICE_PATH_TYPE_HARDWARE_DEVICE,1,sizeof(node)};
		node[4]=(uint8_t)function;
		node[5]=(uint8_t)device;
		return allocate_result(domain,node,sizeof(node),status);
	}
	if(!text_equal(text,name_units,L"Path")){*status=EFI_UNSUPPORTED;return 0;}
	const char16*first=text_find(open+1,close,L',');
	if(!first)return 0;
	const char16*second=text_find(first+1,close,L',');
	uint32_t type,sub_type;
	if(!parse_number(open+1,first,&type)||!parse_number(first+1,second?second:close,&sub_type)||
		type>UINT8_MAX||sub_type>UINT8_MAX)return 0;
	size_t payload=second?close-(second+1):0;
	if(payload%2||sizeof(efi_device_path_protocol)+payload/2>UINT16_MAX)return 0;
	size_t length=sizeof(efi_device_path_protocol)+payload/2;
	uint8_t*node=malloc(length);
	if(!node){*status=EFI_OUT_OF_RESOURCES;return 0;}
	efi_device_path_protocol header={
		.type=(uint8_t)type,.sub_type=(uint8_t)sub_type,.length=(uint16_t)length
	};
	memcpy(node,&header,sizeof(header));
	for(size_t i=0;i<payload/2;i++){
		uint32_t byte;
		if(!parse_hex(second+1+i*2,second+1+i*2+2,&byte)){
			free(node);
			return 0;
		}
		node[sizeof(header)+i]=(uint8_t)byte;
	}
	uintn_t result=efi_path_validate_node(node,length)?0:allocate_result(domain,node,length,status);
	free(node);
	return result;
}

static bool bytes_reserve(uint8_t**data,size_t*capacity,size_t required,efi_status*status){
	if(required<=*capacity)return true;
	size_t next=MAX(required,*capacity?*capacity*2:64);
	if(required>EFI_PATH_MAX_BYTES){*status=EFI_INVALID_PARAMETER;return false;}
	next=MIN(next,(size_t)EFI_PATH_MAX_BYTES);
	uint8_t*grown=realloc(*data,next);
	if(!grown){*status=EFI_OUT_OF_RESOURCES;return false;}
	*data=grown;
	*capacity=next;
	return true;
}

static uintn_t text_to_path(efi_domain*domain,const char16*text,size_t units,efi_status*status){
	uint8_t*data=NULL;
	size_t total=0,capacity=0;
	bool have=false,pending_instance=false;
	uintn_t result=0;
	size_t offset=0;
	while(offset<units){
		if(text[offset]==L','){
			if(!have||pending_instance)goto done;
			efi_device_path_protocol instance={
				DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_INSTANCE_END,sizeof(instance)
			};
			if(!bytes_reserve(&data,&capacity,total+sizeof(instance),status))goto done;
			memcpy(data+total,&instance,sizeof(instance));
			total+=sizeof(instance);
			pending_instance=true;
			offset++;
			continue;
		}
		const char16*close=text_find(text+offset,text+units,L')');
		if(!close)goto done;
		size_t node_units=close-(text+offset)+1;
		uintn_t node=text_to_node(domain,text+offset,node_units,status);
		if(!node)goto done;
		*status=EFI_INVALID_PARAMETER;
		efi_device_path_protocol header;
		if(mm_copy_from_user(domain->mm,&header,node,sizeof(header))){
			efi_domain_free_pool(domain,node);
			goto done;
		}
		if(header.length<sizeof(header)||!bytes_reserve(&data,&capacity,total+header.length,status)){
			efi_domain_free_pool(domain,node);
			goto done;
		}
		if(mm_copy_from_user(domain->mm,data+total,node,header.length)){
			efi_domain_free_pool(domain,node);
			goto done;
		}
		efi_domain_free_pool(domain,node);
		total+=header.length;
		have=true;
		pending_instance=false;
		offset+=node_units;
		if(offset==units)break;
		if(text[offset]==L'/')offset++;
		else if(text[offset]!=L',')goto done;
		if(offset==units)goto done;
	}
	if(!have||pending_instance)goto done;
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	if(!bytes_reserve(&data,&capacity,total+sizeof(end),status))goto done;
	memcpy(data+total,&end,sizeof(end));
	total+=sizeof(end);
	size_t validated;
	if(efi_path_validate(data,total,&validated,NULL)||validated!=total)goto done;
	result=allocate_result(domain,data,total,status);
done:
	free(data);
	return result;
}

static uintn_t append_path(efi_domain*domain,const uint8_t*left,size_t left_limit,const uint8_t*right,size_t right_limit,efi_status*status){
	size_t left_size,right_size;
	if(!left){
		if(right&&path_size(right,right_limit,&right_size,NULL))return allocate_result(domain,right,right_size,status);
		efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
		return right?0:allocate_result(domain,&end,sizeof(end),status);
	}
	if(!right)return path_size(left,left_limit,&left_size,NULL)?allocate_result(domain,left,left_size,status):0;
	if(!path_size(left,left_limit,&left_size,NULL)||!path_size(right,right_limit,&right_size,NULL))return 0;
	size_t total=left_size+right_size-sizeof(efi_device_path_protocol);
	if(total>EFI_PATH_MAX_BYTES)return 0;
	uint8_t*buffer=malloc(total);
	if(!buffer){*status=EFI_OUT_OF_RESOURCES;return 0;}
	memcpy(buffer,left,left_size-sizeof(efi_device_path_protocol));
	memcpy(buffer+left_size-sizeof(efi_device_path_protocol),right,right_size);
	uintn_t result=allocate_result(domain,buffer,total,status);
	free(buffer);
	return result;
}

static uintn_t append_node(efi_domain*domain,const uint8_t*path,size_t limit,const uint8_t*node,size_t node_size,efi_status*status){
	if(!node){
		if(path){
			size_t size;
			return path_size(path,limit,&size,NULL)?allocate_result(domain,path,size,status):0;
		}
		efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
		return allocate_result(domain,&end,sizeof(end),status);
	}
	efi_device_path_protocol header;
	if(node_size<sizeof(header))return 0;
	memcpy(&header,node,sizeof(header));
	if(header.length!=node_size||header.type==DEVICE_PATH_TYPE_END)return 0;
	size_t path_size_value=0;
	if(path&&!path_size(path,limit,&path_size_value,NULL))return 0;
	size_t total=(path?path_size_value:sizeof(efi_device_path_protocol))+node_size;
	if(total>EFI_PATH_MAX_BYTES)return 0;
	uint8_t*buffer=malloc(total);
	if(!buffer){*status=EFI_OUT_OF_RESOURCES;return 0;}
	size_t end=0;
	if(path){
		memcpy(buffer,path,path_size_value-sizeof(efi_device_path_protocol));
		end=path_size_value-sizeof(efi_device_path_protocol);
	}
	memcpy(buffer+end,node,node_size);
	efi_device_path_protocol terminator={
		DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(terminator)
	};
	memcpy(buffer+end+node_size,&terminator,sizeof(terminator));
	uintn_t result=allocate_result(domain,buffer,total,status);
	free(buffer);
	return result;
}

static uintn_t append_instance(efi_domain*domain,const uint8_t*left,size_t left_limit,const uint8_t*right,size_t right_limit,efi_status*status){
	size_t left_size,right_size;
	if(!left){
		return right&&path_size(right,right_limit,&right_size,NULL)?allocate_result(domain,right,right_size,status):0;
	}
	if(!right||!path_size(left,left_limit,&left_size,NULL)||!path_size(right,right_limit,&right_size,NULL))return 0;
	size_t total=left_size+right_size;
	if(total>EFI_PATH_MAX_BYTES)return 0;
	uint8_t*buffer=malloc(total);
	if(!buffer){*status=EFI_OUT_OF_RESOURCES;return 0;}
	memcpy(buffer,left,left_size);
	efi_device_path_protocol instance={
		DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_INSTANCE_END,sizeof(instance)
	};
	memcpy(buffer+left_size-sizeof(instance),&instance,sizeof(instance));
	memcpy(buffer+left_size,right,right_size);
	uintn_t result=allocate_result(domain,buffer,total,status);
	free(buffer);
	return result;
}

static bool write_uintn(efi_domain*domain,uintn_t address,uintn_t value){
	return !mm_copy_to_user(domain->mm,address,&value,sizeof(value));
}

static uintn_t next_instance(efi_domain*domain,uintn_t instance_address,uintn_t size_address,efi_status*status){
	mm_struct*mm=domain->mm;
	uintn_t current=0,result=0,size=0,next=0;
	bool complete=false;
	if(!efi_provider_user_range(mm,instance_address,sizeof(uintn_t),VM_READ|VM_WRITE)||
		!efi_provider_user_range(mm,size_address,sizeof(uintn_t),VM_WRITE))return 0;
	if(mm_copy_from_user(mm,&current,instance_address,sizeof(current)))return 0;
	if(current){
		uint8_t*path=NULL;
		size_t path_length=0;
		if(!read_path(domain,current,&path,&path_length,status))return 0;
		size_t offset=0;
		while(offset+sizeof(efi_device_path_protocol)<=path_length){
			efi_device_path_protocol header;
			memcpy(&header,path+offset,sizeof(header));
			if(header.length<sizeof(header)||header.length>path_length-offset)break;
			if(header.type==DEVICE_PATH_TYPE_END){
				size=offset+header.length;
				next=header.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END?current+size:0;
				uint8_t*copy=malloc(size);
				if(copy){
					memcpy(copy,path,size);
					efi_device_path_protocol end={
						DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)
					};
					memcpy(copy+offset,&end,sizeof(end));
					result=allocate_result(domain,copy,size,status);
					free(copy);
				}else *status=EFI_OUT_OF_RESOURCES;
				complete=true;
				break;
			}
			offset+=header.length;
		}
		free(path);
		if(!complete)return 0;
		if(!result)return 0;
	}
	if(!write_uintn(domain,size_address,size)||!write_uintn(domain,instance_address,next)){
		if(result)efi_domain_free_pool(domain,result);
		*status=EFI_INVALID_PARAMETER;
		return 0;
	}
	*status=EFI_SUCCESS;
	return result;
}

static uintn_t utilities_invoke(efi_domain*domain,unsigned method,const uint64_t*args,efi_status*status){
	uint8_t*first=NULL,*second=NULL;
	size_t first_size=0,second_size=0;
	uintn_t result=0;
	if(method==0){
		if(!read_path(domain,args[0],&first,&first_size,status))return 0;
		*status=EFI_SUCCESS;
		result=first_size;
		free(first);
		return result;
	}
	if(method==1){
		if(!read_path(domain,args[0],&first,&first_size,status)||!first)return 0;
		result=allocate_result(domain,first,first_size,status);
		free(first);
		return result;
	}
	if(method==2){
		if(!read_path(domain,args[0],&first,&first_size,status)||
			!read_path(domain,args[1],&second,&second_size,status)){
			free(first);
			return 0;
		}
		result=append_path(domain,first,first_size,second,second_size,status);
		free(first);
		free(second);
		return result;
	}
	if(method==3){
		if(!read_path(domain,args[0],&first,&first_size,status))return 0;
		if(args[1]&&!(second=read_node(domain,args[1],&second_size,status))){
			free(first);
			return 0;
		}
		result=append_node(domain,first,first_size,second,second_size,status);
		free(first);
		free(second);
		return result;
	}
	if(method==4){
		if(!read_path(domain,args[0],&first,&first_size,status)||
			!read_path(domain,args[1],&second,&second_size,status)){
			free(first);
			return 0;
		}
		result=append_instance(domain,first,first_size,second,second_size,status);
		free(first);
		free(second);
		return result;
	}
	if(method==5)return next_instance(domain,args[0],args[1],status);
	if(method==6){
		bool multiple=false;
		if(!read_path(domain,args[0],&first,&first_size,status))return 0;
		result=first&&path_size(first,first_size,&first_size,&multiple)&&multiple;
		*status=EFI_SUCCESS;
		free(first);
		return result;
	}
	if(method==7){
		uint16_t length=(uint16_t)args[2];
		if(args[0]>UINT8_MAX||args[1]>UINT8_MAX||args[2]>UINT16_MAX)return 0;
		if(length<sizeof(efi_device_path_protocol))return 0;
		uint8_t*node=calloc(length,1);
		if(!node){*status=EFI_OUT_OF_RESOURCES;return 0;}
		efi_device_path_protocol header={
			.type=(uint8_t)args[0],.sub_type=(uint8_t)args[1],.length=length
		};
		memcpy(node,&header,sizeof(header));
		result=efi_path_validate_node(node,length)?0:allocate_result(domain,node,length,status);
		free(node);
		return result;
	}
	return 0;
}

static uintn_t text_node_output(efi_domain*domain,uintn_t address,efi_status*status){
	size_t length=0;
	uint8_t*node=read_node(domain,address,&length,status);
	if(!node)return 0;
	text_buffer text={0};
	uintn_t result=0;
	if(text_reserve(&text,0)&&node_text(&text,node,length))
		result=allocate_result(domain,text.data,(text.units+1)*sizeof(char16),status);
	if(text.error)*status=text.error;
	free(text.data);
	free(node);
	return result;
}

static uintn_t path_text_output(efi_domain*domain,uintn_t address,efi_status*status){
	uint8_t*path=NULL;
	size_t size=0;
	if(!read_path(domain,address,&path,&size,status)||!path)return 0;
	uintn_t result=path_text(domain,path,size,status);
	free(path);
	return result;
}

static uintn_t text_node_input(efi_domain*domain,uintn_t address,efi_status*status){
	size_t units=0;
	char16*text=read_text(domain,address,&units,status);
	if(!text)return 0;
	uintn_t result=text_to_node(domain,text,units,status);
	free(text);
	return result;
}

static uintn_t text_path_input(efi_domain*domain,uintn_t address,efi_status*status){
	size_t units=0;
	char16*text=read_text(domain,address,&units,status);
	if(!text)return 0;
	uintn_t result=text_to_path(domain,text,units,status);
	free(text);
	return result;
}

static unsigned provider_argument_count(unsigned method){
	static const uint8_t counts[]={1,1,2,2,2,2,1,3,3,3,1,1};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

efi_status efi_device_path_call(efi_domain*domain,unsigned method,const uint64_t*args,uintn_t*result){
	if(result)*result=0;
	if(!domain||!args||!result)return EFI_INVALID_PARAMETER;
	if(!provider_argument_count(method))return EFI_UNSUPPORTED;
	if(!efi_event_live(domain))return EFI_NOT_READY;
	efi_status status=EFI_INVALID_PARAMETER;
	uintn_t value=0;
	if(method<DEVICE_PATH_UTILITIES_METHOD_COUNT)value=utilities_invoke(domain,method,args,&status);
	else if(method==8)value=text_node_output(domain,args[0],&status);
	else if(method==9)value=path_text_output(domain,args[0],&status);
	else if(method==10)value=text_node_input(domain,args[0],&status);
	else if(method==11)value=text_path_input(domain,args[0],&status);
	if(status==EFI_SUCCESS)*result=value;
	return status;
}

efi_status efi_device_path_invoke_result(efi_domain*domain,unsigned method,const uint64_t*args,uintn_t*result){
	if(result)*result=0;
	if(!domain||!args||!result)return EFI_INVALID_PARAMETER;
	efi_provider_instance*instance=efi_provider_call_get(domain,EFI_PROVIDER_DEVICE_PATH_UTILITIES,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
	efi_status status=efi_device_path_call(domain,method,args,result);
	efi_provider_call_put(domain,instance);
	return status;
}

static efi_status provider_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)data;
	uintn_t result=0;
	return efi_device_path_call(domain,method,args,&result);
}

static void destroy(efi_domain*domain,void*data);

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
	efi_protocol_binding bindings[]={
		{utilities_guid,state->utilities},{to_text_guid,state->to_text},{from_text_guid,state->from_text}
	};
	if(efi_protocol_install_many(domain,&state->utilities,bindings,3,false,false,NULL,NULL)!=EFI_SUCCESS)goto fail;
	return 0;
fail:
	destroy(domain,state);
	*data=NULL;
	return EIO;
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

static const efi_provider_ops device_path_provider={
	.type=EFI_PROVIDER_DEVICE_PATH_UTILITIES,.create=create,.destroy=destroy,
	.argument_count=provider_argument_count,.invoke=provider_invoke,
};
REGISTER_EFI_PROVIDER(device_path_provider);
