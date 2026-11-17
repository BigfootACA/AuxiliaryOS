/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"firmware-private.h"

typedef struct section_search{
	efi_section_type type;
	size_t instance;
	size_t visited;
	size_t decoded;
	const efi_fv_extract_ops*ops;
	void*context;
	efi_fv_section*out;
}section_search;

void efi_fv_section_free(efi_fv_section*section){
	if(!section)return;
	vfree(section->data);
	memzero(section,sizeof(*section));
}

static efi_status sections_walk(section_search*search,const uint8_t*bytes,size_t size,unsigned depth,uint32_t authentication);

static void release_decoded(section_search*search,void*data){
	if(search->ops&&search->ops->release)search->ops->release(search->context,data);
	else free(data);
}

static efi_status encapsulated(
	section_search*search,const uint8_t*bytes,size_t size,size_t fixed,efi_section_type type,unsigned depth,uint32_t authentication
){
	const uint8_t*data=bytes+fixed;
	size_t length=size-fixed;
	void*decoded=NULL;
	size_t output_size=0;
	efi_status status;
	if(type==EFI_SECTION_DISPOSABLE)return sections_walk(search,data,length,depth+1,authentication);
	if(type==EFI_SECTION_COMPRESSION){
		if(length<sizeof(uint32_t)+1)return EFI_VOLUME_CORRUPTED;
		uint32_t expected;
		memcpy(&expected,data,sizeof(expected));
		efi_section_compression compression=data[sizeof(expected)];
		data+=sizeof(expected)+1;
		length-=sizeof(expected)+1;
		if(expected>EFI_FV_BYTES_LIMIT-search->decoded)return EFI_OUT_OF_RESOURCES;
		if(compression==EFI_SECTION_NOT_COMPRESSED){
			if(expected!=length)return EFI_VOLUME_CORRUPTED;
			return sections_walk(search,data,length,depth+1,authentication);
		}
		if(compression!=EFI_SECTION_STANDARD_COMPRESSION)return EFI_UNSUPPORTED;
		if(!search->ops||!search->ops->decompress)return EFI_UNSUPPORTED;
		status=search->ops->decompress(search->context,data,length,expected,&decoded,&output_size);
		if(status==EFI_SUCCESS&&output_size!=expected)status=EFI_VOLUME_CORRUPTED;
	}else{
		if(length<sizeof(efi_guid)+2*sizeof(uint16_t))return EFI_VOLUME_CORRUPTED;
		efi_guid guid;
		uint16_t offset,flags;
		memcpy(&guid,data,sizeof(guid));
		memcpy(&offset,data+sizeof(guid),sizeof(offset));
		memcpy(&flags,data+sizeof(guid)+sizeof(offset),sizeof(flags));
		if(offset<fixed+sizeof(guid)+2*sizeof(uint16_t)||offset>size)return EFI_VOLUME_CORRUPTED;
		if(flags&~(EFI_GUID_SECTION_PROCESSING_REQUIRED|EFI_GUID_SECTION_AUTH_STATUS_VALID))return EFI_VOLUME_CORRUPTED;
		uint32_t extracted_authentication=0;
		status=EFI_NOT_FOUND;
		if(search->ops&&search->ops->guided)
			status=search->ops->guided(search->context,&guid,bytes,size,&decoded,&output_size,&extracted_authentication);
		if(status==EFI_NOT_FOUND||status==EFI_UNSUPPORTED){
			release_decoded(search,decoded);
			if(flags&EFI_GUID_SECTION_PROCESSING_REQUIRED)return EFI_PROTOCOL_ERROR;
			if(flags&EFI_GUID_SECTION_AUTH_STATUS_VALID)authentication|=EFI_AUTH_STATUS_IMAGE_SIGNED|EFI_AUTH_STATUS_NOT_TESTED;
			return sections_walk(search,bytes+offset,size-offset,depth+1,authentication);
		}
		if(flags&EFI_GUID_SECTION_AUTH_STATUS_VALID)authentication=extracted_authentication|(authentication&EFI_AUTH_STATUS_ALL);
	}
	if(status==EFI_SUCCESS){
		if(!decoded||output_size>EFI_FV_BYTES_LIMIT-search->decoded)status=EFI_OUT_OF_RESOURCES;
		else{
			search->decoded+=output_size;
			status=sections_walk(search,decoded,output_size,depth+1,authentication);
		}
	}
	release_decoded(search,decoded);
	return status;
}

static efi_status sections_walk(section_search*search,const uint8_t*bytes,size_t size,unsigned depth,uint32_t authentication){
	if(depth>=EFI_FV_SECTION_DEPTH)return EFI_OUT_OF_RESOURCES;
	for(size_t at=0;at<size;){
		if(size-at<sizeof(efi_section_header))return EFI_VOLUME_CORRUPTED;
		if(++search->visited>EFI_FV_SECTION_LIMIT)return EFI_OUT_OF_RESOURCES;
		efi_section_header header;
		memcpy(&header,bytes+at,sizeof(header));
		size_t length=efi_fv_size24(header.size),fixed=sizeof(header);
		if(length==EFI_SECTION_EXTENDED_SIZE){
			uint32_t extended;
			fixed=sizeof(efi_section_header2);
			if(fixed>size-at)return EFI_VOLUME_CORRUPTED;
			memcpy(&extended,bytes+at+sizeof(header),sizeof(extended));
			if(extended<EFI_SECTION_EXTENDED_SIZE)return EFI_VOLUME_CORRUPTED;
			length=extended;
		}
		if(length<fixed||length>size-at)return EFI_VOLUME_CORRUPTED;
		if(search->type==EFI_SECTION_ALL||search->type==header.type){
			if(!search->instance){
				size_t output_size=length-fixed;
				void*data=vmalloc(MAX(output_size,1));
				if(!data)return EFI_OUT_OF_RESOURCES;
				memcpy(data,bytes+at+fixed,output_size);
				*search->out=(efi_fv_section){data,output_size,authentication};
				return EFI_SUCCESS;
			}
			search->instance--;
		}
		if(header.type==EFI_SECTION_COMPRESSION||header.type==EFI_SECTION_GUID_DEFINED||header.type==EFI_SECTION_DISPOSABLE){
			efi_status status=encapsulated(search,bytes+at,length,fixed,(efi_section_type)header.type,depth,authentication);
			if(status!=EFI_NOT_FOUND)return status;
		}
		size_t next=round_up(at+length,4);
		if(next>size){
			/* A final section need not include alignment bytes after its payload. */
			return at+length==size?EFI_NOT_FOUND:EFI_VOLUME_CORRUPTED;
		}
		at=next;
	}
	return EFI_NOT_FOUND;
}

efi_status efi_fv_section_find(
	const efi_fv_view*view,const efi_fv_file*file,efi_section_type type,size_t instance,
	const efi_fv_extract_ops*ops,void*context,efi_fv_section*section
){
	if(!section)return EFI_INVALID_PARAMETER;
	memzero(section,sizeof(*section));
	if(!view||!file||!view->bytes||file->offset>view->size||file->size>view->size-file->offset)return EFI_INVALID_PARAMETER;
	if(file->type==EFI_FV_FILE_RAW)return EFI_NOT_FOUND;
	section_search search={.type=type,.instance=instance,.ops=ops,.context=context,.out=section};
	return sections_walk(&search,view->bytes+file->offset,file->size,0,0);
}
