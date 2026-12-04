/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"form-browser-private.h"
#include"config-private.h"
#include"../call-private.h"
#include"../../execution/execution-private.h"
#include<kernel/crypt/crypto.h>

typedef struct browser_storage_revision{
	efi_hii_ifr_question*question;
	uint64_t revision;
}browser_storage_revision;

typedef struct efi_hii_browser_storage{
	list*cursor;
	efi_hii_ifr_store*store;
	efi_hii_ifr_form*form;
	efi_hii_ifr_question*question;
	efi_memory_region*request;
	efi_memory_region*outputs;
	uint8_t*snapshot;
	browser_storage_revision*revisions;
	size_t revision_count;
	size_t snapshot_size;
	size_t units;
	bool route;
}efi_hii_browser_storage;

static size_t width(const efi_hii_ifr_question*question){
	return question->buffer?question->buffer_size:question->width;
}

static const void*value(const efi_hii_ifr_question*question){
	return question->text?(void*)question->text:question->buffer?
		(void*)question->buffer:(void*)&question->value;
}

static bool selected(const efi_hii_browser_storage*operation,const efi_hii_ifr_form*form,
	const efi_hii_ifr_question*question){
	return (!operation->form||operation->form==form)&&
		(!operation->question||operation->question==question);
}

static bool stage_selected(efi_hii_browser_session*session,const efi_hii_browser_storage*operation,
	const efi_hii_ifr_form*form,const efi_hii_ifr_question*question){
	if(!question->changed||!selected(operation,form,question))return false;
	efi_hii_ifr_eval eval={.set=session->set,.form=form,.current=question,.budget=EFI_HII_IFR_EXPR_LIMIT};
	efi_hii_ifr_display_state state=efi_hii_ifr_question_state(&eval,question);
	return state!=EFI_HII_IFR_DISPLAY_SUPPRESS&&state!=EFI_HII_IFR_DISPLAY_DISABLE;
}

static efi_status hex(efi_hii_config_buffer*buffer,size_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[sizeof(value)*2];
	size_t count=0;
	do{text[ARRAY_SIZE(text)-++count]=digits[value&15];value>>=4;}while(value);
	return efi_hii_config_append(buffer,text+ARRAY_SIZE(text)-count,count);
}

static efi_status byte_append(efi_hii_config_buffer*buffer,uint8_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[]={digits[value>>4],digits[value&15]};
	return efi_hii_config_append(buffer,text,ARRAY_SIZE(text));
}

static efi_hii_ifr_question*earlier_name(efi_hii_browser_session*session,
	const efi_hii_ifr_store*store,const efi_hii_ifr_question*target){
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question==target)return NULL;
			if(question->store==store->id&&question->var_name&&width(question)&&
				!wcscmp(question->var_name,target->var_name))return question;
		}
	}
	return NULL;
}

static efi_status names_layout(efi_hii_browser_session*session,efi_hii_ifr_store*store){
	if(store->kind!=EFI_HII_VARSTORE_NAME_VALUE)return EFI_SUCCESS;
	if(store->data)return EFI_SUCCESS;
	size_t size=0;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question->store!=store->id||!width(question))continue;
			if(!question->var_name||!question->var_name[0])
				return EFI_INVALID_PARAMETER;
			efi_hii_ifr_question*earlier=earlier_name(session,store,question);
			if(earlier){
				if(width(question)!=width(earlier)||!!question->text!=!!earlier->text)
					return EFI_UNSUPPORTED;
				question->offset=earlier->offset;
				continue;
			}
			if(width(question)>UINT16_MAX-size)return EFI_INVALID_PARAMETER;
			question->offset=size;
			size+=width(question);
		}
	}
	store->size=size;
	if(size){
		store->data=zalloc(size);
		if(!store->data)return EFI_OUT_OF_RESOURCES;
	}
	store->loaded=true;
	return EFI_SUCCESS;
}

