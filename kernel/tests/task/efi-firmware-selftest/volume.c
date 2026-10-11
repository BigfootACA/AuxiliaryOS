/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-test-private.h"

static bool rejects(firmware_fixture*fixture,efi_status expected){
	efi_fv_view view={0};
	efi_status status=efi_fv_view_create(fixture->bytes,sizeof(fixture->bytes),&view);
	bool clean=!view.bytes&&!view.files&&!view.count;
	efi_fv_view_free(&view);
	return status==expected&&clean;
}

static void states_test(void){
	firmware_fixture fixture;
	efi_fv_view view={0};
	const uint8_t data[]={1,2,3};
	for(unsigned polarity=0;polarity<2;polarity++){
		efi_firmware_fixture_init(&fixture,polarity);
		efi_firmware_fixture_file(&fixture,EFI_FFS_MARKED_FOR_UPDATE,true,data,sizeof(data));
		uint8_t replacement[]={4,5};
		size_t second=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,true,replacement,sizeof(replacement));
		bool valid=efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view)==EFI_SUCCESS;
		efi_firmware_check(
			valid&&view.count==1&&view.files[0].offset==second+sizeof(efi_ffs_header),
			"valid update replaces marked old GUID for either erase polarity"
		);
		efi_fv_view_free(&view);
		efi_firmware_fixture_file(&fixture,EFI_FFS_MARKED_FOR_UPDATE,true,data,sizeof(data));
		efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"a GUID update cannot hide more than one obsolete file");
		efi_firmware_fixture_init(&fixture,polarity);
		efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
		efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
		efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"two committed files cannot share a GUID");
		efi_firmware_fixture_init(&fixture,polarity);
		efi_firmware_fixture_file(&fixture,EFI_FFS_DELETED,true,data,sizeof(data));
		valid=efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view)==EFI_SUCCESS;
		efi_firmware_check(valid&&!view.count,"deleted file is validated but excluded from enumeration");
		efi_fv_view_free(&view);
		efi_firmware_fixture_init(&fixture,polarity);
		size_t file=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
		fixture.bytes[file+offsetof(efi_ffs_header,attributes)]|=EFI_FFS_FIXED|EFI_FFS_ALIGNMENT_2|EFI_FFS_ALIGNMENT;
		efi_firmware_file_checksum(&fixture,file);
		valid=efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view)==EFI_SUCCESS;
		efi_firmware_check(valid&&view.files[0].attributes==(24|EFI_FV_FILE_FIXED),"PI file alignment uses extended encoding without fake mapped backing");
		memset(fixture.bytes,0xcc,sizeof(fixture.bytes));
		efi_firmware_check(valid&&!memcmp(view.bytes+view.files[0].offset,data,sizeof(data)),"owned FV snapshot survives input replacement");
		efi_fv_view_free(&view);
	}
}

static void header_test(void){
	firmware_fixture fixture;
	efi_firmware_fixture_init(&fixture,true);
	efi_fv_header*header=(void*)fixture.bytes;
	header->signature++;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"wrong FV signature is rejected");
	efi_firmware_fixture_init(&fixture,true);
	header->revision++;
	efi_firmware_check(rejects(&fixture,EFI_UNSUPPORTED),"future volume revisions are not guessed");
	efi_firmware_fixture_init(&fixture,true);
	header->reserved=1;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"reserved FV field must be zero");
	efi_firmware_fixture_init(&fixture,true);
	header->checksum++;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FV16-bit header checksum is enforced");
	efi_firmware_fixture_init(&fixture,true);
	header->length=UINT64_MAX;
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"volume length cannot escape its snapshot");
	efi_firmware_fixture_init(&fixture,true);
	header->header_length=UINT16_MAX;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"header length is bounded before checksum reads");
	efi_firmware_fixture_init(&fixture,true);
	((efi_fv_block_map*)(fixture.bytes+sizeof(*header)))->count=UINT32_MAX;
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"block map product cannot overflow or exceed the FV");
	efi_firmware_fixture_init(&fixture,true);
	((efi_fv_block_map*)(fixture.bytes+sizeof(*header)))->length--;
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"terminated block map must describe the complete FV length");
	efi_firmware_fixture_init(&fixture,true);
	((efi_fv_block_map*)(fixture.bytes+sizeof(*header)))[1]=(efi_fv_block_map){1,1};
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"block map terminator must fit inside the header");
	efi_firmware_fixture_init(&fixture,true);
	header->extension_offset=sizeof(fixture.bytes)-1;
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"extension must fit inside FV backing");
	efi_firmware_fixture_init(&fixture,true);
	header->extension_offset=fixture.at;
	efi_fv_extension extension={.name=efi_firmware_fixture_guid,.size=sizeof(extension)};
	memcpy(fixture.bytes+fixture.at,&extension,sizeof(extension));
	fixture.at=round_up(fixture.at+sizeof(extension),8);
	efi_firmware_fixture_header(&fixture);
	const uint8_t data[]={7};
	efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
	efi_fv_view view={0};
	efi_firmware_check(
		efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view)==EFI_SUCCESS&&view.named&&view.count==1&&
		!memcmp(&view.name,&efi_firmware_fixture_guid,sizeof(view.name)),
		"named extension locates8-byte aligned first file"
	);
	efi_fv_view_free(&view);
	extension.size++;
	memcpy(fixture.bytes+header->extension_offset,&extension,sizeof(extension));
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"partial extension entry cannot read the first file as metadata");
}

