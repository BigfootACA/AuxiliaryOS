#include"boot-item.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static int item_put(ipcbus_value*map,const char*key,ipcbus_value*value){
	int result;
	if(!value)return -(errno=EINVAL);
	result=ipcbus_value_set(map,key,value);
	return result?-(errno=result):0;
}

static int put_text(ipcbus_value*map,const char*key,const char*text){
	return item_put(map,key,ipcbus_value_string(text));
}

static int put_bool(ipcbus_value*map,const char*key,bool value){
	return item_put(map,key,ipcbus_value_bool(value));
}

static int put_region(ipcbus_value*map,const char*key,const boot_config_memory_region*region){
	ipcbus_value*value=ipcbus_value_map();
	char base[17],size[17];
	if(!value)return -(errno=ENOMEM);
	snprintf(base,sizeof(base),"%016llx",(unsigned long long)region->base);
	snprintf(size,sizeof(size),"%016llx",(unsigned long long)region->size);
	if(put_text(value,"base",base)<0||put_text(value,"size",size)<0){
		ipcbus_value_free(value);
		return -errno;
	}
	return item_put(map,key,value);
}

static int put_paths(ipcbus_value*map,const char*key,
	const char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX],size_t count
){
	ipcbus_value*value=ipcbus_value_map();
	char index[4];
	if(!value)return -(errno=ENOMEM);
	for(size_t at=0;at<count;at++){
		snprintf(index,sizeof(index),"%u",(unsigned)at);
		if(put_text(value,index,paths[at])<0){
			ipcbus_value_free(value);
			return -errno;
		}
	}
	return item_put(map,key,value);
}

static int encode_linux(ipcbus_value*extra,const boot_config_linux_data*data){
	if(put_text(extra,"abootimg",data->abootimg)<0||
	   put_text(extra,"kernel",data->kernel)<0||
	   put_paths(extra,"initrd",data->initrd,data->initrd_count)<0||
	   put_paths(extra,"dtbo",data->dtbo,data->dtbo_count)<0||
	   put_text(extra,"dtb",data->dtb)<0||put_text(extra,"cmdline",data->cmdline)<0||
	   put_region(extra,"framebuffer",&data->framebuffer)<0||
	   put_region(extra,"memory",&data->memory)<0||
	   put_bool(extra,"use_efi",data->use_efi)<0||
	   put_bool(extra,"skip_dtb",data->skip_dtb)<0||
	   put_bool(extra,"skip_dtbo",data->skip_dtbo)<0||
	   put_bool(extra,"skip_initrd",data->skip_initrd)<0||
	   put_bool(extra,"skip_efi_memory_map",data->skip_efi_memory_map)<0||
	   put_bool(extra,"skip_kernel_fdt_memory",data->skip_kernel_fdt_memory)<0||
	   put_bool(extra,"skip_kernel_fdt_cmdline",data->skip_kernel_fdt_cmdline)<0||
	   put_bool(extra,"match_kernel_fdt_model",data->match_kernel_fdt_model)<0||
	   put_bool(extra,"ignore_dtbo_error",data->ignore_dtbo_error)<0||
	   put_bool(extra,"update_framebuffer",data->update_framebuffer)<0||
	   put_bool(extra,"load_custom_addresses",data->load_custom_addresses)<0||
	   put_region(extra,"load_address",&data->load_address)<0||
	   put_region(extra,"kernel_address",&data->kernel_address)<0||
	   put_region(extra,"initrd_address",&data->initrd_address)<0||
	   put_region(extra,"dtb_address",&data->dtb_address)<0)return -errno;
	return 0;
}