void efi_hii_browser_storage_release(efi_hii_browser_session*session){
	efi_hii_browser_storage*operation=session->storage;
	if(!operation)return;
	efi_domain*domain=session->hii->domain;
	if(operation->outputs){
		uintn_t*outputs=mm_pinned_data(operation->outputs->memory);
		if(outputs[1])(void)efi_domain_free_pool(domain,outputs[1]);
		(void)efi_domain_release_region(domain,operation->outputs);
	}
	if(operation->request)(void)efi_domain_release_region(domain,operation->request);
	if(operation->snapshot)crypto_memzero(operation->snapshot,operation->snapshot_size);
	free(operation->snapshot);
	free(operation->revisions);
	free(operation);
	session->storage=NULL;
}

bool efi_hii_browser_storage_routing(const efi_hii_browser_session*session){
	return session->storage&&session->storage->route;
}

static efi_status storage_snapshot(efi_hii_browser_session*session,efi_hii_browser_storage*operation){
	efi_hii_ifr_store*store=operation->store;
	if(!store->loaded||!store->data)return EFI_DEVICE_ERROR;
	operation->snapshot=malloc(store->size);
	if(!operation->snapshot)return EFI_OUT_OF_RESOURCES;
	operation->snapshot_size=store->size;
	memcpy(operation->snapshot,store->data,store->size);
	size_t count=0,selected_count=0;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question->store!=store->id||!width(question))continue;
			count++;
			if(stage_selected(session,operation,form,question))selected_count++;
		}
	}
	if(!selected_count)return EFI_NOT_FOUND;
	operation->revisions=calloc(count,sizeof(*operation->revisions));
	if(!operation->revisions)return EFI_OUT_OF_RESOURCES;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question->store!=store->id||!width(question))continue;
			size_t size=width(question);
			if(question->offset>store->size||size>store->size-question->offset)return EFI_DEVICE_ERROR;
			operation->revisions[operation->revision_count++]=(browser_storage_revision){question,question->revision};
			if(stage_selected(session,operation,form,question))
				memcpy(operation->snapshot+question->offset,value(question),size);
		}
	}
	return EFI_SUCCESS;
}

static efi_status storage_body(efi_hii_browser_session*session,efi_hii_browser_storage*operation,
	efi_hii_config_buffer*buffer){
	efi_hii_ifr_store*store=operation->store;
	if(store->kind==EFI_HII_VARSTORE_BUFFER){
		efi_status status=efi_hii_config_append(buffer,L"&OFFSET=0&WIDTH=",16);
		if(status==EFI_SUCCESS)status=hex(buffer,store->size);
		if(status==EFI_SUCCESS&&operation->route)status=efi_hii_config_append(buffer,L"&VALUE=",7);
		for(size_t i=store->size;status==EFI_SUCCESS&&operation->route&&i;i--)
			status=byte_append(buffer,operation->snapshot[i-1]);
		return status;
	}
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question->store!=store->id||!width(question))continue;
			if(earlier_name(session,store,question))continue;
			efi_status status=efi_hii_config_append(buffer,L"&",1);
			if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,question->var_name,wcslen(question->var_name));
			if(status==EFI_SUCCESS&&operation->route)status=efi_hii_config_append(buffer,L"=",1);
			if(operation->route&&question->text){
				for(size_t i=0;status==EFI_SUCCESS&&i<width(question)/sizeof(char16);i++){
					char16 unit;
					memcpy(&unit,operation->snapshot+question->offset+i*sizeof(unit),sizeof(unit));
					if(!unit)break;
					status=byte_append(buffer,unit>>8);
					if(status==EFI_SUCCESS)status=byte_append(buffer,unit);
				}
			}else for(size_t i=width(question);status==EFI_SUCCESS&&operation->route&&i;i--)
				status=byte_append(buffer,operation->snapshot[question->offset+i-1]);
			if(status!=EFI_SUCCESS)return status;
		}
	}
	return EFI_SUCCESS;
}

