/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ifr-private.h"

void efi_hii_ifr_free(efi_hii_ifr*ifr){
	while(ifr->sets){
		container_val(set,list_first(ifr->sets),efi_hii_ifr_set,node);
		list_obj_strip(&ifr->sets,&set->node);
		while(set->stores){
			container_val(store,list_first(set->stores),efi_hii_ifr_store,node);
			list_obj_strip(&set->stores,&store->node);
			free(store->name);
			free(store);
		}
		while(set->forms){
			container_val(form,list_first(set->forms),efi_hii_ifr_form,node);
			list_obj_strip(&set->forms,&form->node);
			free(form);
		}
		free(set);
	}
	memzero(ifr,sizeof(*ifr));
}

efi_hii_ifr_store*efi_hii_ifr_store_find(const efi_hii_ifr_set*set,efi_varstore_id id){
	for(list*l=list_first(set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		if(store->id==id)return store;
	}
	return NULL;
}

static bool charge(efi_hii_ifr*ifr,size_t size){
	if(size>EFI_HII_IFR_METADATA_LIMIT-ifr->metadata)return false;
	ifr->metadata+=size;
	return true;
}

static efi_status store_parse(efi_hii_ifr*ifr,efi_hii_ifr_set*set,const uint8_t*bytes,size_t size){
	if(!set)return EFI_INVALID_PARAMETER;
	efi_hii_ifr_store value={0};
	size_t name=0;
	switch(bytes[0]){
		case EFI_IFR_VARSTORE_OP:{
			efi_ifr_varstore header;
			if(size<sizeof(header)+2)return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_BUFFER;
			value.id=header.id;
			memcpy(&value.guid,header.guid,sizeof(value.guid));
			value.size=header.size;
			name=sizeof(header);
			break;
		}
		case EFI_IFR_VARSTORE_EFI_OP:{
			efi_ifr_varstore_efi header;
			if(size<sizeof(header)+2)return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_EFI;
			value.id=header.id;
			value.guid=header.guid;
			value.size=header.size;
			value.attributes=header.attributes;
			if(value.attributes&~UINT32_C(0xff)||!(value.attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS)||
				((value.attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&!(value.attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS)))return EFI_INVALID_PARAMETER;
			name=sizeof(header);
			break;
		}
		case EFI_IFR_VARSTORE_NAME_VALUE_OP:{
			efi_ifr_varstore_name_value header;
			if(size!=sizeof(header))return EFI_INVALID_PARAMETER;
			memcpy(&header,bytes,sizeof(header));
			value.kind=EFI_HII_VARSTORE_NAME_VALUE;
			value.id=header.id;
			value.guid=header.guid;
			break;
		}
		default:return EFI_INVALID_PARAMETER;
	}
	if(!value.id||efi_hii_ifr_store_find(set,value.id)||(name&&!value.size))return EFI_INVALID_PARAMETER;
	if(name){
		if(bytes[size-1])return EFI_INVALID_PARAMETER;
		for(size_t i=name;i<size-1;i++)if(bytes[i]<0x20||bytes[i]>0x7e)return EFI_INVALID_PARAMETER;
		if(!charge(ifr,(size-name)*sizeof(char16)))return EFI_OUT_OF_RESOURCES;
		value.name=calloc(size-name,sizeof(char16));
		if(!value.name)return EFI_OUT_OF_RESOURCES;
		for(size_t i=name;i<size-1;i++)value.name[i-name]=bytes[i];
	}
	if(!charge(ifr,sizeof(value))){
		free(value.name);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_hii_ifr_store*store=malloc(sizeof(*store));
	if(!store){
		free(value.name);
		return EFI_OUT_OF_RESOURCES;
	}
	*store=value;
	list_obj_add(&set->stores,&store->node);
	return EFI_SUCCESS;
}

static efi_status stream_parse(efi_hii_ifr*ifr,const uint8_t*bytes,size_t size){
	efi_hii_ifr_set*active=NULL,*parents[EFI_HII_IFR_SCOPE_LIMIT];
	unsigned depth=0;
	for(size_t at=sizeof(efi_hii_package_header);at<size;){
		if(size-at<sizeof(efi_ifr_op_header))return EFI_INVALID_PARAMETER;
		efi_ifr_op_header header;
		memcpy(&header,bytes+at,sizeof(header));
		if(header.length<sizeof(header)||header.length>size-at)return EFI_INVALID_PARAMETER;
		if(++ifr->opcodes>EFI_HII_IFR_OPCODE_LIMIT)return EFI_OUT_OF_RESOURCES;
		if(header.opcode==EFI_IFR_END_OP){
			if(header.scope||header.length!=sizeof(header)||!depth)return EFI_INVALID_PARAMETER;
			active=parents[--depth];
			at+=header.length;
			continue;
		}
		efi_hii_ifr_set*previous=active;
		efi_status status=EFI_SUCCESS;
		switch(header.opcode){
			case EFI_IFR_FORM_SET_OP:{
				if(active||!header.scope||header.length<sizeof(efi_ifr_form_set))return EFI_INVALID_PARAMETER;
				efi_ifr_form_set value;
				memcpy(&value,bytes+at,sizeof(value));
				unsigned count=value.flags&3;
				if(value.flags&~3U||header.length!=sizeof(value)+count*sizeof(efi_guid))return EFI_INVALID_PARAMETER;
				for(list*l=list_first(ifr->sets);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_set,node);
					if(!memcmp(&other->guid,&value.guid,sizeof(value.guid)))return EFI_INVALID_PARAMETER;
				}
				if(!charge(ifr,sizeof(*active)))return EFI_OUT_OF_RESOURCES;
				active=zalloc(sizeof(*active));
				if(!active)return EFI_OUT_OF_RESOURCES;
				memcpy(&active->guid,value.guid,sizeof(active->guid));
				active->title=value.title;
				active->help=value.help;
				active->class_count=count;
				memcpy(active->classes,bytes+at+sizeof(value),count*sizeof(efi_guid));
				list_obj_add(&ifr->sets,&active->node);
				break;
			}
			case EFI_IFR_FORM_OP:{
				if(!active||!header.scope||header.length!=sizeof(efi_ifr_form))return EFI_INVALID_PARAMETER;
				efi_ifr_form value;
				memcpy(&value,bytes+at,sizeof(value));
				if(!value.id)return EFI_INVALID_PARAMETER;
				for(list*l=list_first(active->forms);l;l=list_next(l)){
					container_val(other,l,efi_hii_ifr_form,node);
					if(other->id==value.id)return EFI_INVALID_PARAMETER;
				}
				if(!charge(ifr,sizeof(efi_hii_ifr_form)))return EFI_OUT_OF_RESOURCES;
				efi_hii_ifr_form*form=zalloc(sizeof(*form));
				if(!form)return EFI_OUT_OF_RESOURCES;
				form->id=value.id;
				form->title=value.title;
				list_obj_add(&active->forms,&form->node);
				break;
			}
			case EFI_IFR_VARSTORE_OP:case EFI_IFR_VARSTORE_EFI_OP:case EFI_IFR_VARSTORE_NAME_VALUE_OP:
				if(header.scope)return EFI_INVALID_PARAMETER;
				status=store_parse(ifr,active,bytes+at,header.length);
				break;
			default:break;
		}
		if(status!=EFI_SUCCESS)return status;
		if(header.scope){
			if(depth==EFI_HII_IFR_SCOPE_LIMIT)return EFI_OUT_OF_RESOURCES;
			parents[depth++]=previous;
		}
		at+=header.length;
	}
	return depth?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

efi_status efi_hii_ifr_parse(const uint8_t*bytes,size_t size,efi_hii_ifr*ifr){
	if(!bytes||!ifr)return EFI_INVALID_PARAMETER;
	memzero(ifr,sizeof(*ifr));
	size_t checked=0;
	if(!efi_hii_package_list_valid(bytes,size,&checked)||checked!=size)return EFI_INVALID_PARAMETER;
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)!=EFI_HII_PACKAGE_FORMS)continue;
		efi_status status=stream_parse(ifr,bytes+at,efi_hii_package_size(bytes+at));
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
