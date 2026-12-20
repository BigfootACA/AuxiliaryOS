/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The privileged side of the EFI API. bootmgrd alone talks to the kernel's
 * EFI variable interface; callers of its methods never need /kernel.
 */
#include"bootmgrd.h"
#include<efi/efi_types.h>
#include<efi/boot-variable.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define EFI_RUNTIMES_PATH "/kernel/efi"
#define EFI_VARIABLES_PATH "/kernel/efi/firmware/variables"
#define EFI_WRITE_NAME_MAX 256U
#define EFI_WRITE_DATA_MAX (64U*1024U)
#define EFI_BATCH_MAX 32U
#define EFI_VARIABLE_CALL_TIMEOUT_MS 1000

/* The boot manager's variables, in their firmware namespace. */
static const uint8_t boot_guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
	0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};

static int efi_result_error(const ipcbus_result*result){
	if(result->status<0)return (int)-result->status;
	return result->status>0?result->status:EIO;
}

static int efi_variable_call_error(int error){
	return error==ENOENT||error==ENOTCONN||error==ETIMEDOUT?EOPNOTSUPP:error;
}

static bool same(const char*text,size_t length,const char*want){
	return length==strlen(want)&&!memcmp(text,want,length);
}

static bool upper_hex_digit(char c){
	return (c>='0'&&c<='9')||(c>='A'&&c<='F');
}

static bool indexed(const char*name,size_t length,const char*prefix){
	size_t base=strlen(prefix);
	if(length!=base+4U||memcmp(name,prefix,base))return false;
	for(size_t i=base;i<length;i++)if(!upper_hex_digit(name[i]))return false;
	return true;
}

static bool indexed_number(const char*name,size_t length,const char*prefix,uint16_t*number){
	size_t base=strlen(prefix);
	unsigned value=0;
	if(length!=base+4U||memcmp(name,prefix,base))return false;
	for(size_t index=base;index<length;index++){
		char digit=name[index];
		value*=16U;
		if(digit>='0'&&digit<='9')value+=(unsigned)(digit-'0');
		else if(digit>='A'&&digit<='F')value+=(unsigned)(digit-'A'+10);
		else return false;
	}
	*number=(uint16_t)value;
	return true;
}

static bool boot_name(const char*name,size_t length){
	return same(name,length,"BootOrder")||same(name,length,"BootCurrent")||
		same(name,length,"BootNext")||same(name,length,"Timeout")||
		indexed(name,length,"Boot");
}

static const char*variable_name(ipcbus_view value,char*buffer,size_t capacity,size_t*length){
	const uint8_t*bytes;
	const char*text;
	size_t size,count;
	if((text=ipcbus_view_string(value,length)))return text;
	bytes=ipcbus_view_blob(value,&size);
	if(!bytes||size<2U||(size%2U)||size/2U>capacity)return NULL;
	count=size/2U-1U;
	if(!count||bytes[count*2U]||bytes[count*2U+1U])return NULL;
	for(size_t index=0;index<count;index++){
		if(!bytes[index*2U]||bytes[index*2U]>0x7f||bytes[index*2U+1U])return NULL;
		buffer[index]=(char)bytes[index*2U];
	}
	buffer[count]=0;
	*length=count;
	return buffer;
}

/* What boot management may change: ordered and numbered boot entries, plus its policy. */
static bool allowed_name(const char*name,size_t length){
	return same(name,length,"BootOrder")||same(name,length,"BootNext")||
		same(name,length,"Timeout")||same(name,length,"DriverOrder")||
		same(name,length,"OsIndications")||
		indexed(name,length,"Boot")||
		indexed(name,length,"Driver");
}

static bool order_valid(const void*data,size_t length){
	const uint16_t*order=data;
	return data&&!(length%sizeof(*order));
}

static bool scalar_valid(const void*data,size_t length){
	return data&&length==2U;
}