static efi_status storage_begin(efi_provider_call*call,efi_hii_browser_session*session,
	efi_hii_browser_storage*operation){
	efi_domain*domain=session->hii->domain;
	static const efi_guid routing_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
	static const efi_guid access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID;
	efi_protocol_view access_view,path_view,routing_view;
	efi_status status=efi_protocol_view_get(domain,session->set->driver,&access_guid,&access_view);
	if(status!=EFI_SUCCESS)return status;
	status=efi_protocol_view_get(domain,session->set->driver,&gEfiDevicePathProtocolGuid,&path_view);
	if(status!=EFI_SUCCESS)return status;
	void*path=NULL;
	size_t path_size=0;
	status=efi_protocol_read_path(domain,path_view.interface,&path,&path_size);
	efi_hii_config_buffer buffer={0};
	if(status==EFI_SUCCESS)status=efi_hii_config_header_build(&buffer,operation->store,path,path_size);
	free(path);
	if(status==EFI_SUCCESS)status=storage_body(session,operation,&buffer);
	if(status==EFI_SUCCESS)status=efi_protocol_view_first(domain,&routing_guid,&routing_view);
	efi_hii_config_routing_protocol routing;
	if(status==EFI_SUCCESS&&mm_copy_from_user(domain->mm,&routing,routing_view.interface,sizeof(routing)))
		status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS)status=efi_domain_allocate_region(domain,efi_bs_data,
		(buffer.units+1)*sizeof(char16),VM_READ,&operation->request);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_region(domain,efi_bs_data,
		2*sizeof(uintn_t),VM_READ|VM_WRITE,&operation->outputs);
	if(status==EFI_SUCCESS){
		memcpy(mm_pinned_data(operation->request->memory),buffer.text,(buffer.units+1)*sizeof(char16));
		memzero(mm_pinned_data(operation->outputs->memory),2*sizeof(uintn_t));
		operation->units=buffer.units;
		uintn_t function=operation->route?(uintn_t)routing.route_config:(uintn_t)routing.extract_config;
		efi_image_record*image=efi_provider_call_image_get(call,function);
		uintn_t arguments[]={routing_view.interface,mm_pinned_phys(operation->request->memory),
			mm_pinned_phys(operation->outputs->memory),mm_pinned_phys(operation->outputs->memory)+sizeof(uintn_t)};
		status=image?efi_provider_call_upcall(call,image,function,arguments,operation->route?3:4):EFI_ACCESS_DENIED;
		efi_image_unref(image);
	}
	if(buffer.text)crypto_memzero(buffer.text,buffer.units*sizeof(char16));
	free(buffer.text);
	return status==EFI_SUCCESS?EFI_NOT_READY:status;
}

static efi_status storage_advance(efi_provider_call*call,efi_hii_browser_session*session){
	efi_hii_browser_storage*operation=session->storage;
	while(operation->cursor){
		operation->store=container_of(operation->cursor,efi_hii_ifr_store,node);
		operation->cursor=list_next(operation->cursor);
		if(operation->store->kind==EFI_HII_VARSTORE_EFI)continue;
		if(operation->store->kind==EFI_HII_VARSTORE_NAME_VALUE){
			mutex_lock_uninterruptible(&session->lock);
			efi_status layout=names_layout(session,operation->store);
			mutex_unlock(&session->lock);
			if(layout!=EFI_SUCCESS)return layout;
		}
		if(operation->route&&!operation->store->size)continue;
		mutex_lock_uninterruptible(&session->lock);
		efi_status status=operation->route?storage_snapshot(session,operation):names_layout(session,operation->store);
		mutex_unlock(&session->lock);
		if(status==EFI_NOT_FOUND){
			if(operation->snapshot)crypto_memzero(operation->snapshot,operation->snapshot_size);
			free(operation->snapshot);
			operation->snapshot=NULL;
			operation->snapshot_size=0;
			continue;
		}
		if(status!=EFI_SUCCESS)return status;
		if(!operation->store->size)continue;
		return storage_begin(call,session,operation);
	}
	return EFI_SUCCESS;
}

