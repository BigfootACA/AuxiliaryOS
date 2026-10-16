/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"set-private.h"

static const acpi_table_identity default_identity={
	.oem_id={'A','U','X','O','S',' '},
	.oem_table_id={'A','U','X','O','S',' ',' ',' '},
	.oem_revision=1,
	.creator_id={'A','U','X',' '},
	.creator_revision=1,
};

void acpi_set_default_identity(acpi_table_identity*identity){
	*identity=default_identity;
}

void acpi_set_header(acpi_header*header,const acpi_table_identity*identity,const char signature[4],uint8_t revision,size_t size){
	memset(header,0,sizeof(*header));
	memcpy(header->signature,signature,4);
	header->length=size;
	header->revision=revision;
	memcpy(header->oem_id,identity->oem_id,sizeof(header->oem_id));
	memcpy(header->oem_table_id,identity->oem_table_id,sizeof(header->oem_table_id));
	header->oem_revision=identity->oem_revision;
	memcpy(header->creator_id,identity->creator_id,sizeof(header->creator_id));
	header->creator_revision=identity->creator_revision;
}

static bool valid_ascii(const char*text,size_t size){
	for(size_t i=0;i<size;i++)if(text[i]<0x20||text[i]>0x7e)return false;
	return true;
}

acpi_set_builder*acpi_set_create(const acpi_table_identity*identity){
	if(!identity)identity=&default_identity;
	if(
		!valid_ascii(identity->oem_id,sizeof(identity->oem_id))||
		!valid_ascii(identity->oem_table_id,sizeof(identity->oem_table_id))||
		!valid_ascii(identity->creator_id,sizeof(identity->creator_id))
	)EPRET(EINVAL);
	acpi_set_builder*builder=zalloc(sizeof(*builder));
	if(!builder)return NULL;
	mutex_init(&builder->lock,"acpi-set");
	builder->identity=*identity;
	return builder;
}

void acpi_set_destroy(acpi_set_builder*builder){
	if(!builder)return;
	for(unsigned i=0;i<builder->count;i++)free(builder->items[i].bytes);
	free(builder);
}

static int add_item(acpi_set_builder*builder,void*bytes,size_t size,acpi_set_item_kind kind,bool root,acpi_table_token*token){
	int error=0;
	mutex_lock_uninterruptible(&builder->lock);
	size_t charge=round_up(size,64);
	if(builder->count==ARRAY_SIZE(builder->items)||charge>ACPI_SOURCE_LIMIT-builder->bytes)error=E2BIG;
	else{
		unsigned index=builder->count++;
		builder->items[index]=(acpi_set_item){.bytes=bytes,.size=size,.kind=kind,.root=root};
		builder->bytes+=charge;
		*token=index+1;
	}
	mutex_unlock(&builder->lock);
	if(error)free(bytes);
	return error;
}

int acpi_set_add_table(
	acpi_set_builder*builder,const char signature[4],uint8_t revision,
	const void*payload,size_t size,acpi_table_token*token
){
	if(token)*token=ACPI_TABLE_TOKEN_NONE;
	if(!builder||!signature||!token||(!payload&&size)||!valid_ascii(signature,4))return EINVAL;
	if(size>ACPI_SOURCE_LIMIT-sizeof(acpi_header))return E2BIG;
	if(!memcmp(signature,"XSDT",4)||!memcmp(signature,"RSDT",4)||!memcmp(signature,"FACS",4))return EINVAL;
	size_t length=sizeof(acpi_header)+size;
	if(!memcmp(signature,"FACP",4)&&length<sizeof(acpi_fadt_links))return EINVAL;
	if(!memcmp(signature,"BGRT",4)&&length<sizeof(acpi_bgrt))return EINVAL;
	acpi_header*header=malloc(length);
	if(!header)return ENOMEM;
	acpi_set_header(header,&builder->identity,signature,revision,length);
	if(size)memcpy(header+1,payload,size);
	header->checksum=0-acpi_checksum(header,length);
	return add_item(builder,header,length,ACPI_SET_DESCRIPTION,memcmp(signature,"DSDT",4)!=0,token);
}

int acpi_set_add_facs(acpi_set_builder*builder,const void*data,size_t size,acpi_table_token*token){
	if(token)*token=ACPI_TABLE_TOKEN_NONE;
	if(!builder||!data||!token||size<64)return EINVAL;
	if(size>ACPI_SOURCE_LIMIT)return E2BIG;
	uint32_t length;
	memcpy(&length,(const uint8_t*)data+4,sizeof(length));
	if(memcmp(data,"FACS",4)||length!=size)return EINVAL;
	void*copy=memdup(data,size);
	if(!copy)return ENOMEM;
	return add_item(builder,copy,size,ACPI_SET_FACS,false,token);
}

int acpi_set_add_asset(acpi_set_builder*builder,const void*data,size_t size,acpi_table_token*token){
	if(token)*token=ACPI_TABLE_TOKEN_NONE;
	if(!builder||!data||!size||!token)return EINVAL;
	if(size>ACPI_SOURCE_LIMIT)return E2BIG;
	void*copy=memdup(data,size);
	if(!copy)return ENOMEM;
	return add_item(builder,copy,size,ACPI_SET_ASSET,false,token);
}

int acpi_set_link(acpi_set_builder*builder,acpi_table_token origin,acpi_table_link link,acpi_table_token target){
	if(!builder)return EINVAL;
	int error=EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	if(!origin||!target||origin>builder->count||target>builder->count||origin==target)goto done;
	acpi_set_item*from=builder->items+origin-1,*to=builder->items+target-1;
	acpi_header*header=from->bytes;
	if(from->kind!=ACPI_SET_DESCRIPTION)goto done;
	acpi_table_token*slot=NULL;
	switch(link){
		case ACPI_TABLE_LINK_DSDT:
			if(memcmp(header->signature,"FACP",4)||from->size<sizeof(acpi_fadt_links))goto done;
			if(to->kind!=ACPI_SET_DESCRIPTION||memcmp(((acpi_header*)to->bytes)->signature,"DSDT",4))goto done;
			slot=&from->dsdt;
			break;
		case ACPI_TABLE_LINK_FACS:
			if(memcmp(header->signature,"FACP",4)||from->size<sizeof(acpi_fadt_links)||to->kind!=ACPI_SET_FACS)goto done;
			slot=&from->facs;
			break;
		case ACPI_TABLE_LINK_BGRT_IMAGE:
			if(memcmp(header->signature,"BGRT",4)||from->size<sizeof(acpi_bgrt)||to->kind!=ACPI_SET_ASSET)goto done;
			slot=&from->asset;
			break;
		default:goto done;
	}
	if(*slot)error=EEXIST;
	else{
		*slot=target;
		error=0;
	}
done:
	mutex_unlock(&builder->lock);
	return error;
}

acpi_snapshot*acpi_set_finish(acpi_set_builder*builder){
	if(!builder)EPRET(EINVAL);
	mutex_lock_uninterruptible(&builder->lock);
	acpi_snapshot*snapshot=acpi_set_assemble_locked(builder);
	mutex_unlock(&builder->lock);
	return snapshot;
}
