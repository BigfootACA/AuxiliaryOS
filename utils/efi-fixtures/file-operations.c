/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-fixture.h"

#define FILE_RW (EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE)
#define FILE_CREATE (FILE_RW|EFI_FILE_MODE_CREATE)

static const uint8_t payload[]={0x18,0x29,0x3A,0x4B,0x5C,0x6D,0x7E,0x8F,0x90,0x00,0xA1,0xB2};
static const char16 main_name[]=L"MiXeD.bin";
static const char16 renamed_name[]=L"renamed.bin";
static const char16 unicode_name[]=L"\u6D4B\u8BD5-\U0001F680.bin";

static bool close_slot(file_handle_slot slot){
	efi_file_protocol*file=file_fixture.files[slot];
	if(!file)return true;
	if(!file_status(file->close(file),EFI_SUCCESS))return false;
	file_fixture.files[slot]=NULL;
	return true;
}

static bool data_matches(const uint8_t*bytes,size_t count){
	for(size_t i=0;i<count;i++)if(bytes[i]!=payload[i])return false;
	return true;
}

static bool open_directory(void){
	efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_WRITABLE];
	if(!file_status(root->open(root,&file_fixture.files[FILE_DIRECTORY],EFI_FILE_FIXTURE_DIRECTORY,FILE_CREATE,EFI_FILE_DIRECTORY),EFI_SUCCESS))
		return false;
	return file_valid(file_fixture.files[FILE_DIRECTORY]!=NULL,L"directory Open omitted its output handle");
}

static bool write_read_seek(void){
	file_fixture.phase=L"create, write, independent opens, read and seek";
	if(!open_directory())return false;
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	if(!file_status(directory->open(directory,&file_fixture.files[FILE_MAIN],(char16*)main_name,FILE_CREATE,EFI_FILE_ARCHIVE),EFI_SUCCESS))return false;
	efi_file_protocol*file=file_fixture.files[FILE_MAIN];
	uintn_t size=sizeof(payload);
	if(!file_status(file->write(file,&size,(void*)payload),EFI_SUCCESS)||!file_valid(size==sizeof(payload),L"short regular file Write")||
		!file_status(file->flush(file),EFI_SUCCESS))return false;
	uint64_t position=0;
	if(!file_status(file->get_pos(file,&position),EFI_SUCCESS)||!file_valid(position==sizeof(payload),L"Write did not advance file position"))return false;
	if(!file_status(directory->open(directory,&file_fixture.files[FILE_SECOND],L"mixed.BIN",EFI_FILE_MODE_READ,0),EFI_SUCCESS))return false;
	efi_file_protocol*second=file_fixture.files[FILE_SECOND];
	if(!file_status(second->get_pos(second,&position),EFI_SUCCESS)||!file_valid(!position,L"independent Open inherited another handle's position"))
		return false;
	uint8_t buffer[sizeof(payload)]={0};
	size=sizeof(buffer);
	if(!file_status(second->read(second,&size,buffer),EFI_SUCCESS)||!file_valid(size==sizeof(payload)&&data_matches(buffer,size),L"Read lost binary data"))
		return false;
	size=1;
	if(!file_status(second->write(second,&size,buffer),EFI_ACCESS_DENIED)||!close_slot(FILE_SECOND))return false;
	if(!file_status(file->set_pos(file,3),EFI_SUCCESS))return false;
	size=4;
	if(!file_status(file->read(file,&size,buffer),EFI_SUCCESS)||!file_valid(size==4,L"seeked Read size differs"))return false;
	for(size_t i=0;i<size;i++)if(!file_valid(buffer[i]==payload[i+3],L"seeked Read offset differs"))return false;
	if(!file_status(file->set_pos(file,UINT64_MAX),EFI_SUCCESS)||!file_status(file->get_pos(file,&position),EFI_SUCCESS)||
		!file_valid(position==sizeof(payload),L"end-relative SetPosition did not seek to EOF"))return false;
	size=sizeof(buffer);
	if(!file_status(file->read(file,&size,buffer),EFI_SUCCESS)||!file_valid(!size,L"EOF Read returned nonzero bytes"))return false;
	return true;
}