static void file_test(void){
	firmware_fixture fixture;
	const uint8_t data[]={1,2,3};
	efi_firmware_fixture_init(&fixture,true);
	size_t at=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,true,data,sizeof(data));
	fixture.bytes[at+sizeof(efi_ffs_header)]++;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS payload checksum rejects a corrupted byte");
	efi_firmware_fixture_init(&fixture,true);
	at=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
	efi_ffs_header*header=(void*)(fixture.bytes+at);
	header->header_checksum++;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS header checksum excludes only state and data checksum");
	header->header_checksum--;
	header->data_checksum=0;
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"files without data checksum must retain0xaa marker");
	for(unsigned size=0;size<sizeof(efi_ffs_header);size++){
		efi_firmware_fixture_init(&fixture,true);
		at=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
		header=(void*)(fixture.bytes+at);
		header->size[0]=size;
		efi_firmware_file_checksum(&fixture,at);
		efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS file cannot be shorter than its header");
	}
	efi_firmware_fixture_init(&fixture,true);
	at=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
	header=(void*)(fixture.bytes+at);
	memset(header->size,0xff,sizeof(header->size));
	efi_firmware_file_checksum(&fixture,at);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS24-bit extent cannot escape the volume");
	efi_firmware_fixture_init(&fixture,true);
	at=efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,false,data,sizeof(data));
	header=(void*)(fixture.bytes+at);
	header->attributes|=EFI_FFS_LARGE_FILE;
	memset(header->size,0,sizeof(header->size));
	uint64_t extended=32;
	memcpy(fixture.bytes+at+sizeof(*header),&extended,sizeof(extended));
	efi_firmware_file_checksum(&fixture,at);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS2 cannot contain a large-file header");
	((efi_fv_header*)fixture.bytes)->filesystem=(efi_guid)EFI_FIRMWARE_FILE_SYSTEM3_GUID;
	efi_firmware_fixture_header(&fixture);
	efi_firmware_check(rejects(&fixture,EFI_VOLUME_CORRUPTED),"FFS3 extended file must exceed the24-bit size limit");
	efi_firmware_fixture_init(&fixture,true);
	efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,true,data,sizeof(data));
	((efi_fv_header*)fixture.bytes)->filesystem=(efi_guid)EFI_FIRMWARE_FILE_SYSTEM3_GUID;
	efi_firmware_fixture_header(&fixture);
	efi_fv_view view={0};
	efi_firmware_check(
		efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view)==EFI_SUCCESS&&view.ffs3&&view.count==1,
		"FFS3 volume retains valid ordinary files alongside its large-file encoding"
	);
	efi_fv_view_free(&view);
	uint8_t*unaligned=malloc(sizeof(fixture.bytes)+1);
	if(efi_firmware_check(unaligned!=NULL,"allocate unaligned input regression")){
		memcpy(unaligned+1,fixture.bytes,sizeof(fixture.bytes));
		efi_firmware_check(
			efi_fv_view_create(unaligned+1,sizeof(fixture.bytes),&view)==EFI_SUCCESS&&view.count==1,
			"FV snapshot accepts unaligned packed input without raw typed dereferences"
		);
		efi_fv_view_free(&view);
		free(unaligned);
	}
}

void efi_firmware_volume_tests(void){
	header_test();
	file_test();
	states_test();
	efi_fv_view view={0};
	efi_firmware_check(efi_fv_view_create(NULL,1,&view)==EFI_INVALID_PARAMETER&&!view.bytes,"invalid FV input has clean failure ownership");
	uint8_t byte=0;
	efi_firmware_check(
		efi_fv_view_create(&byte,EFI_FV_BYTES_LIMIT+1,&view)==EFI_OUT_OF_RESOURCES&&!view.bytes,
		"FV size quota precedes allocation and reads"
	);
}
