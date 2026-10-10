/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pe-resource-test"
#include<kernel/task/pe-resource.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/page.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define RESOURCE_FIXTURE_RVA 0x100U
#define RESOURCE_FIXTURE_SIZE 0x200U
#define RESOURCE_PAYLOAD_RVA 0x300U

static unsigned passed,failed;
static const uint16_t hii_type[]={'H','I','I'};

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static void init(uint8_t*backing,pe_image*image,pe_section_header*section){
	memzero(backing,PAGE_SIZE);
	*section=(pe_section_header){.virtual_address=RESOURCE_FIXTURE_RVA,.raw_data_size=0x300,.misc.virtual_size=0x400,.flags=PE_SCN_MEM_READ};
	*image=(pe_image){.size=PAGE_SIZE,.headers_size=0x100,.sections=section,.section_count=1,.resources={RESOURCE_FIXTURE_RVA,RESOURCE_FIXTURE_SIZE}};
	pe_resource_directory root={.named_count=1},branch={.id_count=1};
	pe_resource_entry type={PE_RESOURCE_NAME_STRING|0x60,PE_RESOURCE_DATA_DIRECTORY|0x18};
	pe_resource_entry name={1,PE_RESOURCE_DATA_DIRECTORY|0x30},language={0x409,0x48};
	pe_resource_data data={RESOURCE_PAYLOAD_RVA,16,0,0};
	uint16_t string[]={3,'H','I','I'};
	uint8_t*table=backing+RESOURCE_FIXTURE_RVA;
	memcpy(table,&root,sizeof(root));
	memcpy(table+0x10,&type,sizeof(type));
	memcpy(table+0x18,&branch,sizeof(branch));
	memcpy(table+0x28,&name,sizeof(name));
	memcpy(table+0x30,&branch,sizeof(branch));
	memcpy(table+0x40,&language,sizeof(language));
	memcpy(table+0x48,&data,sizeof(data));
	memcpy(table+0x60,string,sizeof(string));
	memset(backing+RESOURCE_PAYLOAD_RVA,0xa5,16);
}

static int lookup(pe_image*image,uint8_t*backing){
	pe_resource_data output={0};
	return pe_image_resource_find(image,backing,PAGE_SIZE,hii_type,ARRAY_SIZE(hii_type),&output);
}

static int resource_selftest(void){
	uint8_t*backing=malloc(PAGE_SIZE);
	if(!backing)return ENOMEM;
	passed=failed=0;
	pe_image image;
	pe_section_header section;
	pe_resource_data output={0};
	init(backing,&image,&section);
	check(!pe_image_resource_find(&image,backing,PAGE_SIZE,hii_type,ARRAY_SIZE(hii_type),&output)&&
		output.virtual_address==RESOURCE_PAYLOAD_RVA&&output.size==16,"named resource lookup walks type, name and language to initialized payload");
	output=(pe_resource_data){1,2,3,4};
	pe_resource_data guard=output;
	const uint16_t absent[]={'F','O','O'};
	check(pe_image_resource_find(&image,backing,PAGE_SIZE,absent,ARRAY_SIZE(absent),&output)==ENOENT&&!memcmp(&output,&guard,sizeof(output)),
		"missing named resource leaves output unchanged");
	check(pe_image_resource_find(&image,backing,PAGE_SIZE-1,hii_type,ARRAY_SIZE(hii_type),&output)==E2BIG,
		"resource lookup validates the actual mapped image capacity");
	image.resources.size=0;
	check(lookup(&image,backing)==ENOENT,"images without resource directories remain valid");
	init(backing,&image,&section);
	section.raw_data_size=0x80;
	check(lookup(&image,backing)==ENOEXEC,"resource directory cannot extend into uninitialized section bytes");
	init(backing,&image,&section);
	uint8_t*table=backing+RESOURCE_FIXTURE_RVA;
	((pe_resource_directory*)table)->named_count=UINT16_MAX;
	check(lookup(&image,backing)==ENOEXEC,"directory count cannot extend beyond its resource extent");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x10))->name=PE_RESOURCE_NAME_STRING|RESOURCE_FIXTURE_SIZE;
	check(lookup(&image,backing)==ENOEXEC,"resource string offset is bounded before length access");
	init(backing,&image,&section);
	uint16_t length=UINT16_MAX;
	memcpy(table+0x60,&length,sizeof(length));
	check(lookup(&image,backing)==ENOEXEC,"UTF16 resource name length cannot exceed metadata backing");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x10))->name=1;
	check(lookup(&image,backing)==ENOEXEC,"named and integer directory partitions must match entry flags");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x10))->offset=PE_RESOURCE_DATA_DIRECTORY;
	check(lookup(&image,backing)==ENOEXEC,"root cycle is rejected without recursion or a hang");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x28))->offset=PE_RESOURCE_DATA_DIRECTORY|0x18;
	check(lookup(&image,backing)==ENOEXEC,"ancestor directory cycle is rejected");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x40))->offset=PE_RESOURCE_DATA_DIRECTORY|0x78;
	check(lookup(&image,backing)==ENOEXEC,"directory depth is bounded to the PE resource hierarchy");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x40))->offset=RESOURCE_FIXTURE_SIZE-4;
	check(lookup(&image,backing)==ENOEXEC,"truncated leaf descriptors cannot be read outside the directory");
	init(backing,&image,&section);
	((pe_resource_data*)(table+0x48))->virtual_address=UINT32_MAX;
	check(lookup(&image,backing)==ENOEXEC,"payload address and extent must lie within the image");
	init(backing,&image,&section);
	((pe_resource_data*)(table+0x48))->virtual_address=0x400;
	check(lookup(&image,backing)==ENOEXEC,"resource payload cannot be backed only by BSS");
	init(backing,&image,&section);
	((pe_resource_data*)(table+0x48))->reserved=1;
	check(lookup(&image,backing)==ENOEXEC,"reserved leaf fields must be zero");
	init(backing,&image,&section);
	((pe_resource_data*)(table+0x48))->size=0;
	check(lookup(&image,backing)==ENOEXEC,"empty resource payload cannot become an interface");
	init(backing,&image,&section);
	pe_resource_entry item=*(pe_resource_entry*)(table+0x10);
	((pe_resource_directory*)table)->named_count=2;
	memcpy(table+0x18,&item,sizeof(item));
	check(lookup(&image,backing)==ENOEXEC,"duplicate type entries are rejected as ambiguous");
	init(backing,&image,&section);
	((pe_resource_entry*)(table+0x10))->offset=0x48;
	check(!lookup(&image,backing),"direct named-type data leaf is supported without synthetic subdirectories");
	free(backing);
	log_info("PE resource self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pe_resource,"pe-resource","Bounded PE resource hierarchy lookup",resource_selftest,SELFTEST_DEFAULT);
