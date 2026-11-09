/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-ex-private.h"

bool efi_hii_font_ex_id_valid(efi_hii_string_package*package,uint64_t id){
	return package&&id<=UINT32_MAX&&efi_hii_string_resolve(package,(uint16_t)id)!=NULL;
}

efi_status efi_hii_font_ex_string_id_resolve(efi_hii_string_package*package,uint64_t id,efi_font_info**font){
	if(!package||!font||id>UINT32_MAX)return EFI_INVALID_PARAMETER;
	*font=NULL;
	efi_hii_string_entry*entry=efi_hii_string_resolve(package,(uint16_t)id);
	if(!entry)return EFI_NOT_FOUND;
	if(package->fonts[entry->font])*font=package->fonts[entry->font];
	return EFI_SUCCESS;
}

static void operation_release(efi_domain*domain,void*data,void*context){
	efi_hii_database*state=data;
	efi_hii_font_ex_call*operation=context;
	if(operation->notification)efi_hii_operation_release(domain,state,operation->notification);
	efi_hii_font_generator_release(domain,operation);
	if(operation->screen)(void)efi_domain_release_region(domain,operation->screen);
	efi_image_call_put(operation->screen_provider);
	if(operation->result)(void)efi_hii_font_text_complete(domain,operation->result,EFI_ABORTED);
	free(operation->canvas.bitmap);
	free(operation->coverage);
	free(operation->text);
	efi_hii_text_layout_free(&operation->layout);
	efi_hii_font_catalog_free(&operation->catalog);
	efi_hii_strings_free(&operation->strings);
	free(operation);
}

static efi_status finish_text(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_hii_font_text_result*result=operation->result;
	for(size_t i=0;i<operation->units;i++)if(result->columns[i]!=UINTN_MAX)result->columns[i]+=operation->x-operation->margin;
	if(result->row_address&&result->count){
		efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,result->count*sizeof(*result->rows),&result->pool);
		if(status!=EFI_SUCCESS)return status;
	}
	efi_image_input canvas=operation->canvas;
	uintn_t output=operation->output,x=operation->x-operation->margin,y=operation->y;
	uint32_t flags=EFI_HII_DRAW_FLAG_FORCE_OPAQUE;
	if(operation->flags&EFI_HII_DIRECT_TO_SCREEN)flags|=EFI_HII_DIRECT_TO_SCREEN;
	operation->canvas.bitmap=NULL;
	operation->result=NULL;
	efi_status status=efi_provider_call_unbind(call);
	bool transferred=false;
	if(status==EFI_SUCCESS)status=efi_hii_image_draw_masked(call,state,&canvas,NULL,flags,output,x,y,efi_hii_font_text_complete,result,&transferred);
	if(!transferred)status=efi_hii_font_text_complete(state->domain,result,status);
	free(canvas.bitmap);
	return status;
}

static efi_status screen_read(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_graphics_output_protocol protocol;
	uintn_t screen=(uintn_t)operation->destination.image.screen;
	if(mm_copy_from_user(state->domain->mm,&protocol,screen,sizeof(protocol)))return EFI_INVALID_PARAMETER;
	operation->screen_function=(uintn_t)protocol.blt;
	if(!efi_guest_address_valid(state->domain->mm,operation->screen_function))return EFI_INVALID_PARAMETER;
	efi_image_record*record=efi_provider_call_image_get(call,operation->screen_function);
	operation->screen_provider=efi_image_callback_pin(record);
	efi_image_unref(record);
	if(!operation->screen_provider)return EFI_ACCESS_DENIED;
	size_t bytes=(size_t)operation->canvas.width*operation->canvas.height*sizeof(*operation->canvas.bitmap);
	efi_status status=efi_domain_allocate_region(state->domain,efi_bs_data,bytes,VM_READ|VM_WRITE,&operation->screen);
	if(status!=EFI_SUCCESS)return status;
	uintn_t args[]={screen,mm_pinned_phys(operation->screen->memory),efi_blt_video_to_blt_buffer,
		operation->x-operation->margin,operation->y,0,0,operation->canvas.width,operation->canvas.height,
		operation->canvas.width*sizeof(efi_graphics_output_blt_pixel)};
	operation->phase=EFI_FONT_EX_READ_SCREEN;
	return efi_provider_call_upcall(call,operation->screen_provider,operation->screen_function,args,ARRAY_SIZE(args));
}

