/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"string-private.h"
#include<kernel/crypt/crypto.h>
#include<kernel/firmware/efi-variable.h>

static void browser_strings_free(efi_hii_strings*strings){
	for(list*l=list_first(strings->packages);l;l=list_next(l)){
		container_val(package,l,efi_hii_string_package,node);
		for(size_t i=0;i<package->capacity;i++)if(package->entries[i].text)
			crypto_memzero(package->entries[i].text,package->entries[i].allocation);
	}
	efi_hii_strings_free(strings);
}

efi_status efi_hii_browser_string_write(
	efi_hii_database*state,uintn_t handle,efi_string_id*id,const char16*text,size_t capacity
){
	if(!id||!text||!capacity)return EFI_INVALID_PARAMETER;
	size_t units=wcsnlen(text,capacity);
	if(units==capacity)return EFI_INVALID_PARAMETER;
	units++;
	efi_hii_list*record=efi_hii_list_find(state,handle);
	if(!record)return EFI_NOT_FOUND;
	if(record->mutation)return EFI_ACCESS_DENIED;
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse(record->bytes,record->size,&strings);
	uint8_t*bytes=NULL;
	size_t size=0;
	if(status!=EFI_SUCCESS)goto done;
	if(!strings.packages){status=EFI_NOT_FOUND;goto done;}
	unsigned target=*id;
	if(!target){
		if(strings.maximum>=UINT16_MAX){status=EFI_OUT_OF_RESOURCES;goto done;}
		target=strings.maximum+1;
	}else if(target>strings.maximum){status=EFI_NOT_FOUND;goto done;}
	for(list*l=list_first(strings.packages);l;l=list_next(l)){
		container_val(package,l,efi_hii_string_package,node);
		status=efi_hii_string_entries_reserve(package,target);
		if(status!=EFI_SUCCESS)goto done;
		efi_hii_string_entry*entry=&package->entries[target-1];
		char16*copy=malloc(units*sizeof(*copy));
		if(!copy){status=EFI_OUT_OF_RESOURCES;goto done;}
		memcpy(copy,text,units*sizeof(*copy));
		strings.decoded_bytes-=entry->allocation;
		if(!efi_hii_strings_charge(&strings,units*sizeof(*copy))){
			crypto_memzero(copy,units*sizeof(*copy));
			free(copy);
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		if(entry->text)crypto_memzero(entry->text,entry->allocation);
		free(entry->text);
		*entry=(efi_hii_string_entry){.text=copy,.units=units,.allocation=units*sizeof(*copy)};
		package->count=MAX(package->count,target);
	}
	status=efi_hii_strings_serialize(record,&strings,&bytes,&size);
	if(status==EFI_SUCCESS)status=efi_hii_publish_packages(
		NULL,state,record,&bytes,size,NULL,0,EFI_HII_SET_STRING
	);
	if(status==EFI_SUCCESS)*id=target;
done:
	if(bytes){crypto_memzero(bytes,size);free(bytes);}
	browser_strings_free(&strings);
	return status;
}

efi_status efi_hii_browser_string_read(
	efi_hii_database*state,uintn_t handle,efi_string_id id,char16*text,size_t capacity
){
	if(!id||!text||!capacity)return EFI_INVALID_PARAMETER;
	efi_hii_list*record=efi_hii_list_find(state,handle);
	if(!record)return EFI_NOT_FOUND;
	static const efi_guid global={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};
	char language[256];
	uintn_t language_size=sizeof(language);
	efi_status status=efi_variable_get(state->domain,L"PlatformLang",&global,NULL,&language_size,language);
	if(status==EFI_NOT_FOUND)memcpy(language,"en-US",sizeof("en-US"));
	else if(status!=EFI_SUCCESS)return status;
	else if(!language_size||language[language_size-1]||memchr(language,0,language_size-1))
		return EFI_INVALID_LANGUAGE;
	if(!efi_hii_language_valid(language,false))return EFI_INVALID_LANGUAGE;
	efi_hii_strings strings={0};
	status=efi_hii_strings_parse(record->bytes,record->size,&strings);
	if(status==EFI_SUCCESS){
		efi_hii_string_package*package=efi_hii_string_language(&strings,language,true);
		efi_hii_string_entry*entry=package?efi_hii_string_resolve(package,id):NULL;
		if(!entry)status=EFI_NOT_FOUND;
		else if(!entry->units||entry->units>capacity)status=EFI_BUFFER_TOO_SMALL;
		else{
			memzero(text,capacity*sizeof(*text));
			memcpy(text,entry->text,entry->units*sizeof(*text));
		}
	}
	browser_strings_free(&strings);
	return status;
}

static efi_status language_read(efi_hii_database*state,uintn_t address,char**out){
	if(!address)return EFI_INVALID_PARAMETER;
	char*buffer=malloc(EFI_HII_LANGUAGE_LIMIT);
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<EFI_HII_LANGUAGE_LIMIT;i++){
		if(mm_copy_from_user(state->domain->mm,buffer+i,address+i,1))break;
		if(!buffer[i]){
			if(!efi_hii_language_valid(buffer,false))break;
			*out=buffer;
			return EFI_SUCCESS;
		}
	}
	free(buffer);
	return EFI_INVALID_PARAMETER;
}

