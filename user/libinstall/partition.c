/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<install-partition.h>
#include<errno.h>
#include<string.h>

bool install_partition_name_protected_n(const char *label,size_t label_length){
	return install_protected_partition_name_matches(label,label_length);
}

bool install_partition_name_protected(const char *label){
	return label&&install_protected_partition_name_matches(label,strlen(label));
}

bool install_partition_type_protected(
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	return install_protected_partition_type_matches(type_guid);
}

install_partition_class install_partition_classify(const char *label,
	size_t label_length,const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]
){
	return install_protected_partition_classify(label,label_length,type_guid);
}

int install_partition_guid_format(
	const uint8_t guid[INSTALL_PARTITION_GUID_SIZE],
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE]
){
	if(!guid||!text)return -(errno=EINVAL);
	return install_protected_partition_guid_format(guid,text)?0:-(errno=EINVAL);
}

int install_partition_guid_parse(const char *text,
	uint8_t guid[INSTALL_PARTITION_GUID_SIZE]
){
	if(!text||!guid)return -(errno=EINVAL);
	return install_protected_partition_guid_parse(text,guid)?0:-(errno=EINVAL);
}

int install_partition_check_authorized(const install_partition_identity*identity,
	const install_partition_guid_set*unique_deny,
	const install_partition_authorization*authorization
){
	if(!identity||!identity->label||!identity->label_length||
		!identity->type_guid||(unique_deny&&unique_deny->count&&
		!unique_deny->guids)||(unique_deny&&unique_deny->count>SIZE_MAX/16U))
		return -(errno=EINVAL);
	if(unique_deny&&unique_deny->count&&!identity->unique_guid)
		return -(errno=EINVAL);
	if(!identity->has_parent)return -(errno=EPERM);
	if(identity->unique_guid&&
		install_protected_partition_guid_is_zero(identity->unique_guid))
		return -(errno=EPERM);
	switch(install_protected_partition_classify(identity->label,
		identity->label_length,identity->type_guid)){
	case INSTALL_PARTITION_ALWAYS_DENY:
		return -(errno=EPERM);
	case INSTALL_PARTITION_INSTALL_TARGET:
		if(!install_protected_partition_authorized(identity->label,
			identity->label_length,authorization))return -(errno=EPERM);
		break;
	default:break;
	}
	if(unique_deny)
		for(size_t i=0;i<unique_deny->count;i++){
			if(install_protected_partition_guid_is_zero(
				unique_deny->guids+i*16U))return -(errno=EINVAL);
			if(!memcmp(identity->unique_guid,unique_deny->guids+i*16U,16U))
				return -(errno=EPERM);
		}
	return 0;
}

int install_partition_check(const install_partition_identity*identity,
	const install_partition_guid_set*unique_deny
){
	return install_partition_check_authorized(identity,unique_deny,NULL);
}
