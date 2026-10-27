/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-ex-private.h"

static const efi_guid generator_guid=EFI_HII_FONT_GLYPH_GENERATOR_PROTOCOL_GUID;

void efi_hii_font_generator_release(efi_domain*domain,efi_hii_font_ex_call*operation){
	if(operation->external)for(size_t i=0;i<operation->units;i++){
		efi_hii_external_glyph*external=operation->external[i];
		if(!external)continue;
		efi_image_call_put(external->provider);
		efi_image_call_put(external->raster_provider);
		free(external->raw);
		free(external);
	}
	free(operation->external);
	free(operation->views);
	if(operation->parameters)(void)efi_domain_release_region(domain,operation->parameters);
	if(operation->raw)(void)efi_domain_release_region(domain,operation->raw);
	if(operation->scratch)(void)efi_domain_release_region(domain,operation->scratch);
}

static bool unchanged(efi_hii_database*state,const efi_hii_external_glyph*external){
	efi_protocol_view current;
	return efi_protocol_view_get(state->domain,external->view.handle,&generator_guid,&current)==EFI_SUCCESS&&
		current.interface==external->view.interface&&current.sequence==external->view.sequence;
}

static void information(efi_hii_font_ex_call*operation){
	efi_hii_font_generator_args*parameters=mm_pinned_data(operation->parameters->memory);
	efi_hii_font_request*request=&operation->external[operation->index]->request;
	parameters->font.foreground=request->foreground;
	parameters->font.background=request->background;
	parameters->font.mask=request->mask;
	parameters->font.style=request->style;
	parameters->font.size=request->size;
	memcpy(parameters->font.name,request->name,sizeof(request->name));
}

static efi_status invoke(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_hii_external_glyph*external=operation->external[operation->index];
	if(!unchanged(state,external))return EFI_MEDIA_CHANGED;
	efi_hii_font_glyph_generator_protocol protocol;
	if(mm_copy_from_user(state->domain->mm,&protocol,external->view.interface,sizeof(protocol)))return EFI_INVALID_PARAMETER;
	uintn_t address=mm_pinned_phys(operation->parameters->memory);
	uintn_t function;
	uintn_t args[8]={external->view.interface,operation->text[operation->index],address+offsetof(efi_hii_font_generator_args,font),0};
	unsigned count=4;
	information(operation);
	if(operation->phase==EFI_FONT_EX_GENERATE){
		function=(uintn_t)protocol.generate_glyph;
		args[3]=mm_pinned_phys(operation->raw->memory);
		memzero(mm_pinned_data(operation->raw->memory),sizeof(efi_hii_gibt_variability_block));
	}else{
		function=(uintn_t)protocol.generate_glyph_image;
		args[1]=address+offsetof(efi_hii_font_generator_args,cell);
		args[2]=mm_pinned_phys(operation->raw->memory)+sizeof(efi_hii_gibt_variability_block);
		args[3]=address+offsetof(efi_hii_font_generator_args,font);
		args[4]=address+offsetof(efi_hii_font_generator_args,image);
		args[5]=address+offsetof(efi_hii_font_generator_args,x);
		args[6]=address+offsetof(efi_hii_font_generator_args,y);
		args[7]=operation->phase!=EFI_FONT_EX_PAINT||(operation->flags&EFI_HII_OUT_FLAG_TRANSPARENT);
		count=8;
	}
	if(!efi_guest_address_valid(state->domain->mm,function))return EFI_INVALID_PARAMETER;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	efi_image_record**pin=operation->phase==EFI_FONT_EX_GENERATE?&external->provider:&external->raster_provider;
	if(*pin!=record){
		efi_image_record*next=efi_image_callback_pin(record);
		if(!next){
			efi_image_unref(record);
			return EFI_ACCESS_DENIED;
		}
		efi_image_call_put(*pin);
		*pin=next;
	}
	efi_status status=EFI_ACCESS_DENIED;
	if(*pin)status=efi_provider_call_upcall(call,record,function,args,count);
	efi_image_unref(record);
	return status;
}