static efi_status prepare_canvas(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_status status=efi_hii_text_arrange(&operation->layout,MAX(operation->initial.size,1),operation->flags,operation->width);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=0;i<operation->units;i++)if(operation->layout.items[i].visible){
		int64_t left=operation->layout.items[i].x+operation->layout.items[i].glyph.cell.offset_x;
		if(left<0)operation->margin=MAX(operation->margin,MIN(operation->x,(uintn_t)-left));
	}
	operation->width=MAX(MIN(operation->width+operation->margin,operation->layout.width+operation->margin),1);
	operation->height=MAX(MIN(operation->height,operation->layout.height),1);
	operation->result=zalloc(sizeof(*operation->result));
	if(!operation->result)return EFI_OUT_OF_RESOURCES;
	bool id=operation->method==EFI_HII_FONT_STRING_ID_EX;
	operation->result->row_address=operation->args[id?9:7];
	operation->result->count_address=operation->args[id?10:8];
	operation->result->column_address=operation->args[id?11:9];
	status=efi_hii_font_text_paint(
		&operation->layout,&operation->initial,operation->flags,operation->width,operation->height,
		operation->margin,&operation->canvas,&operation->coverage,operation->result
	);
	if(status!=EFI_SUCCESS)return status;
	operation->index=0;
	operation->phase=EFI_FONT_EX_PAINT;
	if(operation->target){
		if(operation->flags&EFI_HII_DIRECT_TO_SCREEN)return screen_read(call,state,operation);
		uintn_t bitmap=(uintn_t)operation->destination.image.bitmap;
		for(size_t row=0;row<operation->height;row++){
			uintn_t source=bitmap+((operation->y+row)*operation->destination.width+operation->x-operation->margin)*sizeof(*operation->canvas.bitmap);
			if(source<bitmap)return EFI_INVALID_PARAMETER;
			if(mm_copy_from_user(
				state->domain->mm,operation->canvas.bitmap+row*operation->width,source,operation->width*sizeof(*operation->canvas.bitmap)
			))return EFI_INVALID_PARAMETER;
		}
	}else for(size_t i=0;i<operation->width*operation->height;i++)operation->canvas.bitmap[i]=operation->initial.background;
	return efi_hii_font_ex_advance(call,state,operation);
}

efi_status efi_hii_font_ex_advance(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	if(operation->phase==EFI_FONT_EX_PAINT){
		for(;operation->index<operation->units;operation->index++){
			size_t index=operation->index;
			if(operation->result->columns[index]==UINTN_MAX)continue;
			efi_hii_text_item*item=operation->layout.items+index;
			bool external=operation->external[index]&&operation->external[index]->selected;
			efi_hii_font_paint_item(&operation->layout,item,operation->flags,operation->margin,&operation->canvas,operation->coverage,external);
			if(external)return efi_hii_font_generator_draw(call,state,operation);
		}
		return finish_text(call,state,operation);
	}
	for(;operation->index<operation->units;operation->index++){
		size_t index=operation->index;
		efi_hii_text_item*item=operation->layout.items+index;
		if(!operation->single&&!efi_hii_text_character(
			&operation->current,operation->text,index,operation->units,operation->package,operation->flags,item
		))continue;
		if(operation->single){
			item->foreground=operation->current.foreground;
			item->background=operation->current.background;
		}
		efi_status status;
		if(operation->geometry){
			status=efi_hii_font_glyph_metrics(&operation->catalog,&operation->current,operation->text[index],&item->glyph.cell);
			if(status==EFI_SUCCESS){
				if(mm_copy_to_user(state->domain->mm,operation->args[3],&item->glyph.cell,sizeof(item->glyph.cell)))return EFI_INVALID_PARAMETER;
				return EFI_SUCCESS;
			}
		}else{
			status=efi_hii_font_render_glyph(&operation->catalog,&operation->current,operation->text[index],false,&item->glyph);
			if(status==EFI_SUCCESS){
				if(operation->single)return efi_hii_font_glyph_emit(state,&operation->initial,&item->glyph,NULL,operation->args[3],operation->args[4]);
				item->visible=true;
				operation->charge+=(size_t)item->glyph.cell.width*item->glyph.cell.height;
				if(operation->charge>EFI_HII_FONT_METADATA_LIMIT)return EFI_OUT_OF_RESOURCES;
				continue;
			}
		}
		if(status!=EFI_UNSUPPORTED&&status!=EFI_NOT_FOUND)return status;
		status=efi_hii_font_generator_begin(call,state,operation);
		if(status!=EFI_NOT_READY)return status;
	}
	if(operation->single){
		efi_hii_text_item*item=operation->layout.items;
		if(!item->visible)return EFI_NOT_FOUND;
		return efi_hii_font_glyph_emit(state,&operation->initial,&item->glyph,NULL,operation->args[3],operation->args[4]);
	}
	return prepare_canvas(call,state,operation);
}

static efi_status operation_resume(efi_provider_call*call,void*data,void*context,efi_status status){
	efi_hii_database*state=data;
	efi_hii_font_ex_call*operation=context;
	if(operation->phase==EFI_FONT_EX_NOTIFY)return efi_hii_font_generated_resume(call,state,operation);
	if(operation->phase==EFI_FONT_EX_READ_SCREEN){
		if(status!=EFI_SUCCESS)return status;
		size_t bytes=operation->width*operation->height*sizeof(*operation->canvas.bitmap);
		memcpy(operation->canvas.bitmap,mm_pinned_data(operation->screen->memory),bytes);
		operation->phase=EFI_FONT_EX_PAINT;
		return efi_hii_font_ex_advance(call,state,operation);
	}
	return efi_hii_font_generator_resume(call,state,operation,status);
}

static const efi_provider_continuation_ops operation_ops={.resume=operation_resume,.release=operation_release};