static efi_status storage_parse(efi_hii_browser_session*session,efi_hii_browser_storage*operation,
	const char16*text,size_t units){
	efi_hii_config_header header={0};
	size_t error=0;
	efi_status status=efi_hii_config_header_read(text,units,0,&header,&error);
	if(status==EFI_SUCCESS)status=efi_hii_config_body(text,&header,true,&error);
	if(status==EFI_SUCCESS&&header.alternate)status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS&&operation->store->kind==EFI_HII_VARSTORE_BUFFER){
		efi_hii_config_range range;
		status=efi_hii_config_range_read(text,header.end,header.content,true,&range);
		if(status==EFI_SUCCESS&&(range.offset||range.width!=operation->store->size||range.end!=header.end))
			status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS)for(size_t i=0;i<range.width;i++)
			operation->store->data[i]=efi_hii_config_value_byte(text,&range,i);
	}else if(status==EFI_SUCCESS){
		size_t fields=0,expected=0;
		for(size_t at=header.content;at<header.end;){
			if(text[at]=='&')at++;
			if(at>=header.end){status=EFI_INVALID_PARAMETER;break;}
			fields++;
			while(at<header.end&&text[at]!='&')at++;
		}
		for(list*f=list_first(session->set->forms);status==EFI_SUCCESS&&f;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);status==EFI_SUCCESS&&q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->store!=operation->store->id||!width(question))continue;
				if(earlier_name(session,operation->store,question))continue;
				expected++;
				size_t name=wcslen(question->var_name),at=header.content;
				bool found=false;
				while(at<header.end){
					if(text[at]=='&')at++;
					if(at>=header.end){status=EFI_INVALID_PARAMETER;break;}
					size_t start=at;
					while(at<header.end&&text[at]!='=')at++;
					if(at==header.end){status=EFI_INVALID_PARAMETER;break;}
					bool match=at-start==name&&!memcmp(text+start,question->var_name,name*sizeof(char16));
					start=++at;
					while(at<header.end&&text[at]!='&')at++;
					if(!match)continue;
					if(found){status=EFI_INVALID_PARAMETER;break;}
					found=true;
					size_t digits=at-start,size=width(question);
					if((!digits&&!question->text)||digits>size*2){status=EFI_INVALID_PARAMETER;break;}
					if(question->text){
						if(digits%4||digits/4>size/sizeof(char16)){status=EFI_INVALID_PARAMETER;break;}
						for(size_t i=0;i<digits/4;i++){
							unsigned character=0;
							for(size_t digit=0;digit<4;digit++)
								character=character*16+efi_hii_config_hex(text[start+i*4+digit]);
							if(!character&&i+1<digits/4){status=EFI_INVALID_PARAMETER;break;}
							if(character&&i+1==size/sizeof(char16)){status=EFI_INVALID_PARAMETER;break;}
							char16 unit=character;
							memcpy(operation->store->data+question->offset+i*sizeof(unit),&unit,sizeof(unit));
						}
					}else{
						efi_hii_config_range range={.value=start,.digits=digits};
						for(size_t i=0;i<size;i++)operation->store->data[question->offset+i]=
							efi_hii_config_value_byte(text,&range,i);
					}
				}
				if(!found&&status==EFI_SUCCESS)status=EFI_NOT_FOUND;
			}
		}
		if(status==EFI_SUCCESS&&fields!=expected)status=EFI_INVALID_PARAMETER;
	}
	efi_hii_config_header_free(&header);
	return status;
}