static efi_status draw_prepare(efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_hii_external_glyph*external=operation->external[operation->index];
	efi_hii_variable_glyph raw;
	efi_status status=efi_hii_variable_glyph_read(external->raw,external->size,&raw);
	if(status!=EFI_SUCCESS)return status;
	size_t bytes=(size_t)raw.cell.width*raw.cell.height*sizeof(efi_graphics_output_blt_pixel);
	if(operation->scratch){
		status=efi_domain_release_region(state->domain,operation->scratch);
		if(status!=EFI_SUCCESS)return status;
		operation->scratch=NULL;
	}
	status=efi_domain_allocate_region(state->domain,efi_bs_data,MAX(bytes,1),VM_READ|VM_WRITE,&operation->scratch);
	if(status!=EFI_SUCCESS)return status;
	memcpy(mm_pinned_data(operation->raw->memory),external->raw,external->size);
	efi_hii_font_generator_args*parameters=mm_pinned_data(operation->parameters->memory);
	parameters->cell=raw.cell;
	parameters->x=-raw.cell.offset_x;
	parameters->y=raw.cell.height+raw.cell.offset_y;
	parameters->image=(efi_image_output){.width=raw.cell.width,.height=raw.cell.height,
		.image={.bitmap=(void*)mm_pinned_phys(operation->scratch->memory)}};
	return EFI_SUCCESS;
}

static efi_status next_generator(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_hii_external_glyph*external=operation->external[operation->index];
	efi_image_call_put(external->provider);
	efi_image_call_put(external->raster_provider);
	external->provider=NULL;
	external->raster_provider=NULL;
	for(;operation->cursor<operation->count;operation->cursor++){
		external->view=operation->views[operation->cursor];
		if(!unchanged(state,external))continue;
		if(external->raw){
			operation->phase=EFI_FONT_EX_PROBE_DARK;
			efi_status status=draw_prepare(state,operation);
			if(status!=EFI_SUCCESS)return status;
			memzero(mm_pinned_data(operation->scratch->memory),mm_pinned_size(operation->scratch->memory));
		}else operation->phase=EFI_FONT_EX_GENERATE;
		return invoke(call,state,operation);
	}
	/* No generator supports this glyph; preserve the base replacement/ignore policy. */
	if(operation->geometry)return EFI_UNSUPPORTED;
	efi_hii_text_item*item=operation->layout.items+operation->index;
	efi_status status=efi_hii_font_render_glyph(
		&operation->catalog,&operation->current,operation->text[operation->index],!(operation->flags&EFI_HII_IGNORE_IF_NO_GLYPH),&item->glyph
	);
	if(status==EFI_NOT_FOUND&&(operation->flags&EFI_HII_IGNORE_IF_NO_GLYPH))status=EFI_SUCCESS;
	else if(status==EFI_SUCCESS)item->visible=true;
	if(status!=EFI_SUCCESS)return status;
	operation->phase=EFI_FONT_EX_SCAN;
	return EFI_NOT_READY;
}

efi_status efi_hii_font_generator_begin(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	if(sizeof(efi_hii_external_glyph)>EFI_HII_FONT_METADATA_LIMIT-operation->charge)return EFI_OUT_OF_RESOURCES;
	operation->charge+=sizeof(efi_hii_external_glyph);
	efi_hii_external_glyph*external=zalloc(sizeof(*external));
	if(!external)return EFI_OUT_OF_RESOURCES;
	operation->external[operation->index]=external;
	external->request=operation->current;
	const efi_hii_font_choice*choice=efi_hii_font_select(&operation->catalog,&operation->current);
	const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(&operation->catalog,choice,operation->text[operation->index]);
	if(choice){
		memcpy(external->request.name,choice->package->name,(wcslen(choice->package->name)+1)*sizeof(char16));
		if(operation->current.mask&EFI_FONT_INFO_ANY_SIZE)external->request.size=choice->package->cell.height;
		if(operation->current.mask&EFI_FONT_INFO_ANY_STYLE)external->request.style=choice->package->style;
	}else{
		if(external->request.mask&EFI_FONT_INFO_ANY_FONT)memcpy(external->request.name,L"sysdefault",sizeof(L"sysdefault"));
		if(external->request.mask&EFI_FONT_INFO_ANY_SIZE)external->request.size=EFI_GLYPH_HEIGHT;
		if(external->request.mask&EFI_FONT_INFO_ANY_STYLE)external->request.style=0;
		if(wcscmp(external->request.name,L"sysdefault")||external->request.size!=EFI_GLYPH_HEIGHT||external->request.style)glyph=NULL;
	}
	/* A private encoded glyph needs native generation at the requested identity;
	 * scaling preblended pixels would reuse the wrong destination backdrop. */
	if(choice&&((external->request.size!=choice->package->cell.height)||(external->request.style!=choice->package->style)))glyph=NULL;
	if(glyph&&glyph->encoding==EFI_HII_GLYPH_VARIABLE){
		external->size=sizeof(efi_hii_gibt_variability_block)+glyph->size;
		if(external->size>EFI_HII_FONT_METADATA_LIMIT-operation->charge)return EFI_OUT_OF_RESOURCES;
		operation->charge+=external->size;
		external->raw=malloc(external->size);
		if(!external->raw)return EFI_OUT_OF_RESOURCES;
		efi_hii_gibt_variability_block header={{EFI_HII_GIBT_GLYPH_VARIABILITY},glyph->cell,glyph->bits,{}};
		memcpy(external->raw,&header,sizeof(header));
		memcpy(external->raw+sizeof(header),glyph->bitmap,glyph->size);
		operation->layout.items[operation->index].glyph.cell=glyph->cell;
		efi_status status=efi_hii_font_glyph_metrics(
			&operation->catalog,&operation->current,operation->text[operation->index],&operation->layout.items[operation->index].glyph.cell
		);
		if(status!=EFI_SUCCESS)return status;
	}
	if(!operation->raw){
		efi_status status=efi_domain_allocate_region(state->domain,efi_bs_data,EFI_HII_DATABASE_LIST_LIMIT,VM_READ|VM_WRITE,&operation->raw);
		if(status!=EFI_SUCCESS)return status;
	}
	if(!operation->views){
		operation->views=calloc(EFI_PROTOCOL_LIMIT,sizeof(*operation->views));
		if(!operation->views)return EFI_OUT_OF_RESOURCES;
	}
	efi_status status=efi_protocol_views(state->domain,&generator_guid,operation->views,EFI_PROTOCOL_LIMIT,&operation->count);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=1;i<operation->count;i++){
		efi_protocol_view current=operation->views[i];
		size_t at=i;
		while(at&&operation->views[at-1].sequence>current.sequence){
			operation->views[at]=operation->views[at-1];
			at--;
		}
		operation->views[at]=current;
	}
	operation->cursor=0;
	return next_generator(call,state,operation);
}

