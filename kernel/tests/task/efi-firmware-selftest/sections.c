/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-test-private.h"

static efi_status find(const void*bytes,size_t size,efi_section_type type,size_t instance,const efi_fv_extract_ops*ops,efi_fv_section*out){
	firmware_fixture fixture;
	efi_firmware_fixture_init(&fixture,true);
	efi_firmware_fixture_file(&fixture,EFI_FFS_DATA_VALID,true,bytes,size);
	efi_fv_view view={0};
	efi_status status=efi_fv_view_create(fixture.bytes,sizeof(fixture.bytes),&view);
	if(status==EFI_SUCCESS)status=efi_fv_section_find(&view,view.files,type,instance,ops,NULL,out);
	efi_fv_view_free(&view);
	return status;
}

static efi_status copy_decompress(void*context,const void*data,size_t size,size_t expected,void**out,size_t*length){
	(void)context;
	if(size!=expected)return EFI_VOLUME_CORRUPTED;
	*out=malloc(size);
	if(!*out)return EFI_OUT_OF_RESOURCES;
	memcpy(*out,data,size);
	*length=size;
	return EFI_SUCCESS;
}

static efi_status bad_decompress(void*context,const void*data,size_t size,size_t expected,void**out,size_t*length){
	efi_status status=copy_decompress(context,data,size,expected,out,length);
	if(status==EFI_SUCCESS)(*length)++;
	return status;
}

static efi_status copy_guided(
	void*context,const efi_guid*guid,const void*section,size_t size,void**out,size_t*length,uint32_t*authentication
){
	(void)context;
	if(memcmp(guid,&efi_firmware_fixture_guid,sizeof(*guid)))return EFI_UNSUPPORTED;
	uint16_t offset;
	memcpy(&offset,(const uint8_t*)section+sizeof(efi_section_header)+sizeof(*guid),sizeof(offset));
	*authentication=4;
	return copy_decompress(NULL,(const uint8_t*)section+offset,size-offset,size-offset,out,length);
}

static void simple_test(void){
	uint8_t stream[]={7,0,0,EFI_SECTION_RAW,1,2,3,0,6,0,0,EFI_SECTION_RAW,4,5};
	efi_fv_section section={0};
	efi_status status=find(stream,sizeof(stream),EFI_SECTION_RAW,1,NULL,&section);
	efi_firmware_check(
		status==EFI_SUCCESS&&section.size==2&&!memcmp(section.data,stream+12,2),
		"section instance skips alignment and copies only the requested payload"
	);
	stream[12]=0;
	efi_firmware_check(status==EFI_SUCCESS&&((uint8_t*)section.data)[0]==4,"extracted section remains owned after input and volume release");
	efi_fv_section_free(&section);
	efi_firmware_check(!section.data&&!section.size,"section teardown clears output ownership");
	efi_firmware_check(
		find(stream,sizeof(stream),EFI_SECTION_PE32,0,NULL,&section)==EFI_NOT_FOUND&&!section.data,
		"absent section is distinct from malformed or unextractable encapsulation"
	);
	stream[0]=0;
	efi_firmware_check(
		find(stream,sizeof(stream),EFI_SECTION_RAW,0,NULL,&section)==EFI_VOLUME_CORRUPTED&&!section.data,
		"zero-length section cannot loop or become a successful result"
	);
	stream[0]=0xff;
	efi_firmware_check(find(stream,sizeof(stream),EFI_SECTION_RAW,0,NULL,&section)==EFI_VOLUME_CORRUPTED,"section cannot extend beyond its file");
	uint8_t extended[]={0xff,0xff,0xff,EFI_SECTION_RAW,8,0,0,0};
	efi_firmware_check(
		find(extended,sizeof(extended),EFI_SECTION_RAW,0,NULL,&section)==EFI_VOLUME_CORRUPTED,
		"extended section uses a real extended size rather than a small alternate header"
	);
	uint8_t tail[]={4,0,0,EFI_SECTION_RAW,0};
	efi_firmware_check(find(tail,sizeof(tail),EFI_SECTION_PE32,0,NULL,&section)==EFI_VOLUME_CORRUPTED,"truncated trailing section header is rejected");
}