efi_status efi_hii_browser_storage_start(efi_provider_call*call,efi_hii_browser_session*session,
	bool route,efi_hii_ifr_form*form,efi_hii_ifr_question*question){
	if(!session->storage_enabled)return EFI_SUCCESS;
	if(session->storage)return EFI_ACCESS_DENIED;
	efi_hii_browser_storage*operation=zalloc(sizeof(*operation));
	if(!operation)return EFI_OUT_OF_RESOURCES;
	operation->cursor=list_first(session->set->stores);
	operation->route=route;
	operation->form=form;
	operation->question=question;
	session->storage=operation;
	efi_status status=storage_advance(call,session);
	if(!efi_provider_call_pending(call))efi_hii_browser_storage_release(session);
	return status;
}

efi_status efi_hii_browser_storage_resume(efi_provider_call*call,efi_hii_browser_session*session,efi_status status){
	efi_hii_browser_storage*operation=session->storage;
	if(!operation)return EFI_INVALID_PARAMETER;
	if(__atomic_load_n(&session->closing,__ATOMIC_ACQUIRE))status=EFI_ABORTED;
	uintn_t*outputs=mm_pinned_data(operation->outputs->memory);
	uintn_t base=mm_pinned_phys(operation->request->memory);
	if(status==EFI_SUCCESS&&outputs[0]!=base+operation->units*sizeof(char16))status=EFI_INVALID_PARAMETER;
	if(status==EFI_SUCCESS&&!operation->route){
		size_t extent=0,units=0;
		char16*text=NULL;
		uint8_t*parsed=calloc(operation->store->size,1);
		if(!parsed)status=EFI_OUT_OF_RESOURCES;
		if(efi_domain_pool_extent(session->hii->domain,outputs[1],&extent)!=EFI_SUCCESS)
			status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS)status=efi_hii_config_read(session->hii,outputs[1],&text,&units);
		if(status==EFI_SUCCESS&&(units+1)*sizeof(char16)>extent)status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS){
			efi_hii_ifr_store shadow=*operation->store;
			efi_hii_browser_storage parsing=*operation;
			shadow.data=parsed;
			parsing.store=&shadow;
			status=storage_parse(session,&parsing,text,units);
			if(status==EFI_SUCCESS)memcpy(operation->store->data,parsed,operation->store->size);
		}
		if(parsed)crypto_memzero(parsed,operation->store->size);
		free(parsed);
		if(text)crypto_memzero(text,units*sizeof(char16));
		free(text);
		if(status==EFI_SUCCESS)operation->store->loaded=true;
	}
	if(status==EFI_SUCCESS&&operation->route){
		mutex_lock_uninterruptible(&session->lock);
		if(__atomic_load_n(&session->closing,__ATOMIC_ACQUIRE))status=EFI_ABORTED;
		else{
			memcpy(operation->store->data,operation->snapshot,operation->store->size);
			for(size_t i=0;i<operation->revision_count;i++){
				browser_storage_revision*revision=&operation->revisions[i];
				efi_hii_ifr_question*question=revision->question;
				if(question->revision==revision->revision&&
					!memcmp(value(question),operation->snapshot+question->offset,width(question)))
					question->changed=false;
			}
		}
		mutex_unlock(&session->lock);
	}
	if(outputs[1])(void)efi_domain_free_pool(session->hii->domain,outputs[1]);
	(void)efi_domain_release_region(session->hii->domain,operation->outputs);
	operation->outputs=NULL;
	(void)efi_domain_release_region(session->hii->domain,operation->request);
	operation->request=NULL;
	if(operation->snapshot)crypto_memzero(operation->snapshot,operation->snapshot_size);
	free(operation->snapshot);
	operation->snapshot=NULL;
	operation->snapshot_size=0;
	free(operation->revisions);
	operation->revisions=NULL;
	operation->revision_count=0;
	if(status==EFI_SUCCESS)status=storage_advance(call,session);
	if(!efi_provider_call_pending(call))efi_hii_browser_storage_release(session);
	return status;
}
