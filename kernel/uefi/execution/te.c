/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-handler.h"
#include<te.h>

static int probe(file*f){
	uint8_t magic[2];
	size_t size;
	if(sizeof(uintn_t)!=8)return ENOEXEC;
	CHKRET(file_get_size(f,&size));
	if(size<sizeof(te_image_header))return ENOEXEC;
	CHKRET(file_pread(f,0,magic,sizeof(magic)));
	return magic[0]=='V'&&magic[1]=='Z'?0:ENOEXEC;
}

REGISTER_EXEC_HANDLER(efi_te){
	.name="efi-arm64-te",
	.file_access=EXEC_FILE_LOADABLE,
	.probe=probe,
	.load_head=efi_image_load_header,
	.prepare=efi_image_prepare,
	.fini=efi_image_fini,
};