static bool resize_rename(void){
	file_fixture.phase=L"FileInfo resize, extension, rename and attribute constraints";
	efi_file_protocol*file=file_fixture.files[FILE_MAIN],*directory=file_fixture.files[FILE_DIRECTORY];
	file_info_buffer buffer;
	uintn_t size;
	if(!file_query(file,&file_info_guid,&buffer,&size))return false;
	efi_file_info*info=(void*)buffer.bytes;
	if(!file_valid(info->file_size==sizeof(payload)&&file_name_equal(info->file_name,main_name),L"FileInfo size or basename differs"))return false;
	if(!file_status(file->set_info(file,&file_info_guid,offsetof(efi_file_info,file_name)-1,buffer.bytes),EFI_BAD_BUFFER_SIZE))return false;
	info->file_size=5;
	if(!file_status(file->set_info(file,&file_info_guid,size,buffer.bytes),EFI_SUCCESS)||!file_status(file->set_pos(file,0),EFI_SUCCESS))return false;
	uint8_t bytes[20]={0};
	uintn_t count=sizeof(bytes);
	if(!file_status(file->read(file,&count,bytes),EFI_SUCCESS)||!file_valid(count==5&&data_matches(bytes,count),L"truncate did not preserve prefix"))
		return false;
	info->file_size=sizeof(bytes);
	if(!file_status(file->set_info(file,&file_info_guid,size,buffer.bytes),EFI_SUCCESS)||!file_status(file->set_pos(file,5),EFI_SUCCESS))return false;
	count=sizeof(bytes)-5;
	memset(bytes,0xA5,sizeof(bytes));
	if(!file_status(file->read(file,&count,bytes),EFI_SUCCESS)||!file_valid(count==sizeof(bytes)-5,L"extended file length differs"))return false;
	for(uintn_t i=0;i<count;i++)if(!file_valid(!bytes[i],L"extended file exposed nonzero backing data"))return false;
	memcpy(info->file_name,renamed_name,sizeof(renamed_name));
	info->size=offsetof(efi_file_info,file_name)+sizeof(renamed_name);
	if(!file_status(file->set_info(file,&file_info_guid,info->size,buffer.bytes),EFI_SUCCESS))return false;
	efi_file_protocol*other=NULL;
	if(!file_status(directory->open(directory,&other,(char16*)main_name,EFI_FILE_MODE_READ,0),EFI_NOT_FOUND)||
		!file_status(directory->open(directory,&file_fixture.files[FILE_SECOND],(char16*)renamed_name,EFI_FILE_MODE_READ,0),EFI_SUCCESS)||
		!close_slot(FILE_SECOND))return false;
	if(!file_query(file,&file_info_guid,&buffer,&size))return false;
	info=(void*)buffer.bytes;
	info->attr^=EFI_FILE_DIRECTORY;
	return file_status(file->set_info(file,&file_info_guid,size,buffer.bytes),EFI_ACCESS_DENIED);
}

static bool unicode_boundary(void){
	file_fixture.phase=L"UTF16 surrogate pairs, case folding and mounted-volume root clamp";
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY],*root=file_fixture.volumes[FILE_VOLUME_WRITABLE];
	if(!file_status(directory->open(directory,&file_fixture.files[FILE_UNICODE],(char16*)unicode_name,FILE_CREATE,0),EFI_SUCCESS))return false;
	file_info_buffer buffer;
	uintn_t size;
	if(!file_query(file_fixture.files[FILE_UNICODE],&file_info_guid,&buffer,&size))return false;
	efi_file_info*info=(void*)buffer.bytes;
	if(!file_valid(file_name_equal(info->file_name,unicode_name),L"UTF16 BMP or surrogate-pair filename did not round-trip"))return false;
	char16 invalid[]={0xD800,0};
	efi_file_protocol*other=NULL;
	if(!file_status(root->open(root,&other,invalid,EFI_FILE_MODE_READ,0),EFI_INVALID_PARAMETER)||
		!file_status(root->open(root,&file_fixture.files[FILE_SECOND],L"\\EFI-FILE-FIXTURE\\RENAMED.BIN",EFI_FILE_MODE_READ,0),EFI_SUCCESS)||
		!close_slot(FILE_SECOND))return false;
	/* UEFI 2.11 Open: the volume root has no parent, so '..' must fail. */
	return file_status(root->open(root,&other,L"\\..\\..\\efi\\probe.efi",EFI_FILE_MODE_READ,0),EFI_ACCESS_DENIED);
}

static bool directory_tests(void){
	file_fixture.phase=L"short directory reads retain index and directory seeking follows UEFI";
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	uint64_t position=0;
	if(!file_status(directory->get_pos(directory,&position),EFI_UNSUPPORTED)||
		!file_status(directory->set_pos(directory,1),EFI_UNSUPPORTED)||!file_status(directory->set_pos(directory,0),EFI_SUCCESS))return false;
	file_info_buffer first,again;
	uintn_t size=sizeof(first.bytes);
	if(!file_status(directory->read(directory,&size,first.bytes),EFI_SUCCESS))return false;
	if(!file_valid(size>=offsetof(efi_file_info,file_name)+sizeof(char16),L"directory Read did not return FileInfo"))return false;
	if(!file_status(directory->set_pos(directory,0),EFI_SUCCESS))return false;
	size=1;
	if(!file_status(directory->read(directory,&size,again.bytes),EFI_BUFFER_TOO_SMALL)||
		!file_valid(size<=sizeof(again.bytes)&&size>1,L"directory Read omitted required entry size"))return false;
	uintn_t required=size;
	if(!file_status(directory->read(directory,&size,again.bytes),EFI_SUCCESS)||!file_valid(size==required,L"retried directory Read size changed"))
		return false;
	if(!file_valid(file_name_equal(((efi_file_info*)first.bytes)->file_name,((efi_file_info*)again.bytes)->file_name),L"short Read consumed directory entry"))
		return false;
	if(!file_status(directory->set_pos(directory,0),EFI_SUCCESS))return false;
	size=sizeof(again.bytes);
	if(!file_status(directory->read(directory,&size,(void*)1),EFI_INVALID_PARAMETER))return false;
	size=sizeof(again.bytes);
	if(!file_status(directory->read(directory,&size,again.bytes),EFI_SUCCESS)||
		!file_valid(file_name_equal(((efi_file_info*)first.bytes)->file_name,((efi_file_info*)again.bytes)->file_name),L"invalid buffer consumed directory entry"))
		return false;
	if(!file_status(directory->set_pos(directory,0),EFI_SUCCESS))return false;
	unsigned renamed=0,unicode=0;
	bool ended=false;
	for(unsigned i=0;i<32;i++){
		size=sizeof(again.bytes);
		if(!file_status(directory->read(directory,&size,again.bytes),EFI_SUCCESS))return false;
		if(!size){
			ended=true;
			break;
		}
		efi_file_info*info=(void*)again.bytes;
		if(!file_valid(info->size==size,L"directory FileInfo record length differs"))return false;
		if(file_name_equal(info->file_name,renamed_name))renamed++;
		else if(file_name_equal(info->file_name,unicode_name))unicode++;
	}
	return file_valid(ended&&renamed==1&&unicode==1,L"directory enumeration omitted files, duplicated entries or did not reach EOF");
}

