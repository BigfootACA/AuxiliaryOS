/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-render-private.h"
#include"font-ex-private.h"

static uint64_t fingerprint(const efi_hii_font_choice*choice){
	if(!choice)return 0;
	uint64_t value=UINT64_C(14695981039346656037);
	for(size_t i=0;i<choice->package->size;i++)value=(value^choice->package->bytes[i])*UINT64_C(1099511628211);
	return value;
}

void efi_hii_font_cursors_clear(efi_hii_database*state){
	while(state->font_cursors){
		container_val(cursor,list_first(state->font_cursors),efi_hii_font_cursor,node);
		list_obj_strip(&state->font_cursors,&cursor->node);
		free(cursor);
	}
}

static bool matches(const efi_hii_font_request*request,const efi_hii_font_choice*choice){
	const char16*name=choice?choice->package->name:L"sysdefault";
	unsigned size=choice?choice->package->cell.height:EFI_GLYPH_HEIGHT;
	unsigned style=choice?choice->package->style:0;
	if(choice&&choice->package->simple)return false;
	if(!(request->mask&EFI_FONT_INFO_ANY_FONT)&&wcscmp(request->name,name))return false;
	if(!(request->mask&(EFI_FONT_INFO_ANY_SIZE|EFI_FONT_INFO_RESIZE))&&request->size!=size)return false;
	if(!(request->mask&(EFI_FONT_INFO_ANY_STYLE|EFI_FONT_INFO_RESTYLE))&&request->style!=style)return false;
	return true;
}

static bool available(const efi_hii_font_catalog*catalog,const efi_hii_font_choice*choice,const char16*text){
	if(!text)return true;
	for(size_t i=0;text[i];i++){
		uint16_t character=text[i];
		if(character=='\n'||character=='\r'||character=='\f'||character==0x2028||character==0x2029||character==0x200b||
			(character>=EFI_HII_CONTROL_STYLE_BASE+0x20&&character<=EFI_HII_CONTROL_STYLE_BASE+0x2b)||
			(character>=EFI_HII_CONTROL_FONT_BASE&&character<=EFI_HII_CONTROL_SIZE_BASE+255))continue;
		if(choice){
			const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(catalog,choice,character);
			if(!glyph||glyph->encoding==EFI_HII_GLYPH_VARIABLE)return false;
		}else{
			efi_hii_font_request request={.size=EFI_GLYPH_HEIGHT};
			memcpy(request.name,L"sysdefault",sizeof(L"sysdefault"));
			efi_hii_render_glyph glyph={0};
			efi_status status=efi_hii_font_render_glyph(catalog,&request,character,false,&glyph);
			free(glyph.coverage);
			if(status!=EFI_SUCCESS)return false;
		}
	}
	return true;
}

