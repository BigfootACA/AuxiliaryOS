/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-render-private.h"

typedef struct font_catalog_copy{
	list node;
	uint8_t bytes[];
}font_catalog_copy;

static efi_status catalog_create(efi_hii_database*state,efi_hii_font_catalog*catalog,bool snapshot){
	memzero(catalog,sizeof(*catalog));
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		const uint8_t*bytes=record->bytes;
		if(snapshot){
			font_catalog_copy*copy=malloc(sizeof(*copy)+record->size);
			if(!copy)return EFI_OUT_OF_RESOURCES;
			memzero(&copy->node,sizeof(copy->node));
			memcpy(copy->bytes,record->bytes,record->size);
			list_obj_add(&catalog->copies,&copy->node);
			bytes=copy->bytes;
		}
		efi_hii_fonts fonts={0};
		efi_status status=efi_hii_fonts_parse(bytes,record->size,&fonts);
		if(status!=EFI_SUCCESS){
			efi_hii_fonts_free(&fonts);
			return status;
		}
		if(fonts.metadata>EFI_HII_FONT_METADATA_LIMIT-catalog->fonts.metadata){
			efi_hii_fonts_free(&fonts);
			return EFI_OUT_OF_RESOURCES;
		}
		catalog->fonts.metadata+=fonts.metadata;
		while(fonts.packages){
			container_val(font,list_first(fonts.packages),efi_hii_font_package,node);
			list_obj_strip(&fonts.packages,&font->node);
			font->owner=&catalog->fonts;
			list_obj_add(&catalog->fonts.packages,&font->node);
			if(catalog->count==EFI_HII_CATALOG_LIMIT){
				efi_hii_fonts_free(&fonts);
				return EFI_OUT_OF_RESOURCES;
			}
			efi_hii_font_choice*choice=zalloc(sizeof(*choice));
			if(!choice){
				efi_hii_fonts_free(&fonts);
				return EFI_OUT_OF_RESOURCES;
			}
			choice->package=font;
			choice->handle=record->handle;
			choice->offset=(size_t)(font->bytes-bytes);
			list_obj_add(&catalog->choices,&choice->node);
			catalog->count++;
		}
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_font_catalog_create(efi_hii_database*state,efi_hii_font_catalog*catalog){
	return catalog_create(state,catalog,false);
}

efi_status efi_hii_font_catalog_snapshot(efi_hii_database*state,efi_hii_font_catalog*catalog){
	return catalog_create(state,catalog,true);
}

void efi_hii_font_catalog_free(efi_hii_font_catalog*catalog){
	while(catalog->choices){
		container_val(choice,list_first(catalog->choices),efi_hii_font_choice,node);
		list_obj_strip(&catalog->choices,&choice->node);
		free(choice);
	}
	efi_hii_fonts_free(&catalog->fonts);
	while(catalog->copies){
		container_val(copy,list_first(catalog->copies),font_catalog_copy,node);
		list_obj_strip(&catalog->copies,&copy->node);
		free(copy);
	}
	memzero(catalog,sizeof(*catalog));
}

efi_status efi_hii_font_text_read(efi_hii_database*state,uintn_t address,char16**out,size_t*units){
	if(!address)return EFI_INVALID_PARAMETER;
	char16*text=NULL;
	size_t capacity=0;
	for(size_t i=0;i<EFI_HII_TEXT_UNIT_LIMIT;){
		if(i==capacity){
			size_t next=MIN(EFI_HII_TEXT_UNIT_LIMIT,MAX(capacity*2,32));
			char16*expanded=realloc(text,next*sizeof(*text));
			if(!expanded){
				free(text);
				return EFI_OUT_OF_RESOURCES;
			}
			text=expanded;
			capacity=next;
		}
		if(mm_copy_from_user(state->domain->mm,text+i,address+i*sizeof(*text),sizeof(*text)))break;
		if((text[i]<0xd800||text[i]>0xdbff)&&!efi_hii_text_unit_valid(text,i,EFI_HII_TEXT_UNIT_LIMIT,false))break;
		if(!text[i]){
			*out=text;
			*units=i;
			return EFI_SUCCESS;
		}
		if(text[i]>=0xd800&&text[i]<=0xdbff){
			if(i+1>=EFI_HII_TEXT_UNIT_LIMIT)break;
			if(i+1==capacity){
				size_t next=MIN(EFI_HII_TEXT_UNIT_LIMIT,capacity*2);
				char16*expanded=realloc(text,next*sizeof(*text));
				if(!expanded){
					free(text);
					return EFI_OUT_OF_RESOURCES;
				}
				text=expanded;
				capacity=next;
			}
			if(mm_copy_from_user(state->domain->mm,text+i+1,address+(i+1)*sizeof(*text),sizeof(*text))||
				!efi_hii_text_unit_valid(text,i,EFI_HII_TEXT_UNIT_LIMIT,true)){
				break;
			}
			i+=2;
			continue;
		}
		i++;
	}
	free(text);
	return EFI_INVALID_PARAMETER;
}

efi_status efi_hii_font_request_read(efi_hii_database*state,uintn_t address,efi_hii_font_request*request){
	memzero(request,sizeof(*request));
	request->foreground=(efi_graphics_output_blt_pixel){192,192,192,0};
	request->size=EFI_GLYPH_HEIGHT;
	memcpy(request->name,L"sysdefault",sizeof(L"sysdefault"));
	if(!address)return EFI_SUCCESS;
	efi_font_display_info information;
	if(mm_copy_from_user(state->domain->mm,&information,address,offsetof(efi_font_display_info,font_info.name)))return EFI_INVALID_PARAMETER;
	uint32_t mask=information.font_info_mask;
	uint32_t valid=EFI_FONT_INFO_SYS_FONT|EFI_FONT_INFO_SYS_SIZE|EFI_FONT_INFO_SYS_STYLE|EFI_FONT_INFO_SYS_FORE_COLOR|
		EFI_FONT_INFO_SYS_BACK_COLOR|EFI_FONT_INFO_RESIZE|EFI_FONT_INFO_RESTYLE|EFI_FONT_INFO_ANY_FONT|EFI_FONT_INFO_ANY_SIZE|EFI_FONT_INFO_ANY_STYLE;
	if(mask&~valid)return EFI_INVALID_PARAMETER;
	if(((mask&EFI_FONT_INFO_SYS_FONT)&&(mask&EFI_FONT_INFO_ANY_FONT))||
		((mask&EFI_FONT_INFO_SYS_SIZE)&&(mask&EFI_FONT_INFO_ANY_SIZE))||
		((mask&EFI_FONT_INFO_SYS_STYLE)&&(mask&EFI_FONT_INFO_ANY_STYLE))||
		((mask&EFI_FONT_INFO_RESIZE)&&(mask&EFI_FONT_INFO_ANY_SIZE))||
		((mask&EFI_FONT_INFO_RESTYLE)&&(mask&EFI_FONT_INFO_ANY_STYLE)))return EFI_INVALID_PARAMETER;
	request->mask=mask;
	if(!(mask&EFI_FONT_INFO_SYS_FORE_COLOR))request->foreground=information.foreground_color;
	if(!(mask&EFI_FONT_INFO_SYS_BACK_COLOR))request->background=information.background_color;
	if(!(mask&EFI_FONT_INFO_SYS_SIZE))request->size=information.font_info.size;
	if(!(mask&EFI_FONT_INFO_SYS_STYLE))request->style=information.font_info.style;
	if(!(mask&(EFI_FONT_INFO_SYS_FONT|EFI_FONT_INFO_ANY_FONT))){
		for(size_t i=0;i<ARRAY_SIZE(request->name);i++){
			uintn_t at=address+offsetof(efi_font_display_info,font_info.name)+i*sizeof(char16);
			if(mm_copy_from_user(state->domain->mm,request->name+i,at,sizeof(char16)))return EFI_INVALID_PARAMETER;
			if(!request->name[i])return EFI_SUCCESS;
		}
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

const efi_hii_font_choice*efi_hii_font_select(const efi_hii_font_catalog*catalog,const efi_hii_font_request*request){
	for(unsigned pass=0;pass<2;pass++)for(list*l=list_first(catalog->choices);l;l=list_next(l)){
		container_val(choice,l,efi_hii_font_choice,node);
		efi_hii_font_package*font=choice->package;
		if(font->simple)continue;
		if(!wcscmp(font->name,L"sysdefault")&&font->cell.height==EFI_GLYPH_HEIGHT&&!font->style)continue;
		if(!(request->mask&EFI_FONT_INFO_ANY_FONT)&&wcscmp(font->name,request->name))continue;
		bool size=font->cell.height==request->size||(request->mask&EFI_FONT_INFO_ANY_SIZE);
		bool style=font->style==request->style||(request->mask&EFI_FONT_INFO_ANY_STYLE);
		if(!pass&&size&&style)return choice;
		if(pass&&(size||(request->mask&EFI_FONT_INFO_RESIZE))&&(style||(request->mask&EFI_FONT_INFO_RESTYLE)))return choice;
	}
	return NULL;
}

static bool same_font(const efi_hii_font_package*left,const efi_hii_font_package*right){
	if(left->simple)return !right||right->simple||(!wcscmp(right->name,L"sysdefault")&&right->cell.height==EFI_GLYPH_HEIGHT&&!right->style);
	if(!right||right->simple)return !wcscmp(left->name,L"sysdefault")&&left->cell.height==EFI_GLYPH_HEIGHT&&!left->style;
	return left->cell.height==right->cell.height&&left->style==right->style&&!wcscmp(left->name,right->name);
}

bool efi_hii_font_choice_first(const efi_hii_font_catalog*catalog,const efi_hii_font_choice*choice){
	if(same_font(choice->package,NULL))return false;
	for(list*l=list_first(catalog->choices);l;l=list_next(l)){
		container_val(other,l,efi_hii_font_choice,node);
		if(other==choice)return true;
		if(same_font(choice->package,other->package))return false;
	}
	return false;
}

const efi_hii_glyph*efi_hii_font_catalog_glyph(const efi_hii_font_catalog*catalog,const efi_hii_font_choice*choice,uint16_t code){
	for(list*l=list_first(catalog->choices);l;l=list_next(l)){
		container_val(other,l,efi_hii_font_choice,node);
		if(!same_font(other->package,choice?choice->package:NULL))continue;
		const efi_hii_glyph*glyph=efi_hii_font_glyph_find(other->package,code);
		if(glyph)return glyph;
	}
	return NULL;
}