static bool payload_valid(const char*name,size_t name_len,const void*data,size_t length){
	if(indexed(name,name_len,"Boot")||indexed(name,name_len,"Driver"))
		return efi_load_option_valid(name,data,length);
	if(same(name,name_len,"BootOrder")||same(name,name_len,"DriverOrder"))
		return order_valid(data,length);
	if(same(name,name_len,"BootNext")||same(name,name_len,"Timeout"))
		return scalar_valid(data,length);
	return same(name,name_len,"OsIndications")&&data&&length==8U;
}

int bootmgrd_efi_check_variable(const ipcbus_message*message,ipcbus_writer*writer){
	static const struct{const char*name;unsigned bit;}keys[]={
		{"Name",1U},{"Guid",2U},{"Attributes",4U},{"Data",8U},
	};
	ipcbus_view value=message->value;
	ipcbus_view data,guid;
	const char*name,*key;
	const void*guid_data,*data_bytes=NULL;
	size_t length,guid_len,data_len=0;
	int64_t attributes;
	bool deleting,append;
	unsigned seen=0;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(value);i++){
		unsigned bit=0;
		key=ipcbus_view_key_at(value,i,&length);
		for(size_t j=0;key&&j<sizeof(keys)/sizeof(*keys);j++)
			if(same(key,length,keys[j].name))bit=keys[j].bit;
		if(!bit||(seen&bit))return -EINVAL;
		seen|=bit;
	}
	if(seen!=15U)return -EINVAL;
	name=ipcbus_view_string(ipcbus_view_get(value,"Name"),&length);
	if(!name||!length||length>=EFI_WRITE_NAME_MAX)return -EINVAL;
	if(((length==8U&&!same(name,length,"BootNext")&&!memcmp(name,"Boot",4)&&!indexed(name,length,"Boot"))||
		(length==10U&&!memcmp(name,"Driver",6)&&!indexed(name,length,"Driver"))))
		return -EINVAL;
	if(!allowed_name(name,length))return -EACCES;
	guid=ipcbus_view_get(value,"Guid");
	guid_data=ipcbus_view_blob(guid,&guid_len);
	if(!guid_data||guid_len!=sizeof(boot_guid))return -EINVAL;
	if(memcmp(guid_data,boot_guid,sizeof(boot_guid)))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(value,"Attributes"),&attributes)||
		attributes<0||(uint64_t)attributes>UINT32_MAX)return -EINVAL;
	if((uint32_t)attributes&~EFI_VARIABLE_ATTRIBUTES_MASK)return -EINVAL;
	if((uint32_t)attributes&EFI_VARIABLE_HARDWARE_ERROR_RECORD)return -EACCES;
	if((uint32_t)attributes&(EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS|
		EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS))return -EACCES;
	append=((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE)!=0;
	data=ipcbus_view_get(value,"Data");
	if(ipcbus_view_type(data)==IPCBUS_TYPE_BLOB)
		data_bytes=ipcbus_view_blob(data,&data_len);
	else if(ipcbus_view_type(data)!=IPCBUS_TYPE_NULL)return -EINVAL;
	if(data_len>EFI_WRITE_DATA_MAX)return -EINVAL;
	if(same(name,length,"BootNext")&&data_len&&data_len!=2U)return -EINVAL;
	if(!attributes&&data_len)return -EINVAL;
	deleting=!data_len&&!append;
	/* The kernel validates append against the merged value under its lock. */
	if(!deleting&&!append&&!payload_valid(name,length,data_bytes,data_len))
		return -EINVAL;
	if(((uint32_t)attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&
	   !((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
	if(!deleting&&!((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
	int policy=efi_boot_variable_policy(name,guid_data,(uint32_t)attributes,data_len);
	if(policy)return policy;
	if(!deleting&&!append&&
		(policy=efi_boot_variable_payload(name,data_bytes,data_len)))return policy;
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,name);
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,guid_data,guid_len);
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,attributes);
	ipcbus_write_key(writer,"Data");
	if(ipcbus_view_type(data)==IPCBUS_TYPE_NULL)ipcbus_write_null(writer);
	else ipcbus_write_blob(writer,data_bytes,data_len);
	ipcbus_write_map_end(writer);
	if(writer->error){
		int r=-writer->error;
		ipcbus_writer_fini(writer);
		return r;
	}
	return 0;
}

/* The menu only needs the boot namespace and never variable payloads. */
int bootmgrd_efi_filter_variables(ipcbus_view source,ipcbus_writer*writer){
	ipcbus_view variables,item;
	int64_t attributes;
	const void*guid;
	const char*name;
	char name_buffer[EFI_WRITE_NAME_MAX];
	size_t guid_len,length;
	int r=0;
	variables=ipcbus_view_get(source,"Variables");
	if(ipcbus_view_type(source)!=IPCBUS_TYPE_MAP||
	   ipcbus_view_type(variables)!=IPCBUS_TYPE_ARRAY){r=-EPROTO;goto done;}
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Variables");
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<ipcbus_view_count(variables);i++){
		item=ipcbus_view_at(variables,i);
		name=variable_name(ipcbus_view_get(item,"Name"),name_buffer,
			sizeof(name_buffer),&length);
		guid=ipcbus_view_blob(ipcbus_view_get(item,"Guid"),&guid_len);
		if(!name||!guid||guid_len!=sizeof(boot_guid)||memcmp(guid,boot_guid,sizeof(boot_guid))||
		   !boot_name(name,length))continue;
		if(!ipcbus_view_int(ipcbus_view_get(item,"Attributes"),&attributes))attributes=0;
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"Name");
		ipcbus_write_string(writer,name);
		ipcbus_write_key(writer,"Guid");
		ipcbus_write_blob(writer,guid,guid_len);
		ipcbus_write_key(writer,"Attributes");
		ipcbus_write_int(writer,attributes);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
	r=writer->error?-writer->error:0;
done:
	return r;
}

/* The kernel's variable database, as bootmgrd reads it before filtering. */
int bootmgrd_efi_variables(int bus,ipcbus_writer*writer){
	ipcbus_result result={0};
	int r;
	ipcbus_set_timeout(bus,EFI_VARIABLE_CALL_TIMEOUT_MS);
	if(ipcbus_call_method(bus,EFI_VARIABLES_PATH,"List",NULL,&result)<0){
		int error=efi_variable_call_error(errno?:EIO);
		ipcbus_set_timeout(bus,0);
		return -error;
	}
	ipcbus_set_timeout(bus,0);
	if(result.status)r=-efi_result_error(&result);
	else{
		ipcbus_write_view(writer,result.value);
		r=writer->error?-writer->error:0;
	}
	ipcbus_result_release(bus,&result);
	return r;
}

/* Runtime addresses stay in bootmgrd; the menu sees only what it can use. */
int bootmgrd_efi_runtimes_at(int bus,const char*path,ipcbus_writer*writer){
	ipcbus_result result={0};
	ipcbus_view item;
	int64_t id,generation,state,execution;
	int r;
	if(ipcbus_read_property(bus,path,"Runtimes",&result)<0)
		return errno?-errno:-EIO;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){r=-EPROTO;goto done;}
	r=0;
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		item=ipcbus_view_at(result.value,i);
		if(!ipcbus_view_int(ipcbus_view_get(item,"id"),&id)||
		   !ipcbus_view_int(ipcbus_view_get(item,"generation"),&generation)||
		   !ipcbus_view_int(ipcbus_view_get(item,"state"),&state)||
		   !ipcbus_view_int(ipcbus_view_get(item,"execution"),&execution)){r=-EPROTO;break;}
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"id");
		ipcbus_write_int(writer,id);
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,generation);
		ipcbus_write_key(writer,"state");
		ipcbus_write_int(writer,state);
		ipcbus_write_key(writer,"execution");
		ipcbus_write_int(writer,execution);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	if(!r&&writer->error)r=-writer->error;
done:
	ipcbus_result_release(bus,&result);
	return r;
}

