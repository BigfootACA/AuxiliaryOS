/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"string-private.h"

bool efi_hii_strings_charge(efi_hii_strings*strings,size_t size){
	if(size>EFI_HII_STRING_DECODE_LIMIT-strings->decoded_bytes)return false;
	strings->decoded_bytes+=size;
	return true;
}

efi_status efi_hii_string_entries_reserve(efi_hii_string_package*package,size_t count){
	if(count>UINT16_MAX)return EFI_OUT_OF_RESOURCES;
	if(count<=package->capacity)return EFI_SUCCESS;
	size_t capacity=MIN(UINT16_MAX,MAX(count,MAX(package->capacity*2,16)));
	size_t bytes=(capacity-package->capacity)*sizeof(*package->entries);
	if(!efi_hii_strings_charge(package->owner,bytes))return EFI_OUT_OF_RESOURCES;
	efi_hii_string_entry*entries=realloc(package->entries,capacity*sizeof(*entries));
	if(!entries)return EFI_OUT_OF_RESOURCES;
	memzero(entries+package->capacity,(capacity-package->capacity)*sizeof(*entries));
	package->entries=entries;
	package->capacity=capacity;
	return EFI_SUCCESS;
}

static void package_free(efi_hii_string_package*package){
	if(!package)return;
	for(size_t i=0;i<package->capacity;i++)free(package->entries[i].text);
	for(size_t i=0;i<EFI_HII_FONT_COUNT;i++)free(package->fonts[i]);
	while(package->extensions){
		container_val(extension,list_first(package->extensions),efi_hii_string_extension,node);
		list_obj_strip(&package->extensions,&extension->node);
		free(extension);
	}
	free(package->prefix);
	free(package->languages);
	free(package->entries);
	free(package);
}

void efi_hii_strings_free(efi_hii_strings*strings){
	while(strings->packages){
		container_val(package,list_first(strings->packages),efi_hii_string_package,node);
		list_obj_strip(&strings->packages,&package->node);
		package_free(package);
	}
	memzero(strings,sizeof(*strings));
}

efi_hii_string_entry*efi_hii_string_resolve(efi_hii_string_package*package,unsigned id){
	if(!id||id>package->count||id>package->capacity)return NULL;
	efi_hii_string_entry*entry=&package->entries[id-1];
	while(entry->alias){
		if(entry->alias>=id)return NULL;
		id=entry->alias;
		entry=&package->entries[id-1];
	}
	return entry->text?entry:NULL;
}

