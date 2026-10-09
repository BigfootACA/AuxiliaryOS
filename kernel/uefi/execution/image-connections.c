/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

typedef struct efi_image_connections{
	uintn_t handles[EFI_PROTOCOL_LIMIT];
	size_t count;
	size_t index;
	efi_status result;
	bool root;
	const efi_guest_call_ops*ops;
}efi_image_connections;

static void connections_release(void*data){
	free(data);
}

static void connections_next(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	efi_image_connections*connections=data;
	(void)status;
	while(connections->index<connections->count){
		uintn_t handle=connections->handles[connections->index++];
		if(!efi_protocol_handle_valid(image->domain,handle))continue;
		efi_controller_connect(image,owner,context,handle,true,connections->ops,connections);
		return;
	}
	efi_status result=connections->result;
	bool root=connections->root;
	free(connections);
	if(root)task_exit((result&MAX_BIT)?1:0);
#if defined(HAVE_cpu_context_aarch64)
	context->arm64.x0=result;
#else
	(void)context;
#endif
}

static const efi_guest_call_ops connections_ops={
	.complete=connections_next,
	.release=connections_release,
};

bool efi_image_connections_begin(efi_execution*image,task*owner,cpu_context*context,uint64_t key,efi_status result,bool root){
	efi_image_connections*connections=zalloc(sizeof(*connections));
	if(!connections)return false;
	connections->count=efi_protocol_handles_after(image->domain,key,connections->handles,ARRAY_SIZE(connections->handles));
	if(!connections->count){
		free(connections);
		return false;
	}
	connections->result=result;
	connections->root=root;
	connections->ops=&connections_ops;
	connections_next(image,owner,context,connections,EFI_SUCCESS);
	return true;
}
