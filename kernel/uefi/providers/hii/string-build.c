/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"string-private.h"

typedef struct string_builder{
	uint8_t*bytes;
	size_t size;
	size_t capacity;
}string_builder;

static efi_status append(string_builder*builder,const void*bytes,size_t size){
	if(size>EFI_HII_DATABASE_LIST_LIMIT-builder->size)return EFI_OUT_OF_RESOURCES;
	size_t end=builder->size+size;
	if(end>builder->capacity){
		size_t capacity=MAX(end,MIN(EFI_HII_DATABASE_LIST_LIMIT,MAX(builder->capacity*2,256)));
		uint8_t*expanded=realloc(builder->bytes,capacity);
		if(!expanded)return EFI_OUT_OF_RESOURCES;
		builder->bytes=expanded;
		builder->capacity=capacity;
	}
	memcpy(builder->bytes+builder->size,bytes,size);
	builder->size=end;
	return EFI_SUCCESS;
}

static efi_status extensions(string_builder*builder,list**cursor,size_t before){
	while(*cursor){
		container_val(extension,*cursor,efi_hii_string_extension,node);
		if(extension->before!=before)break;
		efi_status status=append(builder,extension->bytes,extension->size);
		if(status!=EFI_SUCCESS)return status;
		*cursor=list_next(*cursor);
	}
	return EFI_SUCCESS;
}

static efi_status package_append(string_builder*builder,efi_hii_string_package*package){
	size_t start=builder->size;
	efi_status status=append(builder,package->prefix,package->prefix_size);
	if(status!=EFI_SUCCESS)return status;
	for(unsigned id=0;id<EFI_HII_FONT_COUNT;id++)if(package->fonts[id]){
		efi_font_info*font=package->fonts[id];
		size_t name=(wcslen(font->name)+1)*sizeof(char16),length=sizeof(efi_hii_sibt_font_block)+name;
		if(length>UINT16_MAX)return EFI_OUT_OF_RESOURCES;
		efi_hii_sibt_font_block block={
			.header={{EFI_HII_SIBT_EXT2},EFI_HII_SIBT_FONT,length},
			.font_id=id,
			.font_size=font->size,
			.font_style=font->style,
		};
		if((status=append(builder,&block,sizeof(block)))!=EFI_SUCCESS)return status;
		if((status=append(builder,font->name,name))!=EFI_SUCCESS)return status;
	}
	list*cursor=list_first(package->extensions);
	for(size_t i=0;i<package->count;i++){
		if((status=extensions(builder,&cursor,i+1))!=EFI_SUCCESS)return status;
		efi_hii_string_entry*entry=i<package->capacity?&package->entries[i]:NULL;
		if(entry&&entry->alias){
			efi_hii_sibt_duplicate_block block={{EFI_HII_SIBT_DUPLICATE},entry->alias};
			status=append(builder,&block,sizeof(block));
		}else if(entry&&entry->text){
			uint8_t header[]={entry->font?EFI_HII_SIBT_STRING_UCS2_FONT:EFI_HII_SIBT_STRING_UCS2,entry->font};
			status=append(builder,header,entry->font?sizeof(header):1);
			if(status==EFI_SUCCESS)status=append(builder,entry->text,entry->units*sizeof(char16));
		}else{
			efi_hii_sibt_skip1_block block={{EFI_HII_SIBT_SKIP1},1};
			status=append(builder,&block,sizeof(block));
		}
		if(status!=EFI_SUCCESS)return status;
	}
	if((status=extensions(builder,&cursor,package->count+1))!=EFI_SUCCESS)return status;
	uint8_t end=EFI_HII_SIBT_END;
	if((status=append(builder,&end,sizeof(end)))!=EFI_SUCCESS)return status;
	efi_hii_string_package_hdr header;
	memcpy(&header,builder->bytes+start,sizeof(header));
	header.header.length=builder->size-start;
	header.language_name=package->language_name;
	memcpy(builder->bytes+start,&header,sizeof(header));
	return EFI_SUCCESS;
}

efi_status efi_hii_strings_serialize(efi_hii_list*record,efi_hii_strings*strings,uint8_t**out,size_t*size){
	string_builder builder={0};
	efi_status status=append(&builder,record->bytes,sizeof(efi_hii_package_list_header));
	list*next=list_first(strings->packages);
	for(size_t at=sizeof(efi_hii_package_list_header);status==EFI_SUCCESS&&at<record->size-sizeof(uint32_t);){
		size_t length=efi_hii_package_size(record->bytes+at);
		if(efi_hii_package_type(record->bytes+at)==EFI_HII_PACKAGE_STRINGS){
			if(!next){
				status=EFI_INVALID_PARAMETER;
				break;
			}
			container_val(package,next,efi_hii_string_package,node);
			status=package_append(&builder,package);
			next=list_next(next);
		}else status=append(&builder,record->bytes+at,length);
		at+=length;
	}
	while(next&&status==EFI_SUCCESS){
		container_val(package,next,efi_hii_string_package,node);
		status=package_append(&builder,package);
		next=list_next(next);
	}
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	if(status==EFI_SUCCESS)status=append(&builder,&end,sizeof(end));
	if(status!=EFI_SUCCESS){
		free(builder.bytes);
		return status;
	}
	efi_hii_package_list_header header;
	memcpy(&header,builder.bytes,sizeof(header));
	header.length=builder.size;
	memcpy(builder.bytes,&header,sizeof(header));
	*out=builder.bytes;
	*size=builder.size;
	return EFI_SUCCESS;
}

