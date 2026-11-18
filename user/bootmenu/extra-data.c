/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-item.h"
#include<errno.h>
#include<stdint.h>
#include<string.h>

int boot_config_memory_region_validate(
	const boot_config_memory_region*region
){
	if(!region||!region->size)return -(errno=EINVAL);
	if(region->base>UINT64_MAX-region->size)return -(errno=EOVERFLOW);
	return 0;
}

static bool guid_text(const char*text){
	static const size_t lengths[5]={8,4,4,4,12};
	size_t position=1;
	if(!text||text[0]!='{')return false;
	for(size_t part=0;part<5;part++){
		if(part){
			if(text[position++]!='-')return false;
		}
		for(size_t digit=0;digit<lengths[part];digit++,position++){
			char c=text[position];
			if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||
			     (c>='A'&&c<='F')))return false;
		}
	}
	return text[position]=='}'&&!text[position+1];
}

static bool text_fits(const char*text,size_t size){
	return text&&strnlen(text,size)<size;
}

int boot_config_efi_data_validate(const boot_config_efi_data*data){
	if(!data)return -(errno=EINVAL);
	if(!text_fits(data->path,sizeof(data->path))||
	   !text_fits(data->firmware_volume_guid,sizeof(data->firmware_volume_guid))||
	   !text_fits(data->options,sizeof(data->options)))
		return -(errno=EOVERFLOW);
	if(data->path[0]&&data->firmware_volume_guid[0])return -(errno=EINVAL);
	if(data->firmware_volume_guid[0]&&!guid_text(data->firmware_volume_guid))
		return -(errno=EINVAL);
	return 0;
}

int boot_config_linux_data_validate(const boot_config_linux_data*data){
	if(!data||data->initrd_count>BOOT_CONFIG_PATH_COUNT_MAX||
	   data->dtbo_count>BOOT_CONFIG_PATH_COUNT_MAX)
		return -(errno=EINVAL);
	const boot_config_memory_region*regions[]={
		&data->framebuffer,&data->memory,&data->load_address,
		&data->kernel_address,&data->initrd_address,&data->dtb_address,
	};
	if(!data->abootimg[0]&&!data->kernel[0])return -(errno=EINVAL);
	if(!text_fits(data->abootimg,sizeof(data->abootimg))||
	   !text_fits(data->kernel,sizeof(data->kernel))||
	   !text_fits(data->dtb,sizeof(data->dtb))||
	   !text_fits(data->cmdline,sizeof(data->cmdline)))
		return -(errno=EOVERFLOW);
	for(size_t index=0;index<data->initrd_count;index++)
		if(!data->initrd[index][0]||
		   !text_fits(data->initrd[index],sizeof(data->initrd[index])))
			return -(errno=EINVAL);
	for(size_t index=0;index<data->dtbo_count;index++)
		if(!data->dtbo[index][0]||
		   !text_fits(data->dtbo[index],sizeof(data->dtbo[index])))
			return -(errno=EINVAL);
	for(size_t index=0;index<sizeof(regions)/sizeof(*regions);index++){
		const boot_config_memory_region*region=regions[index];
		if((region->base||region->size||(index>=2&&data->load_custom_addresses))&&
		   boot_config_memory_region_validate(region)<0)return -errno;
	}
	return 0;
}