static efi_status text_read(efi_hii_database*state,uintn_t address,char16**out,size_t*units){
	if(!address)return EFI_INVALID_PARAMETER;
	char16*text=NULL;
	size_t capacity=0;
	for(size_t i=0;i<EFI_HII_STRING_UNIT_LIMIT;i++){
		if(i==capacity){
			size_t next=MIN(EFI_HII_STRING_UNIT_LIMIT,MAX(capacity*2,32));
			char16*expanded=realloc(text,next*sizeof(*text));
			if(!expanded){
				free(text);
				return EFI_OUT_OF_RESOURCES;
			}
			text=expanded;
			capacity=next;
		}
		if(mm_copy_from_user(state->domain->mm,text+i,address+i*sizeof(*text),sizeof(*text)))break;
		if(!efi_hii_character_valid(text[i]))break;
		if(!text[i]){
			*out=text;
			*units=i+1;
			return EFI_SUCCESS;
		}
	}
	free(text);
	return EFI_INVALID_PARAMETER;
}

static efi_status font_read(efi_hii_database*state,uintn_t address,efi_font_info**out,size_t*size){
	efi_font_info header;
	if(mm_copy_from_user(state->domain->mm,&header,address,offsetof(efi_font_info,name)))return EFI_INVALID_PARAMETER;
	char16*name=NULL;
	size_t units=0;
	efi_status status=text_read(state,address+offsetof(efi_font_info,name),&name,&units);
	if(status!=EFI_SUCCESS)return status;
	*size=sizeof(header)+units*sizeof(*name);
	efi_font_info*font=zalloc(*size);
	if(!font){
		free(name);
		return EFI_OUT_OF_RESOURCES;
	}
	font->style=header.style;
	font->size=header.size;
	memcpy(font->name,name,units*sizeof(*name));
	free(name);
	*out=font;
	return EFI_SUCCESS;
}