static efi_status font_block(efi_hii_string_package*package,const uint8_t*bytes,size_t size){
	if(size<sizeof(efi_hii_sibt_font_block)+sizeof(char16))return EFI_INVALID_PARAMETER;
	efi_hii_sibt_font_block header;
	memcpy(&header,bytes,sizeof(header));
	uint8_t id=header.font_id;
	if(package->fonts[id])return EFI_INVALID_PARAMETER;
	char16*name=NULL;
	size_t units=0,used=0;
	efi_status status=efi_hii_ucs2_decode(bytes+sizeof(header),size-sizeof(header),&name,&units,&used);
	if(status!=EFI_SUCCESS)return status;
	if(used!=size-sizeof(header)){
		free(name);
		return EFI_INVALID_PARAMETER;
	}
	size_t length=sizeof(efi_font_info)+units*sizeof(char16);
	if(!efi_hii_strings_charge(package->owner,length)){
		free(name);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_font_info*font=zalloc(length);
	if(!font){
		free(name);
		return EFI_OUT_OF_RESOURCES;
	}
	font->style=header.font_style;
	font->size=header.font_size;
	memcpy(font->name,name,used);
	free(name);
	package->fonts[id]=font;
	package->font_sizes[id]=length;
	return EFI_SUCCESS;
}

static efi_status extended_block(efi_hii_string_package*package,const uint8_t*bytes,size_t size,size_t*used){
	uint8_t type=bytes[0];
	size_t header=0,length=0;
	if(type==EFI_HII_SIBT_EXT1){
		header=sizeof(efi_hii_sibt_ext1_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		length=bytes[2];
	}else if(type==EFI_HII_SIBT_EXT2){
		uint16_t word;
		header=sizeof(efi_hii_sibt_ext2_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		memcpy(&word,bytes+2,sizeof(word));
		length=word;
	}else{
		uint32_t word;
		header=sizeof(efi_hii_sibt_ext4_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		memcpy(&word,bytes+2,sizeof(word));
		length=word;
	}
	if(length<header||length>size)return EFI_INVALID_PARAMETER;
	if(bytes[1]==EFI_HII_SIBT_FONT){
		if(type!=EFI_HII_SIBT_EXT2)return EFI_INVALID_PARAMETER;
		efi_status status=font_block(package,bytes,length);
		if(status!=EFI_SUCCESS)return status;
	}else{
		if(!efi_hii_strings_charge(package->owner,sizeof(efi_hii_string_extension)+length))return EFI_OUT_OF_RESOURCES;
		efi_hii_string_extension*extension=zalloc(sizeof(*extension)+length);
		if(!extension)return EFI_OUT_OF_RESOURCES;
		extension->size=length;
		extension->before=package->count+1;
		memcpy(extension->bytes,bytes,length);
		list_obj_add(&package->extensions,&extension->node);
	}
	*used=length;
	return EFI_SUCCESS;
}

static efi_status text_block(efi_hii_strings*strings,efi_hii_string_package*package,const uint8_t*bytes,size_t size,const char16*windows,size_t*used){
	uint8_t type=bytes[0],font=0;
	bool scsu=type>=EFI_HII_SIBT_STRING_SCSU&&type<=EFI_HII_SIBT_STRINGS_SCSU_FONT;
	bool font_present=type==EFI_HII_SIBT_STRING_SCSU_FONT||type==EFI_HII_SIBT_STRINGS_SCSU_FONT||
		type==EFI_HII_SIBT_STRING_UCS2_FONT||type==EFI_HII_SIBT_STRINGS_UCS2_FONT;
	bool multiple=type==EFI_HII_SIBT_STRINGS_SCSU||type==EFI_HII_SIBT_STRINGS_SCSU_FONT||
		type==EFI_HII_SIBT_STRINGS_UCS2||type==EFI_HII_SIBT_STRINGS_UCS2_FONT;
	size_t at=1;
	if(font_present){
		if(at==size)return EFI_INVALID_PARAMETER;
		font=bytes[at++];
		if(font&&!package->fonts[font])return EFI_INVALID_PARAMETER;
	}
	uint16_t count=1;
	if(multiple){
		if(sizeof(count)>size-at)return EFI_INVALID_PARAMETER;
		memcpy(&count,bytes+at,sizeof(count));
		at+=sizeof(count);
	}
	if(!count||package->count+count>UINT16_MAX)return EFI_INVALID_PARAMETER;
	efi_status status=efi_hii_string_entries_reserve(package,package->count+count);
	if(status!=EFI_SUCCESS)return status;
	for(unsigned i=0;i<count;i++){
		efi_hii_string_entry*entry=&package->entries[package->count];
		size_t consumed=0;
		if(scsu)status=efi_hii_scsu_decode(bytes+at,size-at,windows,&entry->text,&entry->units,&consumed,&entry->allocation);
		else status=efi_hii_ucs2_decode(bytes+at,size-at,&entry->text,&entry->units,&consumed);
		if(status!=EFI_SUCCESS)return status;
		at+=consumed;
		entry->font=font;
		package->count++;
		if(!scsu)entry->allocation=entry->units*sizeof(char16);
		if(!efi_hii_strings_charge(strings,entry->allocation))return EFI_OUT_OF_RESOURCES;
	}
	*used=at;
	return EFI_SUCCESS;
}

static efi_status parse_package(efi_hii_strings*strings,const uint8_t*bytes,size_t size){
	efi_hii_string_package_hdr header;
	if(size<=sizeof(header))return EFI_INVALID_PARAMETER;
	memcpy(&header,bytes,sizeof(header));
	if(header.hdr_size<=sizeof(header)||header.hdr_size>size||header.string_info_offset<header.hdr_size||
		header.string_info_offset>=size)return EFI_INVALID_PARAMETER;
	const char*language=(const void*)(bytes+sizeof(header));
	size_t remaining=header.hdr_size-sizeof(header);
	const char*end=memchr(language,0,remaining);
	if(!end||(size_t)(end-language)>=EFI_HII_LANGUAGE_LIMIT||!efi_hii_language_valid(language,true))return EFI_INVALID_PARAMETER;
	size_t allocation=sizeof(efi_hii_string_package)+header.string_info_offset+(size_t)(end-language)+1;
	if(!efi_hii_strings_charge(strings,allocation))return EFI_OUT_OF_RESOURCES;
	efi_hii_string_package*package=zalloc(sizeof(*package));
	if(!package)return EFI_OUT_OF_RESOURCES;
	list_obj_add(&strings->packages,&package->node);
	package->owner=strings;
	package->prefix_size=header.string_info_offset;
	package->prefix=malloc(package->prefix_size);
	package->languages=strdup(language);
	if(!package->prefix||!package->languages)return EFI_OUT_OF_RESOURCES;
	memcpy(package->prefix,bytes,package->prefix_size);
	package->language_name=header.language_name;
	char16 windows[16];
	memcpy(windows,header.language_window,sizeof(windows));
	size_t at=header.string_info_offset;
	efi_status status=EFI_INVALID_PARAMETER;
	while(at<size){
		uint8_t type=bytes[at];
		size_t used=0;
		switch(type){
			case EFI_HII_SIBT_END:
				if(at+1!=size)return EFI_INVALID_PARAMETER;
				if(header.language_name&&!efi_hii_string_resolve(package,header.language_name))return EFI_INVALID_PARAMETER;
				strings->maximum=MAX(strings->maximum,package->count);
				return EFI_SUCCESS;
			case EFI_HII_SIBT_SKIP1:case EFI_HII_SIBT_SKIP2:{
				uint16_t skip=0;
				used=type==EFI_HII_SIBT_SKIP1?sizeof(efi_hii_sibt_skip1_block):sizeof(efi_hii_sibt_skip2_block);
				if(used>size-at)return EFI_INVALID_PARAMETER;
				if(type==EFI_HII_SIBT_SKIP1)skip=bytes[at+1];
				else memcpy(&skip,bytes+at+1,sizeof(skip));
				if(package->count+skip>UINT16_MAX)return EFI_INVALID_PARAMETER;
				package->count+=skip;
				break;
			}
			case EFI_HII_SIBT_DUPLICATE:{
				uint16_t id;
				used=sizeof(efi_hii_sibt_duplicate_block);
				if(used>size-at)return EFI_INVALID_PARAMETER;
				memcpy(&id,bytes+at+1,sizeof(id));
				efi_hii_string_entry*original=efi_hii_string_resolve(package,id);
				if(!original)return EFI_INVALID_PARAMETER;
				id=(unsigned)(original-package->entries)+1;
				status=efi_hii_string_entries_reserve(package,package->count+1);
				if(status!=EFI_SUCCESS)return status;
				package->entries[package->count++].alias=id;
				break;
			}
			case EFI_HII_SIBT_EXT1:case EFI_HII_SIBT_EXT2:case EFI_HII_SIBT_EXT4:
				status=extended_block(package,bytes+at,size-at,&used);
				if(status!=EFI_SUCCESS)return status;
				break;
			case EFI_HII_SIBT_STRING_SCSU:case EFI_HII_SIBT_STRING_SCSU_FONT:
			case EFI_HII_SIBT_STRINGS_SCSU:case EFI_HII_SIBT_STRINGS_SCSU_FONT:
			case EFI_HII_SIBT_STRING_UCS2:case EFI_HII_SIBT_STRING_UCS2_FONT:
			case EFI_HII_SIBT_STRINGS_UCS2:case EFI_HII_SIBT_STRINGS_UCS2_FONT:
				status=text_block(strings,package,bytes+at,size-at,windows,&used);
				if(status!=EFI_SUCCESS)return status;
				break;
			default:return EFI_INVALID_PARAMETER;
		}
		at+=used;
	}
	return EFI_INVALID_PARAMETER;
}

efi_status efi_hii_strings_parse(const uint8_t*bytes,size_t size,efi_hii_strings*strings){
	if(!bytes||!strings||size<sizeof(efi_hii_package_list_header)+sizeof(uint32_t))return EFI_INVALID_PARAMETER;
	memzero(strings,sizeof(*strings));
	size_t checked=0;
	if(!efi_hii_package_list_valid(bytes,size,&checked)||checked!=size)return EFI_INVALID_PARAMETER;
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);){
		size_t length=efi_hii_package_size(bytes+at);
		if(length<sizeof(uint32_t)||length>size-at)return EFI_INVALID_PARAMETER;
		if(efi_hii_package_type(bytes+at)==EFI_HII_PACKAGE_STRINGS){
			efi_status status=parse_package(strings,bytes+at,length);
			if(status!=EFI_SUCCESS)return status;
		}
		at+=length;
	}
	return EFI_SUCCESS;
}