static efi_status probe(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_status status=draw_prepare(state,operation);
	if(status!=EFI_SUCCESS)return status;
	memzero(mm_pinned_data(operation->scratch->memory),mm_pinned_size(operation->scratch->memory));
	operation->phase=EFI_FONT_EX_PROBE_DARK;
	return invoke(call,state,operation);
}

static void placement(const efi_hii_font_ex_call*operation,int64_t*left,int64_t*top){
	const efi_hii_text_item*item=operation->layout.items+operation->index;
	const efi_hii_text_row*row=operation->layout.rows+item->row;
	*left=item->x+item->glyph.cell.offset_x+(int64_t)operation->margin;
	*top=(int64_t)row->y+row->ascent-item->glyph.cell.height-item->glyph.cell.offset_y;
}

efi_status efi_hii_font_generator_draw(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_status status=draw_prepare(state,operation);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_font_generator_args*parameters=mm_pinned_data(operation->parameters->memory);
	efi_graphics_output_blt_pixel*pixels=mm_pinned_data(operation->scratch->memory);
	efi_hii_text_item*item=operation->layout.items+operation->index;
	int64_t left=0,top=0;
	if(!operation->single)placement(operation,&left,&top);
	for(size_t y=0;y<parameters->image.height;y++)for(size_t x=0;x<parameters->image.width;x++){
		int64_t px=left+x*item->glyph.cell.width/MAX(parameters->image.width,1);
		int64_t py=top+y*item->glyph.cell.height/MAX(parameters->image.height,1);
		pixels[y*parameters->image.width+x]=item->background;
		if(!operation->single&&px>=0&&py>=0&&px<operation->canvas.width&&py<operation->canvas.height)
			pixels[y*parameters->image.width+x]=operation->canvas.bitmap[py*operation->canvas.width+px];
	}
	operation->phase=EFI_FONT_EX_PAINT;
	return invoke(call,state,operation);
}