efi_status efi_hii_font_info(efi_hii_database*state,const uint64_t*args){
	if(args[1]&&!efi_hii_output(state,args[1],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(args[3]&&!efi_hii_output(state,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	efi_hii_font_request request;
	efi_status status=efi_hii_font_request_read(state,args[2],&request);
	if(status!=EFI_SUCCESS)return status;
	char16*text=NULL;
	size_t units=0;
	if(args[4]&&(status=efi_hii_font_text_read(state,args[4],&text,&units))!=EFI_SUCCESS)return status;
	efi_hii_font_catalog catalog={0};
	status=efi_hii_font_catalog_create(state,&catalog);
	if(status!=EFI_SUCCESS)goto done;
	uintn_t token=0;
	if(args[1]&&mm_copy_from_user(state->domain->mm,&token,args[1],sizeof(token))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	efi_hii_font_cursor*previous=NULL;
	if(token){
		for(list*l=list_first(state->font_cursors);l;l=list_next(l)){
			container_val(cursor,l,efi_hii_font_cursor,node);
			if(cursor->token==token)previous=cursor;
		}
		if(!previous){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	const efi_hii_font_choice*selected=NULL;
	bool system=!token&&matches(&request,NULL)&&available(&catalog,NULL,text);
	bool after=!token||(previous&&previous->system);
	if(!system)for(list*l=list_first(catalog.choices);l;l=list_next(l)){
		container_val(choice,l,efi_hii_font_choice,node);
		if(!after){
			if(choice->handle==previous->handle&&choice->offset==previous->offset&&fingerprint(choice)==previous->fingerprint)after=true;
			continue;
		}
		if(efi_hii_font_choice_first(&catalog,choice)&&matches(&request,choice)&&available(&catalog,choice,text)){
			selected=choice;
			break;
		}
	}
	if(!system&&!selected){
		token=0;
		if(args[1]&&mm_copy_to_user(state->domain->mm,args[1],&token,sizeof(token)))status=EFI_INVALID_PARAMETER;
		else status=EFI_NOT_FOUND;
		goto done;
	}
	if(args[1]&&state->font_cursor_count>=EFI_HII_DATABASE_HANDLE_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	efi_hii_font_cursor*cursor=NULL;
	if(args[1])cursor=zalloc(sizeof(*cursor));
	if(args[1]&&!cursor){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if(cursor){
		cursor->token=efi_hii_handle_new();
		cursor->system=system;
		if(selected){
			cursor->handle=selected->handle;
			cursor->offset=selected->offset;
			cursor->fingerprint=fingerprint(selected);
		}
	}
	const char16*name=system?L"sysdefault":selected->package->name;
	size_t bytes=offsetof(efi_font_display_info,font_info.name)+(wcslen(name)+1)*sizeof(char16);
	uintn_t output=0;
	status=EFI_SUCCESS;
	if(args[3]){
		status=efi_domain_allocate_pool(state->domain,efi_bs_data,bytes,&output);
		if(status==EFI_SUCCESS){
			efi_font_display_info*info=(void*)mm_phys_to_virt(output);
			info->foreground_color=request.foreground;
			info->background_color=request.background;
			info->font_info_mask=0;
			info->font_info.style=system?0:selected->package->style;
			info->font_info.size=system?EFI_GLYPH_HEIGHT:selected->package->cell.height;
			memcpy(info->font_info.name,name,(wcslen(name)+1)*sizeof(char16));
			if(mm_copy_to_user(state->domain->mm,args[3],&output,sizeof(output)))status=EFI_INVALID_PARAMETER;
		}
	}
	if(status==EFI_SUCCESS&&args[1]&&mm_copy_to_user(state->domain->mm,args[1],&cursor->token,sizeof(cursor->token)))status=EFI_INVALID_PARAMETER;
	if(status!=EFI_SUCCESS){
		if(output)(void)efi_domain_free_pool(state->domain,output);
		free(cursor);
	}else if(cursor){
		list_obj_add(&state->font_cursors,&cursor->node);
		state->font_cursor_count++;
	}
done:
	free(text);
	efi_hii_font_catalog_free(&catalog);
	return status;
}

efi_status efi_hii_font_glyph_emit(
	efi_hii_database*state,const efi_hii_font_request*request,const efi_hii_render_glyph*glyph,
	const efi_graphics_output_blt_pixel*pixels,uintn_t output_address,uintn_t baseline_address
){
	size_t count=(size_t)glyph->cell.width*glyph->cell.height;
	uintn_t bitmap=0,metadata=0;
	efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,MAX(count,1)*sizeof(efi_graphics_output_blt_pixel),&bitmap);
	if(status!=EFI_SUCCESS)return status;
	status=efi_domain_allocate_pool(state->domain,efi_bs_data,sizeof(efi_image_output),&metadata);
	if(status!=EFI_SUCCESS){
		(void)efi_domain_free_pool(state->domain,bitmap);
		return status;
	}
	efi_graphics_output_blt_pixel*buffer=(void*)mm_phys_to_virt(bitmap);
	for(size_t i=0;i<count;i++)buffer[i]=pixels?pixels[i]:glyph->coverage[i]?request->foreground:request->background;
	efi_image_output output={.width=glyph->cell.width,.height=glyph->cell.height,.image={.bitmap=(void*)bitmap}};
	uintn_t baseline=glyph->cell.offset_y>0?glyph->cell.offset_y:0;
	if(mm_copy_to_user(state->domain->mm,metadata,&output,sizeof(output))||
		(baseline_address&&mm_copy_to_user(state->domain->mm,baseline_address,&baseline,sizeof(baseline)))||
		mm_copy_to_user(state->domain->mm,output_address,&metadata,sizeof(metadata))){
		(void)efi_domain_free_pool(state->domain,bitmap);
		(void)efi_domain_free_pool(state->domain,metadata);
		status=EFI_INVALID_PARAMETER;
	}else status=glyph->unknown?EFI_WARN_UNKNOWN_GLYPH:EFI_SUCCESS;
	return status;
}

efi_status efi_hii_font_get_glyph(efi_hii_database*state,const uint64_t*args){
	uintn_t existing=0;
	if(!efi_hii_output(state,args[3],sizeof(existing))||mm_copy_from_user(state->domain->mm,&existing,args[3],sizeof(existing))||existing)
		return EFI_INVALID_PARAMETER;
	if(args[4]&&!efi_hii_output(state,args[4],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	efi_hii_font_request request;
	efi_status status=efi_hii_font_request_read(state,args[2],&request);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_font_catalog catalog={0};
	efi_hii_render_glyph glyph={0};
	status=efi_hii_font_catalog_create(state,&catalog);
	if(status!=EFI_SUCCESS)goto done;
	status=efi_hii_font_render_glyph(&catalog,&request,(uint16_t)args[1],true,&glyph);
	if(status==EFI_SUCCESS)status=efi_hii_font_glyph_emit(state,&request,&glyph,NULL,args[3],args[4]);
done:
	free(glyph.coverage);
	efi_hii_font_catalog_free(&catalog);
	return status;
}

efi_status efi_hii_font_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_FONT_GET_INFO)return efi_hii_font_info(state,args);
	if(method==EFI_HII_FONT_GET_GLYPH)return efi_hii_font_get_glyph(state,args);
	return efi_hii_font_string(call,state,method,args);
}