int bootmgrd_efi_runtimes(int bus,ipcbus_writer*writer){
	return bootmgrd_efi_runtimes_at(bus,EFI_RUNTIMES_PATH,writer);
}

int bootmgrd_efi_set_variable(int bus,ipcbus_writer*writer){
	ipcbus_result result={0};
	int r,error;
	ipcbus_set_timeout(bus,EFI_VARIABLE_CALL_TIMEOUT_MS);
	r=ipcbus_call_method_writer(bus,EFI_VARIABLES_PATH,"Set",writer,&result);
	error=r<0?efi_variable_call_error(errno?:EIO):0;
	ipcbus_set_timeout(bus,0);
	if(r<0)return -error;
	if(result.status){
		r=-efi_result_error(&result);
		ipcbus_result_release(bus,&result);
		return r;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

static ipcbus_view efi_snapshot_find(ipcbus_view snapshot,const char*name);

static int staged_option(ipcbus_view staged,ipcbus_view snapshot,const char*name,bool*found){
	*found=false;
	for(size_t index=ipcbus_view_count(staged);index>0;index--){
		ipcbus_view item=ipcbus_view_at(staged,index-1U);
		const char*item_name;
		const void*data;
		size_t name_len,data_len=0;
		int64_t attributes;
		item_name=ipcbus_view_string(ipcbus_view_get(item,"Name"),&name_len);
		if(!item_name||!same(item_name,name_len,name))continue;
		*found=true;
		data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&data_len);
		if(ipcbus_view_int(ipcbus_view_get(item,"Attributes"),&attributes)&&
		   ((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE)){
			if(!snapshot.at)return -EAGAIN;
			ipcbus_view old=efi_snapshot_find(snapshot,name);
			const uint8_t*old_data=NULL;
			size_t old_len=0;
			uint8_t*combined=NULL;
			if(ipcbus_view_type(old)==IPCBUS_TYPE_MAP)
				old_data=ipcbus_view_blob(ipcbus_view_get(old,"Data"),&old_len);
			if(data_len>EFI_WRITE_DATA_MAX||old_len>EFI_WRITE_DATA_MAX-data_len)
				return -EINVAL;
			if(old_len+data_len){
				if(!(combined=malloc(old_len+data_len)))return -ENOMEM;
				if(old_len)memcpy(combined,old_data,old_len);
				if(data_len)memcpy(combined+old_len,data,data_len);
			}
			bool valid=efi_load_option_valid(name,combined,old_len+data_len);
			free(combined);
			return valid?0:-EINVAL;
		}
		if(!data||!data_len)return -ENOENT;
		return efi_load_option_valid(name,data,data_len)?0:-EINVAL;
	}
	return 0;
}

static int snapshot_option(ipcbus_view snapshot,const char*name){
	ipcbus_view variables=ipcbus_view_get(snapshot,"Variables");
	char buffer[EFI_WRITE_NAME_MAX];
	if(ipcbus_view_type(snapshot)!=IPCBUS_TYPE_MAP||
	   ipcbus_view_type(variables)!=IPCBUS_TYPE_ARRAY)return -EPROTO;
	for(size_t index=0;index<ipcbus_view_count(variables);index++){
		ipcbus_view item=ipcbus_view_at(variables,index);
		const char*item_name;
		const void*guid,*data;
		size_t name_len,guid_len,data_len;
		item_name=variable_name(ipcbus_view_get(item,"Name"),buffer,
			sizeof(buffer),&name_len);
		guid=ipcbus_view_blob(ipcbus_view_get(item,"Guid"),&guid_len);
		if(!item_name||!same(item_name,name_len,name)||!guid||
		   guid_len!=sizeof(boot_guid)||memcmp(guid,boot_guid,sizeof(boot_guid)))continue;
		data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&data_len);
		return data&&efi_load_option_valid(name,data,data_len)?0:-EINVAL;
	}
	return -ENOENT;
}

int bootmgrd_efi_check_references(
	ipcbus_view request,ipcbus_view staged,ipcbus_view snapshot
){
	ipcbus_view value;
	const uint8_t*order;
	const char*name,*prefix;
	size_t name_len,length;
	uint8_t*seen;
	int result=0;
	name=ipcbus_view_string(ipcbus_view_get(request,"Name"),&name_len);
	if(!name)return -EINVAL;
	if(same(name,name_len,"BootOrder")||same(name,name_len,"BootNext"))prefix="Boot";
	else if(same(name,name_len,"DriverOrder"))prefix="Driver";
	else return 0;
	value=ipcbus_view_get(request,"Data");
	order=ipcbus_view_blob(value,&length);
	if(!order||!length)return 0;
	if((length%2U)||length>EFI_WRITE_DATA_MAX||
	   (same(name,name_len,"BootNext")&&length!=2U))return -EINVAL;
	if(!(seen=calloc((UINT16_MAX+1U)/8U,1)))return -ENOMEM;
	for(size_t offset=0;offset<length;offset+=2U){
		char option[16];
		bool found;
		unsigned number=(unsigned)order[offset]|((unsigned)order[offset+1U]<<8);
		if(seen[number/8U]&(1U<<(number%8U)))continue;
		seen[number/8U]|=1U<<(number%8U);
		snprintf(option,sizeof(option),"%s%04X",prefix,number);
		result=staged_option(staged,snapshot,option,&found);
		if(result<0)break;
		if(found)continue;
		result=snapshot_option(snapshot,option);
		if(result<0)break;
	}
	free(seen);
	return result;
}

typedef struct efi_batch_entry{
	ipcbus_writer request;
}efi_batch_entry;

static void efi_batch_free(efi_batch_entry*entries,size_t count){
	if(!entries)return;
	for(size_t index=0;index<count;index++)
		ipcbus_writer_fini(&entries[index].request);
	free(entries);
}

static int efi_batch_prepare(ipcbus_view values,size_t count,efi_batch_entry**entries_ptr
){
	efi_batch_entry*entries;
	if(!count||count>EFI_BATCH_MAX)
		return -(errno=EINVAL);
	entries=calloc(count+2U,sizeof(*entries));
	if(!entries)return -(errno=ENOMEM);
	for(size_t index=0;index<count;index++){
		ipcbus_message message={.value=ipcbus_view_at(values,index)};
		int result=bootmgrd_efi_check_variable(&message,&entries[index].request);
		if(result<0){
			efi_batch_free(entries,count);
			return result;
		}
		for(size_t previous=0;previous<index;previous++){
			ipcbus_view current=ipcbus_view_root(entries[index].request.buf,
				entries[index].request.len,NULL);
			ipcbus_view prior=ipcbus_view_root(entries[previous].request.buf,
				entries[previous].request.len,NULL);
			const char*name,*old_name;
			size_t length,old_length;
			name=ipcbus_view_string(ipcbus_view_get(current,"Name"),&length);
			old_name=ipcbus_view_string(ipcbus_view_get(prior,"Name"),&old_length);
			if(name&&old_name&&length==old_length&&!memcmp(name,old_name,length)){
				efi_batch_free(entries,count);
				return -EEXIST;
			}
		}
	}
	*entries_ptr=entries;
	return 0;
}

static int efi_batch_snapshot(const bootmgrd_ops*ops,int bus,ipcbus_writer*snapshot){
	int result;
	if(!ops||!ops->efi_variables)return -EOPNOTSUPP;
	ipcbus_writer_init(snapshot,NULL,0);
	result=ops->efi_variables(bus,snapshot);
	if(!result&&snapshot->error)result=-snapshot->error;
	if(result<0)ipcbus_writer_fini(snapshot);
	return result;
}

static ipcbus_view efi_snapshot_find(ipcbus_view snapshot,const char*name){
	ipcbus_view variables=ipcbus_view_get(snapshot,"Variables");
	char buffer[EFI_WRITE_NAME_MAX];
	if(ipcbus_view_type(variables)!=IPCBUS_TYPE_ARRAY)return (ipcbus_view){0};
	for(size_t index=0;index<ipcbus_view_count(variables);index++){
		ipcbus_view item=ipcbus_view_at(variables,index);
		const char*item_name;
		const void*guid;
		size_t length,guid_len;
		item_name=variable_name(ipcbus_view_get(item,"Name"),buffer,
			sizeof(buffer),&length);
		guid=ipcbus_view_blob(ipcbus_view_get(item,"Guid"),&guid_len);
		if(item_name&&same(item_name,length,name)&&guid&&
		   guid_len==sizeof(boot_guid)&&!memcmp(guid,boot_guid,sizeof(boot_guid)))
			return item;
	}
	return (ipcbus_view){0};
}

static int efi_request_info(ipcbus_writer*writer,const char**name,
	size_t*length,bool*deleting
){
	ipcbus_view value=ipcbus_view_root(writer->buf,writer->len,NULL);
	ipcbus_view data;
	int64_t attributes;
	const void*bytes;
	size_t size=0;
	bool append=false;
	*name=ipcbus_view_string(ipcbus_view_get(value,"Name"),length);
	if(!*name)return -EPROTO;
	if(ipcbus_view_int(ipcbus_view_get(value,"Attributes"),&attributes)&&
	   ((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE))append=true;
	data=ipcbus_view_get(value,"Data");
	if(ipcbus_view_type(data)==IPCBUS_TYPE_NULL){
		*deleting=!append;
		return 0;
	}
	bytes=ipcbus_view_blob(data,&size);
	if(!bytes)return -EPROTO;
	*deleting=!size&&!append;
	return 0;
}

static int efi_batch_has_delete(efi_batch_entry*entries,size_t count){
	for(size_t index=0;index<count;index++){
		const char*name;
		size_t length;
		bool deleting;
		uint16_t number;
		int result=efi_request_info(&entries[index].request,&name,&length,&deleting);
		if(result<0)return result;
		if(deleting&&(indexed_number(name,length,"Boot",&number)||
		   indexed_number(name,length,"Driver",&number)))return 1;
	}
	return 0;
}

static int efi_order_update(efi_batch_entry*entries,size_t*count,
	const char*order,const uint16_t*removed,size_t removed_count,
	ipcbus_view snapshot,efi_batch_entry*staged
){
	ipcbus_view item=efi_snapshot_find(snapshot,order);
	ipcbus_writer*writer;
	const uint8_t*data,*append_data=NULL;
	uint8_t*replacement=NULL;
	size_t length,append_length=0,offset,new_length=0;
	int64_t attributes;
	bool changed=false;
	int result=0;
	if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP)return 0;
	if(!ipcbus_view_int(ipcbus_view_get(item,"Attributes"),&attributes)||
	   attributes<0||(uint64_t)attributes>UINT32_MAX)return -EPROTO;
	data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&length);
	if(!data||!length)return 0;
	if((length%2U)||length>EFI_WRITE_DATA_MAX)return -EINVAL;
	if(staged){
		ipcbus_view request=ipcbus_view_root(staged->request.buf,staged->request.len,NULL);
		int64_t staged_attributes;
		if(!ipcbus_view_int(ipcbus_view_get(request,"Attributes"),&staged_attributes)||
		   !((uint32_t)staged_attributes&EFI_VARIABLE_APPEND_WRITE))return 0;
		if(staged_attributes<0||(uint64_t)staged_attributes>UINT32_MAX)return -EPROTO;
		if(((uint32_t)staged_attributes&~EFI_VARIABLE_APPEND_WRITE)!=(uint32_t)attributes)
			return -EINVAL;
		attributes=(uint32_t)staged_attributes&~EFI_VARIABLE_APPEND_WRITE;
		append_data=ipcbus_view_blob(ipcbus_view_get(request,"Data"),&append_length);
		if(append_length&&(append_length%2U))return -EINVAL;
		if(append_length>EFI_WRITE_DATA_MAX-length)return -EINVAL;
	}
	if(!(replacement=malloc(length+append_length)))return -ENOMEM;
	memcpy(replacement,data,length);
	if(append_length)memcpy(replacement+length,append_data,append_length);
	for(offset=0;offset<length+append_length;offset+=2U){
		uint16_t number=(uint16_t)replacement[offset]|((uint16_t)replacement[offset+1U]<<8);
		bool drop=false;
		for(size_t index=0;index<removed_count;index++)
			if(removed[index]==number){drop=true;break;}
		if(drop){changed=true;continue;}
		replacement[new_length++]=replacement[offset];
		replacement[new_length++]=replacement[offset+1U];
	}
	if(!changed){free(replacement);return 0;}
	if(staged)ipcbus_writer_fini(&staged->request);
	else{
		if(*count>=EFI_BATCH_MAX){free(replacement);return -E2BIG;}
		staged=&entries[(*count)++];
	}
	writer=&staged->request;
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,order);
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,boot_guid,sizeof(boot_guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,attributes);
	ipcbus_write_key(writer,"Data");
	if(new_length)ipcbus_write_blob(writer,replacement,new_length);
	else ipcbus_write_null(writer);
	ipcbus_write_map_end(writer);
	if(writer->error){
		result=-writer->error;
	}
	free(replacement);
	return result;
}