static efi_status capacity_read(efi_hii_database*state,uintn_t address,uintn_t output,size_t*capacity){
	if(!efi_hii_output(state,address,sizeof(*capacity))||mm_copy_from_user(state->domain->mm,capacity,address,sizeof(*capacity))||
		(*capacity&&!output))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status languages_get(efi_hii_database*state,efi_hii_strings*strings,unsigned method,const uint64_t*args){
	bool secondary=method==EFI_HII_GET_SECONDARY_LANGUAGES;
	uintn_t output=secondary?args[3]:args[2],size_address=secondary?args[4]:args[3];
	size_t capacity=0;
	efi_status status=capacity_read(state,size_address,output,&capacity);
	if(status!=EFI_SUCCESS)return status;
	char*request=NULL,*languages=NULL;
	size_t size=0;
	if(secondary){
		status=language_read(state,args[2],&request);
		if(status!=EFI_SUCCESS)return status;
		efi_hii_string_package*package=efi_hii_string_language(strings,request,false);
		const char*semicolon=package?strchr(package->languages,';'):NULL;
		size_t primary_length=package?(semicolon?(size_t)(semicolon-package->languages):strlen(package->languages)):0;
		bool primary=package&&strlen(request)==primary_length&&!strncasecmp(package->languages,request,primary_length);
		free(request);
		if(!primary)return EFI_INVALID_LANGUAGE;
		languages=strdup(semicolon?semicolon+1:"");
		if(!languages)return EFI_OUT_OF_RESOURCES;
		size=strlen(languages)+1;
	}else{
		for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(package,l,efi_hii_string_package,node);
			size+=strlen(package->languages)+1;
		}
		if(!size)return EFI_NOT_FOUND;
		languages=malloc(size);
		if(!languages)return EFI_OUT_OF_RESOURCES;
		size_t at=0;
		for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(package,l,efi_hii_string_package,node);
			size_t length=strlen(package->languages);
			memcpy(languages+at,package->languages,length);
			at+=length;
			languages[at++]=';';
		}
		languages[size-1]=0;
	}
	if(capacity<size)status=EFI_BUFFER_TOO_SMALL;
	else if(!efi_hii_output(state,output,size)||mm_copy_to_user(state->domain->mm,output,languages,size))status=EFI_INVALID_PARAMETER;
	else status=EFI_SUCCESS;
	if(status!=EFI_INVALID_PARAMETER&&mm_copy_to_user(state->domain->mm,size_address,&size,sizeof(size)))status=EFI_INVALID_PARAMETER;
	free(languages);
	return status;
}