ipcbus_value*boot_item_encode(const boot_item*item){
	ipcbus_value*value=NULL,*extra=NULL;
	int result=0;
	if(boot_item_validate(item)<0)return NULL;
	if(!(value=ipcbus_value_map())||!(extra=ipcbus_value_map())){
		errno=ENOMEM;
		goto fail;
	}
	if(put_text(value,"id",item->id)<0||put_text(value,"name",item->name)<0||
	   put_text(value,"description",item->description)<0||
	   put_text(value,"icon",item->icon)<0||put_text(value,"parent",item->parent)<0||
	   put_bool(value,"enabled",item->enabled)<0||put_bool(value,"shown",item->shown)<0||
	   put_bool(value,"persist",item->persist)<0||
	   item_put(value,"mode",ipcbus_value_int(item->mode))<0)goto fail;
	switch(item->mode){
	case BOOT_ITEM_EFI:
		if(put_text(extra,"efi_path",item->extra.efi.path)<0||
		   put_text(extra,"efi_fv_guid",item->extra.efi.firmware_volume_guid)<0||
		   put_text(extra,"options",item->extra.efi.options)<0||
		   put_bool(extra,"options_widechar",item->extra.efi.options_widechar)<0)goto fail;
		break;
	case BOOT_ITEM_LINUX:
		if(encode_linux(extra,&item->extra.linux_data)<0)goto fail;
		break;
	case BOOT_ITEM_UEFI_OPTION:
		result=item_put(extra,"option",ipcbus_value_int(item->extra.uefi_option));
		if(result<0)goto fail;
		break;
	case BOOT_ITEM_FOLDER:break;
	default:errno=EINVAL;goto fail;
	}
	result=item_put(value,"extra",extra);
	extra=NULL;
	if(result<0)goto fail;
	return value;
fail:
	ipcbus_value_free(extra);
	ipcbus_value_free(value);
	return NULL;
}

static int get_text(const ipcbus_value*map,const char*key,char*out,size_t capacity){
	size_t length;
	const char*text=ipcbus_value_as_string(ipcbus_value_get(map,key),&length);
	if(!text||length>=capacity||memchr(text,0,length))return -(errno=EINVAL);
	memcpy(out,text,length);
	out[length]=0;
	return 0;
}

static int get_bool(const ipcbus_value*map,const char*key,bool*out){
	return ipcbus_value_as_bool(ipcbus_value_get(map,key),out)?0:-(errno=EINVAL);
}

static int get_hex(const ipcbus_value*map,const char*key,uint64_t*out){
	size_t length;
	uint64_t value=0;
	const char*text=ipcbus_value_as_string(ipcbus_value_get(map,key),&length);
	if(!text||length!=16U)return -(errno=EINVAL);
	for(size_t index=0;index<length;index++){
		unsigned digit;
		if(text[index]>='0'&&text[index]<='9')digit=(unsigned)(text[index]-'0');
		else if(text[index]>='a'&&text[index]<='f')digit=(unsigned)(text[index]-'a'+10);
		else return -(errno=EINVAL);
		value=(value<<4)|digit;
	}
	*out=value;
	return 0;
}

static int get_region(const ipcbus_value*map,const char*key,boot_config_memory_region*region){
	const ipcbus_value*value=ipcbus_value_get(map,key);
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP||
	   get_hex(value,"base",&region->base)<0||get_hex(value,"size",&region->size)<0)
		return -(errno=EINVAL);
	return 0;
}

static int get_paths(const ipcbus_value*map,const char*key,
	char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX],size_t*count
){
	const ipcbus_value*value=ipcbus_value_get(map,key);
	char index[4];
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP||
	   ipcbus_value_count(value)>BOOT_CONFIG_PATH_COUNT_MAX)return -(errno=EINVAL);
	*count=ipcbus_value_count(value);
	for(size_t at=0;at<*count;at++){
		snprintf(index,sizeof(index),"%u",(unsigned)at);
		if(get_text(value,index,paths[at],sizeof(paths[at]))<0)return -errno;
	}
	return 0;
}