static efi_status text_arguments(efi_hii_database*state,efi_hii_font_ex_call*operation){
	const uint64_t*args=operation->args;
	bool id=operation->method==EFI_HII_FONT_STRING_ID_EX;
	operation->flags=args[1];
	uint32_t flags=operation->flags;
	operation->output=args[id?6:4];
	operation->x=args[id?7:5];
	operation->y=args[id?8:6];
	uintn_t row=args[id?9:7],count=args[id?10:8];
	if(flags&~UINT32_C(0xff)||((flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_CLIP_CLEAN_Y))&&!(flags&EFI_HII_OUT_FLAG_CLIP))||
		((flags&EFI_HII_OUT_FLAG_WRAP)&&(flags&EFI_HII_OUT_FLAG_CLIP_CLEAN_X)))return EFI_INVALID_PARAMETER;
	if(!efi_hii_output(state,operation->output,sizeof(uintn_t))||(row&&!count))return EFI_INVALID_PARAMETER;
	if((row&&!efi_hii_output(state,row,sizeof(uintn_t)))||(count&&!efi_hii_output(state,count,sizeof(uintn_t))))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(state->domain->mm,&operation->target,operation->output,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(!operation->target&&(flags&(EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_WRAP|EFI_HII_OUT_FLAG_TRANSPARENT|EFI_HII_DIRECT_TO_SCREEN)))
		return EFI_INVALID_PARAMETER;
	operation->width=operation->height=UINT16_MAX;
	if(operation->target){
		if(mm_copy_from_user(state->domain->mm,&operation->destination,operation->target,sizeof(operation->destination))||
			operation->x>=operation->destination.width||operation->y>=operation->destination.height)return EFI_INVALID_PARAMETER;
		operation->width=operation->destination.width-operation->x;
		operation->height=operation->destination.height-operation->y;
	}
	efi_status status;
	if(id)status=efi_hii_font_string_resolve(state,args,&operation->strings,&operation->package,&operation->text,&operation->units);
	else status=efi_hii_font_text_read(state,args[2],&operation->text,&operation->units);
	if(status!=EFI_SUCCESS)return status;
	uintn_t columns=args[id?11:9];
	if(columns&&!efi_hii_output(state,columns,operation->units*sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(id&&!args[5]){
		efi_font_info*font=NULL;
		(void)efi_hii_font_ex_string_id_resolve(operation->package,args[3],&font);
		if(font){
			operation->initial.size=font->size;
			operation->initial.style=font->style;
			memcpy(operation->initial.name,font->name,(wcslen(font->name)+1)*sizeof(char16));
		}
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_font_ex_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_FONT_GET_INFO_EX)return efi_hii_font_info(state,args);
	efi_hii_font_ex_call*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->method=method;
	operation->single=method==EFI_HII_FONT_GET_GLYPH_EX||method==EFI_HII_FONT_GET_GLYPH_INFO;
	operation->geometry=method==EFI_HII_FONT_GET_GLYPH_INFO;
	unsigned count=operation->geometry?4:operation->single?5:method==EFI_HII_FONT_STRING_ID_EX?12:10;
	memcpy(operation->args,args,count*sizeof(*args));
	efi_status status=efi_provider_call_bind(call,&operation_ops,operation);
	if(status!=EFI_SUCCESS){
		free(operation);
		return status;
	}
	status=efi_hii_font_request_read(state,args[operation->single?2:method==EFI_HII_FONT_STRING_ID_EX?5:3],&operation->initial);
	if(status!=EFI_SUCCESS)return status;
	if(operation->single){
		if(operation->geometry){
			if(!args[2]||!efi_hii_output(state,args[3],sizeof(efi_hii_glyph_info)))return EFI_INVALID_PARAMETER;
		}else{
			uintn_t existing=0;
			if(!efi_hii_output(state,args[3],sizeof(existing))||mm_copy_from_user(state->domain->mm,&existing,args[3],sizeof(existing))||existing)
				return EFI_INVALID_PARAMETER;
			if(args[4]&&!efi_hii_output(state,args[4],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
		}
		operation->text=malloc(sizeof(char16));
		if(!operation->text)return EFI_OUT_OF_RESOURCES;
		operation->text[0]=(char16)args[1];
		operation->units=1;
	}else if((status=text_arguments(state,operation))!=EFI_SUCCESS)return status;
	operation->current=operation->initial;
	status=efi_hii_font_catalog_snapshot(state,&operation->catalog);
	if(status!=EFI_SUCCESS)return status;
	status=efi_hii_text_initialize(operation->units,&operation->layout);
	if(status!=EFI_SUCCESS)return status;
	operation->external=calloc(MAX(operation->units,1),sizeof(*operation->external));
	if(!operation->external)return EFI_OUT_OF_RESOURCES;
	status=efi_domain_allocate_region(state->domain,efi_bs_data,sizeof(efi_hii_font_generator_args),VM_READ|VM_WRITE,&operation->parameters);
	if(status!=EFI_SUCCESS)return status;
	return efi_hii_font_ex_advance(call,state,operation);
}