static int efi_batch_expand_orders(efi_batch_entry*entries,size_t*count,
	ipcbus_view snapshot
){
	uint16_t boot_removed[EFI_BATCH_MAX],driver_removed[EFI_BATCH_MAX];
	size_t boot_count=0,driver_count=0;
	efi_batch_entry*boot_order=NULL,*driver_order=NULL;
	int result;
	for(size_t index=0;index<*count;index++){
		const char*name;
		size_t length;
		bool deleting;
		uint16_t number;
		if((result=efi_request_info(&entries[index].request,&name,&length,&deleting))<0)
			return result;
		if(same(name,length,"BootOrder"))boot_order=&entries[index];
		else if(same(name,length,"DriverOrder"))driver_order=&entries[index];
		if(!deleting)continue;
		if(indexed_number(name,length,"Boot",&number))boot_removed[boot_count++]=number;
		else if(indexed_number(name,length,"Driver",&number))driver_removed[driver_count++]=number;
	}
	if(boot_count)
		result=efi_order_update(entries,count,"BootOrder",boot_removed,boot_count,snapshot,boot_order);
	else result=0;
	if(!result&&driver_count)
		result=efi_order_update(entries,count,"DriverOrder",driver_removed,driver_count,snapshot,driver_order);
	return result;
}

