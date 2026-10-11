/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-ex-private.h"

efi_status efi_hii_font_generated_resume(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_status status=efi_hii_operation_advance(call,state,operation->notification,EFI_SUCCESS);
	if(status!=EFI_SUCCESS||efi_provider_call_pending(call))return status;
	efi_hii_operation_release(state->domain,state,operation->notification);
	operation->notification=NULL;
	efi_hii_font_catalog_free(&operation->catalog);
	status=efi_hii_font_catalog_snapshot(state,&operation->catalog);
	if(status!=EFI_SUCCESS)return status;
	operation->phase=EFI_FONT_EX_GENERATE;
	return efi_hii_font_generator_resume(call,state,operation,EFI_SUCCESS);
}

efi_status efi_hii_font_generated_publish(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation){
	efi_hii_external_glyph*external=operation->external[operation->index];
	/* A concurrent or nested caller may already have installed the first definition. */
	efi_hii_font_catalog current={0};
	efi_status status=efi_hii_font_catalog_create(state,&current);
	if(status!=EFI_SUCCESS){
		efi_hii_font_catalog_free(&current);
		return status;
	}
	efi_hii_font_request exact=external->request;
	exact.mask&=~(EFI_FONT_INFO_ANY_FONT|EFI_FONT_INFO_ANY_SIZE|EFI_FONT_INFO_ANY_STYLE|EFI_FONT_INFO_RESIZE|EFI_FONT_INFO_RESTYLE);
	efi_hii_glyph_info geometry;
	bool found=efi_hii_font_glyph_metrics(&current,&exact,operation->text[operation->index],&geometry)==EFI_SUCCESS;
	efi_hii_font_catalog_free(&current);
	if(found)return EFI_MEDIA_CHANGED;
	efi_hii_font_generator_info information={
		.style=external->request.style,
		.size=external->request.size,
	};
	memcpy(information.name,external->request.name,sizeof(information.name));
	static const efi_guid base={0x7f46d41e,0x544d,0x4cf8,{0xa1,0x37,0x3d,0xc2,0x98,0x0a,0x65,0x55}};
	efi_guid guid=base;
	uintn_t handle=efi_hii_handle_new();
	memcpy(guid.data4,&handle,MIN(sizeof(handle),sizeof(guid.data4)));
	uint8_t*bytes=NULL;
	size_t size=0;
	status=efi_hii_variable_font_package(
		(const void*)&information.style,operation->text[operation->index],&guid,external->raw,external->size,&bytes,&size
	);
	if(status!=EFI_SUCCESS)return status;
	if(state->handles>=EFI_HII_DATABASE_HANDLE_LIMIT||size>EFI_HII_DATABASE_BYTES_LIMIT-state->bytes){
		free(bytes);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_hii_list*record=zalloc(sizeof(*record));
	efi_hii_operation*notify=zalloc(sizeof(*notify));
	if(!record||!notify){
		free(bytes);
		free(record);
		free(notify);
		return EFI_OUT_OF_RESOURCES;
	}
	record->handle=handle;
	record->driver=external->view.handle;
	notify->method=EFI_HII_NEW_LIST;
	notify->record=record;
	notify->tail=&notify->events;
	notify->notify_limit=state->sequence;
	status=efi_hii_event_package_append(
		notify,record,bytes+sizeof(efi_hii_package_list_header),
		size-sizeof(efi_hii_package_list_header)-sizeof(uint32_t),EFI_HII_DATABASE_NOTIFY_NEW_PACK
	);
	if(status!=EFI_SUCCESS){
		efi_hii_operation_release(state->domain,state,notify);
		free(record);
		free(bytes);
		return status;
	}
	record->bytes=bytes;
	record->size=size;
	record->live=true;
	list_obj_add(&state->lists,&record->node);
	state->handles++;
	state->bytes+=size;
	notify->next=notify->events;
	operation->notification=notify;
	operation->phase=EFI_FONT_EX_NOTIFY;
	return efi_hii_font_generated_resume(call,state,operation);
}