efi_status efi_hii_font_generator_resume(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation,efi_status status){
	efi_hii_external_glyph*external=operation->external[operation->index];
	if(!unchanged(state,external))return EFI_MEDIA_CHANGED;
	if(status==EFI_UNSUPPORTED&&!external->selected){
		operation->cursor++;
		status=next_generator(call,state,operation);
		if(status!=EFI_NOT_READY)return status;
		operation->index++;
		return efi_hii_font_ex_advance(call,state,operation);
	}
	if(status!=EFI_SUCCESS)return status;
	efi_hii_text_item*item=operation->layout.items+operation->index;
	if(operation->phase==EFI_FONT_EX_GENERATE){
		if(!external->generated){
			efi_hii_variable_glyph glyph;
			status=efi_hii_variable_glyph_read(mm_pinned_data(operation->raw->memory),EFI_HII_DATABASE_LIST_LIMIT,&glyph);
			if(status!=EFI_SUCCESS)return status;
			if(glyph.block_size>EFI_HII_FONT_METADATA_LIMIT-operation->charge)return EFI_OUT_OF_RESOURCES;
			operation->charge+=glyph.block_size;
			external->raw=malloc(glyph.block_size);
			if(!external->raw)return EFI_OUT_OF_RESOURCES;
			external->size=glyph.block_size;
			memcpy(external->raw,mm_pinned_data(operation->raw->memory),glyph.block_size);
			external->generated=external->selected=true;
			item->glyph.cell=glyph.cell;
			return efi_hii_font_generated_publish(call,state,operation);
		}
		if(operation->geometry){
			if(mm_copy_to_user(state->domain->mm,operation->args[3],&item->glyph.cell,sizeof(item->glyph.cell)))return EFI_INVALID_PARAMETER;
			return EFI_SUCCESS;
		}
		return probe(call,state,operation);
	}
	efi_hii_font_generator_args*parameters=mm_pinned_data(operation->parameters->memory);
	efi_hii_variable_glyph raw;
	status=efi_hii_variable_glyph_read(external->raw,external->size,&raw);
	if(status!=EFI_SUCCESS)return status;
	if(parameters->image.width!=raw.cell.width||parameters->image.height!=raw.cell.height||
		(uintn_t)parameters->image.image.bitmap!=mm_pinned_phys(operation->scratch->memory))return EFI_INVALID_PARAMETER;
	external->selected=true;
	efi_graphics_output_blt_pixel*pixels=mm_pinned_data(operation->scratch->memory);
	size_t width=item->glyph.cell.width,height=item->glyph.cell.height;
	if(operation->phase==EFI_FONT_EX_PAINT){
		if(operation->single){
			efi_graphics_output_blt_pixel*scaled=malloc(MAX(width*height,1)*sizeof(*scaled));
			if(!scaled)return EFI_OUT_OF_RESOURCES;
			for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++)
				scaled[y*width+x]=pixels[(y*raw.cell.height/height)*raw.cell.width+x*raw.cell.width/width];
			status=efi_hii_font_glyph_emit(state,&operation->initial,&item->glyph,scaled,operation->args[3],operation->args[4]);
			free(scaled);
			return status;
		}
		int64_t left,top;
		placement(operation,&left,&top);
		for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
			int64_t px=left+x,py=top+y;
			if(px<0||py<0||px>=operation->canvas.width||py>=operation->canvas.height)continue;
			operation->canvas.bitmap[py*operation->canvas.width+px]=pixels[(y*raw.cell.height/height)*raw.cell.width+x*raw.cell.width/width];
		}
		operation->index++;
		return efi_hii_font_ex_advance(call,state,operation);
	}
	if(!item->glyph.coverage){
		if(width*height>EFI_HII_FONT_METADATA_LIMIT-operation->charge)return EFI_OUT_OF_RESOURCES;
		operation->charge+=width*height;
		item->glyph.coverage=calloc(MAX(width*height,1),1);
		if(!item->glyph.coverage)return EFI_OUT_OF_RESOURCES;
	}
	bool light=operation->phase==EFI_FONT_EX_PROBE_LIGHT;
	for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
		efi_graphics_output_blt_pixel p=pixels[(y*raw.cell.height/height)*raw.cell.width+x*raw.cell.width/width];
		bool changed=light?p.red!=255||p.green!=255||p.blue!=255:p.red||p.green||p.blue;
		if(!changed)continue;
		item->glyph.coverage[y*width+x]=255;
		item->glyph.ink_right=MAX(item->glyph.ink_right,x+1);
		item->glyph.ink_bottom=MAX(item->glyph.ink_bottom,y+1);
	}
	if(!light){
		operation->phase=EFI_FONT_EX_PROBE_LIGHT;
		status=draw_prepare(state,operation);
		if(status!=EFI_SUCCESS)return status;
		memset(mm_pinned_data(operation->scratch->memory),255,(size_t)raw.cell.width*raw.cell.height*sizeof(*pixels));
		return invoke(call,state,operation);
	}
	item->visible=true;
	if(operation->single)return efi_hii_font_generator_draw(call,state,operation);
	operation->index++;
	operation->phase=EFI_FONT_EX_SCAN;
	return efi_hii_font_ex_advance(call,state,operation);
}