static int efi_restore_variable(
	const bootmgrd_ops*ops,int bus,const char*name,ipcbus_view snapshot
){
	ipcbus_view item=efi_snapshot_find(snapshot,name);
	ipcbus_writer writer;
	const void*guid=boot_guid;
	const void*data=NULL;
	size_t data_len=0,guid_len=sizeof(boot_guid);
	int64_t attributes=0;
	int result;
	if(ipcbus_view_type(item)==IPCBUS_TYPE_MAP){
		if(!ipcbus_view_int(ipcbus_view_get(item,"Attributes"),&attributes)||
		   attributes<0||(uint64_t)attributes>UINT32_MAX)return -EPROTO;
		guid=ipcbus_view_blob(ipcbus_view_get(item,"Guid"),&guid_len);
		if(!guid||guid_len!=sizeof(boot_guid))return -EPROTO;
		data=ipcbus_view_blob(ipcbus_view_get(item,"Data"),&data_len);
		if(!data&&data_len)return -EPROTO;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Name");
	ipcbus_write_string(&writer,name);
	ipcbus_write_key(&writer,"Guid");
	ipcbus_write_blob(&writer,guid,guid_len);
	ipcbus_write_key(&writer,"Attributes");
	ipcbus_write_int(&writer,attributes);
	ipcbus_write_key(&writer,"Data");
	if(ipcbus_view_type(item)==IPCBUS_TYPE_MAP&&data_len)
		ipcbus_write_blob(&writer,data,data_len);
	else ipcbus_write_null(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error)result=-writer.error;
	else result=ops->efi_set_variable(bus,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int efi_batch_apply(const bootmgrd_ops*ops,int bus,
	efi_batch_entry*entries,size_t count,ipcbus_view snapshot
){
	bool rollback_failed=false;
	if(!ops||!ops->efi_set_variable)return -EOPNOTSUPP;
	for(size_t index=0;index<count;index++){
		int result=ops->efi_set_variable(bus,&entries[index].request);
		if(result>=0)continue;
		if(!index)return result;
		for(size_t restore=index;restore>0;restore--){
			ipcbus_view request=ipcbus_view_root(entries[restore-1U].request.buf,
				entries[restore-1U].request.len,NULL);
			const char*name=ipcbus_view_string(ipcbus_view_get(request,"Name"),NULL);
			int restored=name?efi_restore_variable(ops,bus,name,snapshot):-EPROTO;
			if(restored<0)rollback_failed=true;
		}
		return rollback_failed?-ENOTRECOVERABLE:result;
	}
	return 0;
}

int bootmgrd_efi_set_variables_from_view(
	const bootmgrd_ops*ops,int bus,ipcbus_view values
){
	efi_batch_entry*entries=NULL;
	ipcbus_writer snapshot={0};
	ipcbus_view old=(ipcbus_view){0};
	size_t count=ipcbus_view_count(values);
	bool have_snapshot=false;
	bool has_delete=false;
	bool need_snapshot=false;
	int result;
	if(ipcbus_view_type(values)!=IPCBUS_TYPE_ARRAY||!count||count>EFI_BATCH_MAX)
		return -(errno=EINVAL);
	result=efi_batch_prepare(values,count,&entries);
	for(size_t index=0;!result&&index<count;index++){
		ipcbus_view request=ipcbus_view_at(values,index);
		const char*name;
		size_t length;
		int64_t attributes;
		name=ipcbus_view_string(ipcbus_view_get(request,"Name"),&length);
		if(!name){result=-EPROTO;break;}
		if(ipcbus_view_int(ipcbus_view_get(request,"Attributes"),&attributes)&&
		   ((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE))need_snapshot=true;
		if(same(name,length,"BootOrder")||same(name,length,"BootNext")||
		   same(name,length,"DriverOrder"))need_snapshot=true;
	}
	if(!result){
		int deleted=efi_batch_has_delete(entries,count);
		if(deleted<0)result=deleted;
		else has_delete=deleted;
	}
	if(!result&&(count>1||has_delete||need_snapshot)){
		result=efi_batch_snapshot(ops,bus,&snapshot);
		if(!result){
			have_snapshot=true;
			old=ipcbus_view_root(snapshot.buf,snapshot.len,NULL);
		}
	}
	for(size_t index=0;!result&&index<count;index++){
		ipcbus_view request=ipcbus_view_at(values,index);
		const char*name;
		size_t length;
		int64_t attributes;
		name=ipcbus_view_string(ipcbus_view_get(request,"Name"),&length);
		if(indexed(name,length,"Boot")||indexed(name,length,"Driver")){
			bool found;
			if(ipcbus_view_int(ipcbus_view_get(request,"Attributes"),&attributes)&&
			   ((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE))
				result=staged_option(values,old,name,&found);
		}else result=bootmgrd_efi_check_references(request,values,old);
	}
	if(!result&&has_delete)
		result=efi_batch_expand_orders(entries,&count,old);
	if(!result)result=efi_batch_apply(ops,bus,entries,count,old);
	if(have_snapshot)ipcbus_writer_fini(&snapshot);
	efi_batch_free(entries,count);
	return result;
}
