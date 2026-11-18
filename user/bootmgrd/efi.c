/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The privileged side of the EFI API. bootmgrd alone talks to the kernel's
 * EFI variable interface; callers of its methods never need /kernel.
 */
#include"bootmgrd.h"
#include<efi/efi_types.h>
#include<efi/boot-variable.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define EFI_RUNTIMES_PATH "/kernel/efi"
#define EFI_VARIABLES_PATH "/kernel/efi/firmware/variables"
#define EFI_WRITE_NAME_MAX 256U
#define EFI_WRITE_DATA_MAX (64U*1024U)
#define EFI_LOAD_OPTION_HEADER 6U
#define EFI_LOAD_OPTION_ACTIVE 0x0001U
#define EFI_LOAD_OPTION_FORCE_RECONNECT 0x0002U
#define EFI_LOAD_OPTION_HIDDEN 0x0008U
#define EFI_LOAD_OPTION_CATEGORY 0x1f00U
#define EFI_LOAD_OPTION_MASK 0x1f0bU
#define EFI_LOAD_OPTION_CATEGORY_APP 0x0100U
#define EFI_VARIABLE_ORDER_MAX 32U
#define EFI_BATCH_MAX 32U

/* The boot manager's variables, in their firmware namespace. */
static const uint8_t boot_guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
	0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};

static int efi_error(const ipcbus_result*result){
	if(result->status<0)return (int)-result->status;
	return result->status>0?result->status:EIO;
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

static bool boot_name(const char*name,size_t length){
	return same(name,length,"BootOrder")||same(name,length,"BootCurrent")||
		same(name,length,"BootNext")||same(name,length,"Timeout")||
		indexed(name,length,"Boot");
}

/* What boot management may change: ordered and numbered boot entries, plus its policy. */
static bool allowed_name(const char*name,size_t length){
	return same(name,length,"BootOrder")||same(name,length,"BootNext")||
		same(name,length,"Timeout")||same(name,length,"DriverOrder")||
		same(name,length,"OsIndications")||indexed(name,length,"Boot")||
		indexed(name,length,"Driver");
}

static bool load_option_valid(const void*data,size_t length){
	const uint8_t*bytes=data;
	size_t position,description_end,paths_end;
	uint32_t attributes;
	uint16_t path_length,node_length;
	if(!bytes||length<EFI_LOAD_OPTION_HEADER)return false;
	memcpy(&attributes,bytes,4);
	if(attributes&~EFI_LOAD_OPTION_MASK)return false;
	if((attributes&EFI_LOAD_OPTION_CATEGORY)&&
	   (attributes&EFI_LOAD_OPTION_CATEGORY)!=EFI_LOAD_OPTION_CATEGORY_APP)
		return false;
	memcpy(&path_length,bytes+4,2);
	description_end=0;
	for(position=6;position+2<=length;position+=2)
		if(!bytes[position]&&!bytes[position+1]){
			description_end=position+2;break;
		}
	if(!description_end||description_end+path_length>length)return false;
	paths_end=description_end+path_length;
	for(position=description_end;position<paths_end;){
		if(position+4U>paths_end)return false;
		memcpy(&node_length,bytes+position+2,2);
		if(node_length<4U||node_length>paths_end-position)return false;
		if(bytes[position]==0x7f){
			if(node_length!=4U)return false;
			if(bytes[position+1]==0xff)break;
			if(bytes[position+1]!=0x01)return false;
		}
		position+=node_length;
	}
	return position<paths_end&&position+4U==paths_end;
}

static bool order_valid(const void*data,size_t length){
	const uint16_t*order=data;
	return data&&!(length%sizeof(*order))&&
		length<=EFI_VARIABLE_ORDER_MAX*sizeof(*order);
}

static bool scalar_valid(const void*data,size_t length){
	return data&&length==2U;
}

static bool payload_valid(const char*name,size_t name_len,const void*data,
	size_t length,uint32_t attributes,bool deleting
){
	(void)attributes;
	if(deleting)return true;
	if(indexed(name,name_len,"Boot")||indexed(name,name_len,"Driver"))
		return load_option_valid(data,length);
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
	bool deleting;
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
	if((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE)return -EINVAL;
	data=ipcbus_view_get(value,"Data");
	if(ipcbus_view_type(data)==IPCBUS_TYPE_BLOB)
		data_bytes=ipcbus_view_blob(data,&data_len);
	else if(ipcbus_view_type(data)!=IPCBUS_TYPE_NULL)return -EINVAL;
	if(data_len>EFI_WRITE_DATA_MAX)return -EINVAL;
	if(!attributes&&data_len)return -EINVAL;
	deleting=!data_len;
	if(!payload_valid(name,length,data_bytes,data_len,(uint32_t)attributes,deleting))
		return -EINVAL;
	if(((uint32_t)attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&
	   !((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
	if(!deleting&&!((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
	int policy=efi_boot_variable_policy(name,guid_data,(uint32_t)attributes,data_len);
	if(policy)return policy;
	/* Firmware validates append against the existing value while holding its lock. */
	if(!deleting&&!((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE)&&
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
		name=ipcbus_view_string(ipcbus_view_get(item,"Name"),&length);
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
	if(ipcbus_call_method(bus,EFI_VARIABLES_PATH,"List",NULL,&result)<0)
		return errno?-errno:-EIO;
	if(result.status)r=-efi_error(&result);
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
	int r;
	r=ipcbus_call_method_writer(bus,EFI_VARIABLES_PATH,"Set",writer,&result);
	if(r<0)return errno?-errno:-EIO;
	if(result.status){
		r=-efi_error(&result);
		ipcbus_result_release(bus,&result);
		return r;
	}
	ipcbus_result_release(bus,&result);
	return 0;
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
	entries=calloc(count,sizeof(*entries));
	if(!entries)return -(errno=ENOMEM);
	for(size_t index=0;index<count;index++){
		ipcbus_message message={.value=ipcbus_view_at(values,index)};
		int result=bootmgrd_efi_check_variable(&message,&entries[index].request);
		if(result<0){
			efi_batch_free(entries,count);
			return result;
		}
	}
	*entries_ptr=entries;
	return 0;
}

static int efi_batch_apply(const bootmgrd_ops*ops,int bus,
	efi_batch_entry*entries,size_t count
){
	if(!ops||!ops->efi_set_variable)return -EOPNOTSUPP;
	for(size_t index=0;index<count;index++){
		int result=ops->efi_set_variable(bus,&entries[index].request);
		if(result<0)return index?-ENOTRECOVERABLE:result;
	}
	return 0;
}

int bootmgrd_efi_set_variables_from_view(
	const bootmgrd_ops*ops,int bus,ipcbus_view values
){
	efi_batch_entry*entries=NULL;
	size_t count=ipcbus_view_count(values);
	int result;
	if(ipcbus_view_type(values)!=IPCBUS_TYPE_ARRAY||!count||count>EFI_BATCH_MAX)
		return -(errno=EINVAL);
	result=efi_batch_prepare(values,count,&entries);
	if(!result)result=efi_batch_apply(ops,bus,entries,count);
	efi_batch_free(entries,count);
	return result;
}
