/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The privileged side of the EFI API. bootmgrd alone talks to the kernel's
 * EFI variable interface; callers of its methods never need /kernel.
 */
#include"bootmgrd.h"
#include<efi/efi_types.h>
#include<errno.h>
#include<string.h>

#define EFI_VARIABLES_PATH "/kernel/efi/variables"
#define EFI_WRITE_NAME_MAX 256U
#define EFI_WRITE_DATA_MAX (64U*1024U)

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

static bool hex_digit(char c){
	return (c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f');
}

static bool indexed(const char*name,size_t length,const char*prefix){
	size_t base=strlen(prefix);
	if(length!=base+4U||memcmp(name,prefix,base))return false;
	for(size_t i=base;i<length;i++)if(!hex_digit(name[i]))return false;
	return true;
}

/* What boot management may change: ordered and numbered boot entries, plus its policy. */
static bool allowed_name(const char*name,size_t length){
	return same(name,length,"BootOrder")||same(name,length,"BootNext")||
		same(name,length,"Timeout")||same(name,length,"DriverOrder")||
		same(name,length,"OsIndications")||indexed(name,length,"Boot")||
		indexed(name,length,"Driver");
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
	if(!allowed_name(name,length))return -EACCES;
	guid=ipcbus_view_get(value,"Guid");
	guid_data=ipcbus_view_blob(guid,&guid_len);
	if(!guid_data||guid_len!=sizeof(boot_guid))return -EINVAL;
	if(memcmp(guid_data,boot_guid,sizeof(boot_guid)))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(value,"Attributes"),&attributes)||
	   attributes<0||(uint64_t)attributes>UINT32_MAX)return -EINVAL;
	if((uint32_t)attributes&~EFI_VARIABLE_ATTRIBUTES_MASK)return -EINVAL;
	if((uint32_t)attributes&(EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS|
	   EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS))return -EACCES;
	data=ipcbus_view_get(value,"Data");
	if(ipcbus_view_type(data)==IPCBUS_TYPE_BLOB)
		data_bytes=ipcbus_view_blob(data,&data_len);
	else if(ipcbus_view_type(data)!=IPCBUS_TYPE_NULL)return -EINVAL;
	if(data_len>EFI_WRITE_DATA_MAX)return -EINVAL;
	bool deleting=(!data_len&&!((uint32_t)attributes&EFI_VARIABLE_APPEND_WRITE))||!attributes;
	if(((uint32_t)attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&
	   !((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
	if(!deleting&&!((uint32_t)attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return -EINVAL;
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
	return writer->error?-writer->error:0;
}

int bootmgrd_efi_variables(int bus,ipcbus_writer*writer){
	ipcbus_result result={0};
	int r;
	if(ipcbus_call_method(bus,EFI_VARIABLES_PATH,"List",NULL,&result)<0)
		return errno?-errno:-EIO;
	if(result.status){
		r=-efi_error(&result);
		ipcbus_result_release(bus,&result);
		return r;
	}
	r=ipcbus_write_view(writer,result.value);
	ipcbus_result_release(bus,&result);
	return r<0?-ENOBUFS:0;
}

int bootmgrd_efi_set_variable(int bus,const ipcbus_message*message,ipcbus_writer*writer){
	ipcbus_result result={0};
	int r;
	(void)message;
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