static void encapsulation_test(void){
	uint8_t disposable[]={12,0,0,EFI_SECTION_DISPOSABLE,8,0,0,EFI_SECTION_RAW,1,2,3,4};
	efi_fv_section section={0};
	efi_status status=find(disposable,sizeof(disposable),EFI_SECTION_RAW,0,NULL,&section);
	efi_firmware_check(status==EFI_SUCCESS&&section.size==4&&((uint8_t*)section.data)[3]==4,"disposable section unwraps nested content");
	efi_fv_section_free(&section);
	uint8_t compression[]={17,0,0,EFI_SECTION_COMPRESSION,8,0,0,0,EFI_SECTION_NOT_COMPRESSED,8,0,0,EFI_SECTION_RAW,1,2,3,4};
	status=find(compression,sizeof(compression),EFI_SECTION_RAW,0,NULL,&section);
	efi_firmware_check(status==EFI_SUCCESS&&section.size==4,"PI uncompressed encapsulation verifies expected size before traversal");
	efi_fv_section_free(&section);
	compression[4]++;
	efi_firmware_check(
		find(compression,sizeof(compression),EFI_SECTION_RAW,0,NULL,&section)==EFI_VOLUME_CORRUPTED,
		"declared decompressed length must match uncompressed section bytes"
	);
	compression[4]--;
	compression[8]=EFI_SECTION_STANDARD_COMPRESSION;
	efi_firmware_check(
		find(compression,sizeof(compression),EFI_SECTION_RAW,0,NULL,&section)==EFI_UNSUPPORTED,
		"missing standard decoder is not reported as absent nested content"
	);
	const efi_fv_extract_ops copy_ops={.decompress=copy_decompress};
	status=find(compression,sizeof(compression),EFI_SECTION_RAW,0,&copy_ops,&section);
	efi_firmware_check(status==EFI_SUCCESS&&section.size==4,"standard decoder extension has owned bounded output independent of its temporary bytes");
	efi_fv_section_free(&section);
	const efi_fv_extract_ops bad_ops={.decompress=bad_decompress};
	efi_firmware_check(
		find(compression,sizeof(compression),EFI_SECTION_RAW,0,&bad_ops,&section)==EFI_VOLUME_CORRUPTED&&!section.data,
		"decoder size mismatch is rejected and output ownership reclaimed"
	);
	uint32_t excessive=EFI_FV_BYTES_LIMIT+1;
	memcpy(compression+sizeof(efi_section_header),&excessive,sizeof(excessive));
	efi_firmware_check(
		find(compression,sizeof(compression),EFI_SECTION_RAW,0,&copy_ops,&section)==EFI_OUT_OF_RESOURCES&&!section.data,
		"decompressed size quota precedes extractor calls and expanded-data traversal"
	);
	uint8_t guided[32]={32,0,0,EFI_SECTION_GUID_DEFINED};
	memcpy(guided+4,&efi_firmware_fixture_guid,sizeof(efi_guid));
	uint16_t offset=24,flags=0;
	memcpy(guided+20,&offset,sizeof(offset));
	memcpy(guided+22,&flags,sizeof(flags));
	memcpy(guided+24,disposable+4,8);
	status=find(guided,sizeof(guided),EFI_SECTION_RAW,0,NULL,&section);
	efi_firmware_check(status==EFI_SUCCESS&&section.size==4,"GUID-defined section without required processing uses its declared data offset");
	efi_fv_section_free(&section);
	flags=EFI_GUID_SECTION_PROCESSING_REQUIRED|EFI_GUID_SECTION_AUTH_STATUS_VALID;
	memcpy(guided+22,&flags,sizeof(flags));
	efi_firmware_check(
		find(guided,sizeof(guided),EFI_SECTION_RAW,0,NULL,&section)==EFI_PROTOCOL_ERROR,
		"required GUID extraction cannot silently bypass authentication metadata"
	);
	const efi_fv_extract_ops guided_ops={.guided=copy_guided};
	status=find(guided,sizeof(guided),EFI_SECTION_RAW,0,&guided_ops,&section);
	efi_firmware_check(status==EFI_SUCCESS&&section.authentication==4,"guided authentication state accompanies extracted nested content");
	efi_fv_section_free(&section);
	offset=33;
	memcpy(guided+20,&offset,sizeof(offset));
	efi_firmware_check(
		find(guided,sizeof(guided),EFI_SECTION_RAW,0,&guided_ops,&section)==EFI_VOLUME_CORRUPTED,
		"GUID-defined data offset is validated before invoking an extractor"
	);
}

static void depth_test(void){
	uint8_t stream[4*(EFI_FV_SECTION_DEPTH+1)]={0};
	for(size_t i=0;i<EFI_FV_SECTION_DEPTH;i++){
		stream[i*4]=sizeof(stream)-i*4;
		stream[i*4+3]=EFI_SECTION_DISPOSABLE;
	}
	stream[sizeof(stream)-4]=4;
	stream[sizeof(stream)-1]=EFI_SECTION_RAW;
	efi_fv_section section={0};
	efi_firmware_check(
		find(stream,sizeof(stream),EFI_SECTION_RAW,0,NULL,&section)==EFI_OUT_OF_RESOURCES&&!section.data,
		"nested section quota prevents unbounded recursive stack growth"
	);
}

void efi_firmware_section_tests(void){
	simple_test();
	encapsulation_test();
	depth_test();
}