static int decode_linux(boot_config_linux_data*data,const ipcbus_value*extra){
	if(get_text(extra,"abootimg",data->abootimg,sizeof(data->abootimg))<0||
	   get_text(extra,"kernel",data->kernel,sizeof(data->kernel))<0||
	   get_paths(extra,"initrd",data->initrd,&data->initrd_count)<0||
	   get_paths(extra,"dtbo",data->dtbo,&data->dtbo_count)<0||
	   get_text(extra,"dtb",data->dtb,sizeof(data->dtb))<0||
	   get_text(extra,"cmdline",data->cmdline,sizeof(data->cmdline))<0||
	   get_region(extra,"framebuffer",&data->framebuffer)<0||
	   get_region(extra,"memory",&data->memory)<0||
	   get_bool(extra,"use_efi",&data->use_efi)<0||
	   get_bool(extra,"skip_dtb",&data->skip_dtb)<0||
	   get_bool(extra,"skip_dtbo",&data->skip_dtbo)<0||
	   get_bool(extra,"skip_initrd",&data->skip_initrd)<0||
	   get_bool(extra,"skip_efi_memory_map",&data->skip_efi_memory_map)<0||
	   get_bool(extra,"skip_kernel_fdt_memory",&data->skip_kernel_fdt_memory)<0||
	   get_bool(extra,"skip_kernel_fdt_cmdline",&data->skip_kernel_fdt_cmdline)<0||
	   get_bool(extra,"match_kernel_fdt_model",&data->match_kernel_fdt_model)<0||
	   get_bool(extra,"ignore_dtbo_error",&data->ignore_dtbo_error)<0||
	   get_bool(extra,"update_framebuffer",&data->update_framebuffer)<0||
	   get_bool(extra,"load_custom_addresses",&data->load_custom_addresses)<0||
	   get_region(extra,"load_address",&data->load_address)<0||
	   get_region(extra,"kernel_address",&data->kernel_address)<0||
	   get_region(extra,"initrd_address",&data->initrd_address)<0||
	   get_region(extra,"dtb_address",&data->dtb_address)<0)return -errno;
	return 0;
}

int boot_item_decode(boot_item*item,const ipcbus_value*value){
	const ipcbus_value*extra;
	boot_item*parsed;
	int64_t mode,option;
	int result=-EINVAL;
	if(!item||ipcbus_value_type(value)!=IPCBUS_TYPE_MAP)return -(errno=EINVAL);
	if(!(parsed=calloc(1,sizeof(*parsed))))return -(errno=ENOMEM);
	extra=ipcbus_value_get(value,"extra");
	if(ipcbus_value_type(extra)!=IPCBUS_TYPE_MAP||
	   get_text(value,"id",parsed->id,sizeof(parsed->id))<0||
	   get_text(value,"name",parsed->name,sizeof(parsed->name))<0||
	   get_text(value,"description",parsed->description,sizeof(parsed->description))<0||
	   get_text(value,"icon",parsed->icon,sizeof(parsed->icon))<0||
	   get_text(value,"parent",parsed->parent,sizeof(parsed->parent))<0||
	   get_bool(value,"enabled",&parsed->enabled)<0||get_bool(value,"shown",&parsed->shown)<0||
	   get_bool(value,"persist",&parsed->persist)<0||
	   !ipcbus_value_as_int(ipcbus_value_get(value,"mode"),&mode)||
	   mode<BOOT_ITEM_FOLDER||mode>BOOT_ITEM_UEFI_OPTION)goto done;
	parsed->mode=(boot_item_mode)mode;
	switch(parsed->mode){
	case BOOT_ITEM_EFI:
		if(get_text(extra,"efi_path",parsed->extra.efi.path,sizeof(parsed->extra.efi.path))<0||
		   get_text(extra,"efi_fv_guid",parsed->extra.efi.firmware_volume_guid,
			sizeof(parsed->extra.efi.firmware_volume_guid))<0||
		   get_text(extra,"options",parsed->extra.efi.options,sizeof(parsed->extra.efi.options))<0||
		   get_bool(extra,"options_widechar",&parsed->extra.efi.options_widechar)<0)goto done;
		break;
	case BOOT_ITEM_LINUX:if(decode_linux(&parsed->extra.linux_data,extra)<0)goto done;break;
	case BOOT_ITEM_UEFI_OPTION:
		if(!ipcbus_value_as_int(ipcbus_value_get(extra,"option"),&option)||
		   option<0||option>UINT16_MAX)goto done;
		parsed->extra.uefi_option=(uint16_t)option;
		break;
	case BOOT_ITEM_FOLDER:break;
	}
	if(boot_item_validate(parsed)<0)goto done;
	*item=*parsed;
	result=0;
done:
	free(parsed);
	if(result<0)errno=EINVAL;
	return result;
}
