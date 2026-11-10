/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"

efi_status efi_file_errno(int error){
	switch(error){
		case 0:return EFI_SUCCESS;
		case ENOMEM:case EMFILE:case ENFILE:return EFI_OUT_OF_RESOURCES;
		case ENOSPC:return EFI_VOLUME_FULL;
		case EROFS:return EFI_WRITE_PROTECTED;
		case ENOENT:case ENOTDIR:return EFI_NOT_FOUND;
		case EACCES:case EPERM:case EEXIST:case EBUSY:return EFI_ACCESS_DENIED;
		case EAGAIN:return EFI_NOT_READY;
		case ESTALE:return EFI_MEDIA_CHANGED;
		case ENODEV:case ENOMEDIUM:return EFI_NO_MEDIA;
		case ENOTSUP:return EFI_UNSUPPORTED;
		case EINVAL:case EFAULT:case EILSEQ:case ENAMETOOLONG:return EFI_INVALID_PARAMETER;
		default:return EFI_DEVICE_ERROR;
	}
}

efi_file_object*efi_file_find(efi_file_state*state,uintn_t interface){
	for(list*l=list_first(state->files);l;l=list_next(l)){
		container_val(object,l,efi_file_object,node);
		if(object->interface==interface&&!object->closed)return object;
	}
	return NULL;
}

void efi_file_close_object(efi_file_object*object){
	if(!object||object->closed)return;
	object->closed=true;
	if(object->volume->open_files&&!--object->volume->open_files)object->volume->active_root=NULL;
	(void)file_sync(object->file);
	file_unref(object->file),object->file=NULL;
	file_unref(object->root),object->root=NULL;
}

efi_status efi_file_publish(efi_domain*domain,efi_file_state*state,efi_file_volume*volume,file*root,file*f,uint64_t mode,uintn_t*interface){
	_Static_assert(sizeof(efi_file_protocol)<=EFI_FILE_ARENA_SLOT,"File protocol arena slot");
	if(state->allocated>=EFI_FILE_HANDLE_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_file_object*object=zalloc(sizeof(*object));
	if(!object)return EFI_OUT_OF_RESOURCES;
	size_t page=state->allocated/(PAGE_SIZE/EFI_FILE_ARENA_SLOT);
	size_t slot=state->allocated%(PAGE_SIZE/EFI_FILE_ARENA_SLOT);
	if(!state->arenas[page]){
		efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->arenas[page]);
		if(status!=EFI_SUCCESS){
			free(object);
			return status;
		}
	}
	object->interface=state->arenas[page]+slot*EFI_FILE_ARENA_SLOT;
	efi_file_protocol*protocol=(void*)mm_phys_to_virt(object->interface);
	protocol->revision=EFI_FILE_PROTOCOL_REVISION2;
	protocol->open=(void*)efi_file_stub(state,EFI_FILE_OPEN);
	protocol->close=(void*)efi_file_stub(state,EFI_FILE_CLOSE);
	protocol->delete=(void*)efi_file_stub(state,EFI_FILE_DELETE);
	protocol->read=(void*)efi_file_stub(state,EFI_FILE_READ);
	protocol->write=(void*)efi_file_stub(state,EFI_FILE_WRITE);
	protocol->get_pos=(void*)efi_file_stub(state,EFI_FILE_GET_POSITION);
	protocol->set_pos=(void*)efi_file_stub(state,EFI_FILE_SET_POSITION);
	protocol->get_info=(void*)efi_file_stub(state,EFI_FILE_GET_INFO);
	protocol->set_info=(void*)efi_file_stub(state,EFI_FILE_SET_INFO);
	protocol->flush=(void*)efi_file_stub(state,EFI_FILE_FLUSH);
	protocol->open_ex=(void*)efi_file_stub(state,EFI_FILE_OPEN_EX);
	protocol->read_ex=(void*)efi_file_stub(state,EFI_FILE_READ_EX);
	protocol->write_ex=(void*)efi_file_stub(state,EFI_FILE_WRITE_EX);
	protocol->flush_ex=(void*)efi_file_stub(state,EFI_FILE_FLUSH_EX);
	object->root=file_ref(root);
	object->file=file_ref(f);
	object->volume=volume;
	object->mode=mode;
	volume->open_files++;
	if(volume->kind==EFI_FILE_VOLUME_BLOCK)volume->active_root=root;
	list_obj_add(&state->files,&object->node);
	state->allocated++;
	*interface=object->interface;
	return EFI_SUCCESS;
}