efi_status efi_hii_strings_create_package(efi_hii_strings*strings,const char*language,const char16*name,size_t units,unsigned id){
	static const char16 windows[]={0,0x80,0x100,0x300,0x2000,0x2080,0x2100,0x3000,0x80,0xc0,0x400,0x600,0x900,0x3040,0x30a0,0xff00};
	size_t prefix=sizeof(efi_hii_string_package_hdr)+strlen(language)+1;
	if(!efi_hii_strings_charge(strings,sizeof(efi_hii_string_package)+prefix+strlen(language)+1+units*sizeof(char16)))
		return EFI_OUT_OF_RESOURCES;
	efi_hii_string_package*package=zalloc(sizeof(*package));
	if(!package)return EFI_OUT_OF_RESOURCES;
	list_obj_add(&strings->packages,&package->node);
	package->owner=strings;
	package->prefix_size=prefix;
	package->prefix=zalloc(package->prefix_size);
	package->languages=strdup(language);
	if(!package->prefix||!package->languages)return EFI_OUT_OF_RESOURCES;
	efi_hii_string_package_hdr header={
		.header={.length=0,.type=EFI_HII_PACKAGE_STRINGS},
		.hdr_size=package->prefix_size,
		.string_info_offset=package->prefix_size,
		.language_name=id,
	};
	memcpy(header.language_window,windows,sizeof(windows));
	memcpy(package->prefix,&header,sizeof(header));
	memcpy(package->prefix+sizeof(header),language,strlen(language)+1);
	efi_status status=efi_hii_string_entries_reserve(package,id);
	if(status!=EFI_SUCCESS)return status;
	char16*copy=malloc(units*sizeof(*copy));
	if(!copy)return EFI_OUT_OF_RESOURCES;
	memcpy(copy,name,units*sizeof(*copy));
	package->language_name=id;
	package->entries[id-1].text=copy;
	package->entries[id-1].units=units;
	package->entries[id-1].allocation=units*sizeof(*copy);
	package->count=id;
	return EFI_SUCCESS;
}

static bool font_equal(const efi_font_info*a,const efi_font_info*b){
	return a->style==b->style&&a->size==b->size&&!wcscmp(a->name,b->name);
}

static bool font_registered(efi_hii_database*state,const efi_font_info*font){
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
			const uint8_t*package=record->bytes+at;
			if(efi_hii_package_type(package)!=EFI_HII_PACKAGE_FONTS)continue;
			size_t size=efi_hii_package_size(package);
			efi_hii_font_package_hdr header;
			if(size<=sizeof(header))continue;
			memcpy(&header,package,sizeof(header));
			if(header.hdr_size>size||header.hdr_size<=sizeof(header)||header.glyph_block_offset<header.hdr_size||
				header.glyph_block_offset>=size||header.font_style!=font->style||header.cell.height!=font->size)continue;
			char16*name=NULL;
			size_t units=0,used=0;
			efi_status status=efi_hii_ucs2_decode(package+sizeof(header),header.hdr_size-sizeof(header),&name,&units,&used);
			bool match=status==EFI_SUCCESS&&!wcscmp(name,font->name);
			free(name);
			if(match)return true;
		}
	}
	return false;
}

efi_status efi_hii_strings_font(efi_hii_database*state,efi_hii_string_package*package,const efi_font_info*font,size_t size,uint8_t*id){
	if(!font_registered(state,font))return EFI_INVALID_PARAMETER;
	unsigned free_id=EFI_HII_FONT_COUNT;
	for(unsigned i=1;i<EFI_HII_FONT_COUNT;i++){
		if(package->fonts[i]&&font_equal(package->fonts[i],font)){
			*id=i;
			return EFI_SUCCESS;
		}
		if(!package->fonts[i]&&free_id==EFI_HII_FONT_COUNT)free_id=i;
	}
	if(free_id==EFI_HII_FONT_COUNT)return EFI_OUT_OF_RESOURCES;
	if(!efi_hii_strings_charge(package->owner,size))return EFI_OUT_OF_RESOURCES;
	efi_font_info*copy=malloc(size);
	if(!copy)return EFI_OUT_OF_RESOURCES;
	memcpy(copy,font,size);
	package->fonts[free_id]=copy;
	package->font_sizes[free_id]=size;
	*id=free_id;
	return EFI_SUCCESS;
}