static efi_status string_get(efi_hii_database*state,efi_hii_strings*strings,const uint64_t*args){
	unsigned id=(uint16_t)args[3];
	if(!id)return EFI_INVALID_PARAMETER;
	size_t capacity=0;
	efi_status status=capacity_read(state,args[5],args[4],&capacity);
	if(status!=EFI_SUCCESS)return status;
	if(args[6]&&!efi_hii_output(state,args[6],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	char*language=NULL;
	status=language_read(state,args[1],&language);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_string_package*package=efi_hii_string_language(strings,language,true);
	free(language);
	efi_hii_string_entry*entry=package?efi_hii_string_resolve(package,id):NULL;
	if(!entry){
		for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(other,l,efi_hii_string_package,node);
			if(efi_hii_string_resolve(other,id))return EFI_INVALID_LANGUAGE;
		}
		return EFI_NOT_FOUND;
	}
	size_t size=entry->units*sizeof(char16);
	if(capacity<size){
		if(mm_copy_to_user(state->domain->mm,args[5],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,args[4],size))return EFI_INVALID_PARAMETER;
	uintn_t font=0;
	if(args[6]&&package->fonts[entry->font]){
		size_t font_size=package->font_sizes[entry->font];
		status=efi_domain_allocate_pool(state->domain,efi_bs_data,font_size,&font);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(state->domain->mm,font,package->fonts[entry->font],font_size)){
			(void)efi_domain_free_pool(state->domain,font);
			return EFI_INVALID_PARAMETER;
		}
	}
	if(mm_copy_to_user(state->domain->mm,args[4],entry->text,size)||mm_copy_to_user(state->domain->mm,args[5],&size,sizeof(size))||
		(args[6]&&mm_copy_to_user(state->domain->mm,args[6],&font,sizeof(font)))){
		if(font)(void)efi_domain_free_pool(state->domain,font);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status string_change(efi_provider_call*call,efi_hii_database*state,efi_hii_list*record,efi_hii_strings*strings,unsigned method,const uint64_t*args){
	if(record->mutation)return EFI_ACCESS_DENIED;
	bool adding=method==EFI_HII_NEW_STRING;
	unsigned id=adding?0:(uint16_t)args[2];
	if(!adding&&!id)return EFI_INVALID_PARAMETER;
	if(adding&&!efi_hii_output(state,args[2],sizeof(efi_string_id)))return EFI_INVALID_PARAMETER;
	char*language=NULL;
	char16*text=NULL,*name=NULL;
	efi_font_info*font=NULL;
	uint8_t*bytes=NULL;
	size_t text_units=0,name_units=0,font_size=0,size=0;
	efi_status status=language_read(state,args[3],&language);
	if(status!=EFI_SUCCESS)goto done;
	status=text_read(state,adding?args[5]:args[4],&text,&text_units);
	if(status!=EFI_SUCCESS)goto done;
	uintn_t font_address=adding?args[6]:args[5];
	if(font_address){
		status=font_read(state,font_address,&font,&font_size);
		if(status!=EFI_SUCCESS)goto done;
	}
	efi_hii_string_package*package=efi_hii_string_language(strings,language,false);
	bool created=adding&&!package;
	if(adding&&args[4]){
		status=text_read(state,args[4],&name,&name_units);
		if(status!=EFI_SUCCESS)goto done;
	}
	if(adding){
		size_t maximum=strings->maximum;
		if(created){
			if(!name){
				status=EFI_INVALID_PARAMETER;
				goto done;
			}
			if(maximum>=UINT16_MAX-1){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
			status=efi_hii_strings_create_package(strings,language,name,name_units,++maximum);
			if(status!=EFI_SUCCESS)goto done;
			package=efi_hii_string_language(strings,language,false);
		}else if(!package->language_name&&name){
			if(maximum>=UINT16_MAX-1){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
			status=efi_hii_string_entries_reserve(package,++maximum);
			if(status!=EFI_SUCCESS)goto done;
			package->language_name=maximum;
			if(!efi_hii_strings_charge(strings,name_units*sizeof(char16))){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
			package->entries[maximum-1]=(efi_hii_string_entry){.text=name,.units=name_units,.allocation=name_units*sizeof(char16)};
			name=NULL;
		}
		if(maximum==UINT16_MAX){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		id=maximum+1;
		for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(other,l,efi_hii_string_package,node);
			other->count=id;
		}
	}else if(!package||id>strings->maximum){
		status=EFI_NOT_FOUND;
		goto done;
	}
	status=efi_hii_string_entries_reserve(package,MAX(package->count,id));
	if(status!=EFI_SUCCESS)goto done;
	package->count=MAX(package->count,id);
	efi_hii_string_entry*entry=efi_hii_string_resolve(package,id);
	if(!entry)entry=&package->entries[id-1];
	uint8_t font_id=adding?0:entry->font;
	if(font){
		status=efi_hii_strings_font(state,package,font,font_size,&font_id);
		if(status!=EFI_SUCCESS)goto done;
	}
	strings->decoded_bytes-=entry->allocation;
	if(!efi_hii_strings_charge(strings,text_units*sizeof(char16))){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	free(entry->text);
	*entry=(efi_hii_string_entry){.text=text,.units=text_units,.allocation=text_units*sizeof(char16),.font=font_id};
	text=NULL;
	status=efi_hii_strings_serialize(record,strings,&bytes,&size);
	if(status!=EFI_SUCCESS)goto done;
	const uint8_t*new_package=NULL;
	size_t new_size=0;
	if(created){
		for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
			if(efi_hii_package_type(bytes+at)==EFI_HII_PACKAGE_STRINGS){
				new_package=bytes+at;
				new_size=efi_hii_package_size(new_package);
			}
		}
	}
	if(adding){
		efi_string_id output=id;
		if(mm_copy_to_user(state->domain->mm,args[2],&output,sizeof(output))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=efi_hii_publish_packages(call,state,record,&bytes,size,new_package,new_size,EFI_HII_NEW_STRING);
done:
	free(language);
	free(text);
	free(name);
	free(font);
	free(bytes);
	return status;
}

efi_status efi_hii_string_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	uintn_t handle=method==EFI_HII_GET_STRING?args[2]:args[1];
	if(!handle)return EFI_INVALID_PARAMETER;
	efi_hii_list*record=efi_hii_list_find(state,handle);
	if(!record)return EFI_NOT_FOUND;
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse(record->bytes,record->size,&strings);
	if(status==EFI_SUCCESS)switch(method){
		case EFI_HII_GET_STRING:status=string_get(state,&strings,args);break;
		case EFI_HII_GET_LANGUAGES:case EFI_HII_GET_SECONDARY_LANGUAGES:status=languages_get(state,&strings,method,args);break;
		case EFI_HII_NEW_STRING:case EFI_HII_SET_STRING:status=string_change(call,state,record,&strings,method,args);break;
		default:status=EFI_UNSUPPORTED;break;
	}
	efi_hii_strings_free(&strings);
	return status;
}