static bool readonly_tests(void){
	file_fixture.phase=L"readonly volume and readonly file access protections";
	efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_READONLY],*file=NULL;
	if(!file_status(root->open(root,&file,L"\\forbidden.bin",FILE_CREATE,0),EFI_WRITE_PROTECTED)||
		!file_status(root->open(root,&file,EFI_FILE_READONLY_MARKER,FILE_RW,0),EFI_WRITE_PROTECTED))return false;
	if(!file_status(root->open(root,&file_fixture.files[FILE_SECOND],EFI_FILE_READONLY_MARKER,EFI_FILE_MODE_READ,0),EFI_SUCCESS))return false;
	file=file_fixture.files[FILE_SECOND];
	file_info_buffer buffer;
	uintn_t size;
	if(!file_query(file,&file_info_guid,&buffer,&size))return false;
	((efi_file_info*)buffer.bytes)->file_size++;
	if(!file_status(file->set_info(file,&file_info_guid,size,buffer.bytes),EFI_WRITE_PROTECTED))return false;
	efi_status status=file->delete(file);
	file_fixture.files[FILE_SECOND]=NULL;
	if(!file_status(status,EFI_WARN_DELETE_FAILURE))return false;
	if(!file_status(root->open(root,&file_fixture.files[FILE_SECOND],EFI_FILE_READONLY_MARKER,EFI_FILE_MODE_READ,0),EFI_SUCCESS))return false;
	return close_slot(FILE_SECOND);
}

bool file_operation_tests(void){
	if(!write_read_seek()||!resize_rename()||!unicode_boundary()||!directory_tests()||!readonly_tests())return false;
	file_fixture.phase=L"nonempty directory Delete closes handle and reports delete failure";
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	efi_status status=directory->delete(directory);
	file_fixture.files[FILE_DIRECTORY]=NULL;
	if(!file_status(status,EFI_WARN_DELETE_FAILURE)||!open_directory())return false;
	return true;
}

bool file_operation_finish(void){
	file_fixture.phase=L"Delete removes files and then their empty directory";
	for(file_handle_slot slot=FILE_MAIN;slot<FILE_HANDLE_COUNT;slot++)if(file_fixture.files[slot]){
		efi_status status=file_fixture.files[slot]->delete(file_fixture.files[slot]);
		file_fixture.files[slot]=NULL;
		if(!file_status(status,EFI_SUCCESS))return false;
	}
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	efi_status status=directory->delete(directory);
	file_fixture.files[FILE_DIRECTORY]=NULL;
	if(!file_status(status,EFI_SUCCESS))return false;
	efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_WRITABLE],*absent=NULL;
	return file_status(root->open(root,&absent,EFI_FILE_FIXTURE_DIRECTORY,EFI_FILE_MODE_READ,0),EFI_NOT_FOUND);
}

void file_operation_cleanup(void){
	for(file_handle_slot slot=FILE_MAIN;slot<FILE_HANDLE_COUNT;slot++)if(file_fixture.files[slot]){
		(void)file_fixture.files[slot]->close(file_fixture.files[slot]);
		file_fixture.files[slot]=NULL;
	}
	efi_file_protocol*directory=file_fixture.files[FILE_DIRECTORY];
	if(!directory&&file_fixture.volumes[FILE_VOLUME_WRITABLE]){
		efi_file_protocol*root=file_fixture.volumes[FILE_VOLUME_WRITABLE];
		(void)root->open(root,&directory,EFI_FILE_FIXTURE_DIRECTORY,FILE_RW,0);
	}
	if(directory){
		static const char16*names[]={main_name,renamed_name,unicode_name,L"async.bin"};
		for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++){
			efi_file_protocol*file=NULL;
			if(directory->open(directory,&file,(char16*)names[i],FILE_RW,0)==EFI_SUCCESS)(void)file->delete(file);
		}
		(void)directory->delete(directory);
		file_fixture.files[FILE_DIRECTORY]=NULL;
	}
}
