/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-fixture.h"

static uint8_t async_payload[]={0x01,0x10,0x2F,0x3E,0x4D,0x5C,0x6B,0x7A};

static bool token_complete(efi_file_io_token*token){
	if(!file_status(token->status,EFI_SUCCESS))return false;
	if(!token->event)return true;
	if(!file_status(file_fixture.boot->check_event(token->event),EFI_SUCCESS))return false;
	return file_status(file_fixture.boot->check_event(token->event),EFI_NOT_READY);
}

static bool token_data(efi_file_protocol*file,efi_event event){
	efi_file_io_token token={
		.event=event,
		.status=EFI_NOT_READY,
		.size=sizeof(async_payload),
		.buffer=async_payload,
	};
	if(!file_status(file->set_pos(file,0),EFI_SUCCESS)||!file_status(file->write_ex(file,&token),EFI_SUCCESS)||!token_complete(&token)||
		!file_valid(token.size==sizeof(async_payload),L"WriteEx completion byte count differs"))return false;
	uint8_t buffer[sizeof(async_payload)]={0};
	token.status=EFI_NOT_READY;
	token.size=sizeof(buffer);
	token.buffer=buffer;
	if(!file_status(file->set_pos(file,0),EFI_SUCCESS)||!file_status(file->read_ex(file,&token),EFI_SUCCESS)||!token_complete(&token)||
		!file_valid(token.size==sizeof(buffer),L"ReadEx completion byte count differs"))return false;
	for(size_t i=0;i<sizeof(buffer);i++)if(!file_valid(buffer[i]==async_payload[i],L"File2 token transfer lost binary data"))return false;
	token.status=EFI_NOT_READY;
	token.size=UINTN_MAX;
	token.buffer=(void*)1;
	if(!file_status(file->flush_ex(file,&token),EFI_SUCCESS)||!token_complete(&token))return false;
	return true;
}

bool file_async_tests(void){
	file_fixture.phase=L"File2 blocking tokens and ignored OpenEx/FlushEx buffer fields";
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	efi_file_io_token token={
		.status=EFI_NOT_READY,
		.size=UINTN_MAX,
		.buffer=(void*)1,
	};
	uint64_t mode=EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE|EFI_FILE_MODE_CREATE;
	if(!file_status(directory->open_ex(directory,&file_fixture.files[FILE_ASYNC],L"async.bin",mode,0,&token),EFI_SUCCESS)||!token_complete(&token))return false;
	if(!file_valid(token.size==UINTN_MAX&&token.buffer==(void*)1,L"OpenEx changed ignored token size or buffer fields"))return false;
	efi_file_protocol*file=file_fixture.files[FILE_ASYNC];
	bool methods=file&&file->revision==EFI_FILE_PROTOCOL_REVISION2&&file->open_ex&&file->read_ex&&file->write_ex&&file->flush_ex;
	if(!file_valid(methods,L"File2 methods are missing"))return false;
	if(!token_data(file,NULL))return false;
	file_fixture.phase=L"File2 event completions signal exactly once";
	if(!file_status(file_fixture.boot->create_event(0,0,NULL,NULL,&file_fixture.token_event),EFI_SUCCESS))return false;
	token.event=file_fixture.token_event;
	token.status=EFI_NOT_READY;
	if(!file_status(directory->open_ex(directory,&file_fixture.files[FILE_SECOND],L"ASYNC.BIN",EFI_FILE_MODE_READ,0,&token),EFI_SUCCESS)||
		!token_complete(&token))return false;
	if(!file_status(file_fixture.files[FILE_SECOND]->close(file_fixture.files[FILE_SECOND]),EFI_SUCCESS))return false;
	file_fixture.files[FILE_SECOND]=NULL;
	if(!token_data(file,file_fixture.token_event))return false;
	token=(efi_file_io_token){.event=file_fixture.token_event,.status=EFI_NOT_READY};
	if(!file_status(file->read_ex(file,&token),EFI_SUCCESS)||!token_complete(&token)||!file_valid(!token.size,L"zero-length token transfer returned data"))
		return false;
	file_fixture.phase=L"File2 validates tokens and event handles before consuming file position";
	if(!file_status(file->read_ex(file,NULL),EFI_INVALID_PARAMETER)||!file_status(file->read_ex(file,(void*)1),EFI_INVALID_PARAMETER))return false;
	if(!file_status(file->set_pos(file,0),EFI_SUCCESS))return false;
	token=(efi_file_io_token){
		.event=(efi_event)1,
		.status=EFI_NOT_READY,
		.size=sizeof(async_payload),
		.buffer=async_payload,
	};
	if(!file_status(file->read_ex(file,&token),EFI_INVALID_PARAMETER))return false;
	uint64_t position=UINT64_MAX;
	if(!file_status(file->get_pos(file,&position),EFI_SUCCESS)||!file_valid(!position,L"invalid token consumed input data"))return false;
	token=(efi_file_io_token){.status=EFI_NOT_READY};
	efi_file_protocol*absent=NULL;
	if(!file_status(directory->open_ex(directory,&absent,L"missing-file",EFI_FILE_MODE_READ,0,&token),EFI_NOT_FOUND)||
		!file_status(token.status,EFI_NOT_FOUND))return false;
	if(!file_status(file_fixture.boot->close_event(file_fixture.token_event),EFI_SUCCESS))return false;
	file_fixture.token_event=NULL;
	return true;
}
