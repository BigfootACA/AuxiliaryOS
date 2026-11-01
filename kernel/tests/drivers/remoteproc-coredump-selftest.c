#define TAG "remoteproc-coredump-test"
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<elf.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/coredump.h"

typedef struct dump_fixture{
	device dev;
	remoteproc rproc;
	uint8_t first[7],second[12];
	uint64_t second_address;
	unsigned reads,allocations,releases,boots;
	int read_error,stop_error;
	bool fail_allocation,resources,processor,ordered;
}dump_fixture;

static unsigned passed,failed;

static bool check(bool condition,const char*message){
	if(condition){passed++;return true;}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static int dump_source(
	remoteproc*rproc,uint64_t address,size_t offset,void*out,size_t size,void*private
){
	dump_fixture*fixture=rproc->private;
	const uint8_t*source;
	size_t length;
	(void)private;
	fixture->reads++;
	if(fixture->read_error)return fixture->read_error;
	if(fixture->boots)fixture->ordered=!fixture->processor&&fixture->resources;
	if(address==0x8000){source=fixture->first,length=sizeof(fixture->first);}
	else if(address==fixture->second_address){source=fixture->second,length=sizeof(fixture->second);}
	else return EACCES;
	if(offset>length||size>length-offset)return EOVERFLOW;
	memcpy(out,source+offset,size);
	return 0;
}

static int default_source(remoteproc*rproc,uint64_t address,void*out,size_t size){
	return dump_source(rproc,address,0,out,size,NULL);
}

static int prepare(remoteproc*rproc){
	dump_fixture*fixture=rproc->private;
	fixture->resources=true;
	return 0;
}

static int load(remoteproc*rproc,const firmware*image){
	(void)rproc;
	return image&&image->size==4?0:EBADMSG;
}

static int start(remoteproc*rproc){
	dump_fixture*fixture=rproc->private;
	fixture->processor=true,fixture->boots++;
	if(fixture->boots>1)memzero(fixture->first,sizeof(fixture->first));
	return 0;
}

static int stop(remoteproc*rproc){
	dump_fixture*fixture=rproc->private;
	if(fixture->stop_error)return fixture->stop_error;
	fixture->processor=false;
	return 0;
}

static void unprepare(remoteproc*rproc){
	dump_fixture*fixture=rproc->private;
	fixture->resources=false;
}

static const remoteproc_ops dump_ops={
	.prepare=prepare,.load=load,.start=start,.stop=stop,.unprepare=unprepare,
	.dump_read=default_source,.coredump=remoteproc_coredump_capture,
};

static dump_fixture*fixture_create(bool elf64,bool sections){
	dump_fixture*fixture=zalloc(sizeof(*fixture));
	int result;
	if(!fixture)return NULL;
	fixture->second_address=elf64?UINT64_C(0x180000018):0x18000;
	for(unsigned index=0;index<sizeof(fixture->first);index++)fixture->first[index]=0x10+index;
	for(unsigned index=0;index<sizeof(fixture->second);index++)fixture->second[index]=0x30+index;
	result=remoteproc_init(&fixture->rproc,&fixture->dev,"rproc-dump-test",
		&dump_ops,"/tmp/rproc-dump-test.bin",fixture,false);
	if(!result)result=remoteproc_coredump_set_elf_info(&fixture->rproc,
		elf64?ELFCLASS64:ELFCLASS32,elf64?EM_AARCH64:EM_ARM,0x8001,sections);
	if(!result)result=remoteproc_coredump_add_custom_segment(&fixture->rproc,
		0x8000,sizeof(fixture->first),"alpha",NULL,NULL);
	if(!result)result=remoteproc_coredump_add_custom_segment(&fixture->rproc,
		fixture->second_address,sizeof(fixture->second),"beta",dump_source,fixture);
	if(result){remoteproc_coredump_cleanup(&fixture->rproc);free(fixture);return NULL;}
	return fixture;
}

static void fixture_destroy(dump_fixture*fixture){
	fixture->stop_error=0,fixture->read_error=0;
	if(fixture->rproc.registered)(void)remoteproc_unregister(&fixture->rproc);
	remoteproc_coredump_cleanup(&fixture->rproc);
	free(fixture);
}

static void elf_case(bool elf64,bool sections){
	dump_fixture*fixture=fixture_create(elf64,sections);
	remoteproc_dump_snapshot*snapshot=NULL;
	union{Elf64_Ehdr alignment;uint8_t bytes[512];}image;
	size_t done=0,size,payload;
	uint8_t cross[7],expected[]={0x14,0x15,0x16,0x30,0x31,0x32,0x33};
	if(!check(fixture!=NULL,"create an ELF snapshot fixture"))return;
	if(!check(!remoteproc_coredump_capture(&fixture->rproc),"capture two noncontiguous segments"))goto out;
	snapshot=remoteproc_dump_get(&fixture->rproc);
	if(!check(snapshot!=NULL,"acquire the completed immutable snapshot"))goto out;
	size=remoteproc_dump_size(snapshot);
	payload=sections?(elf64?340U:232U):(elf64?176U:116U);
	check(size==payload+19U&&fixture->reads==2,"snapshot size includes exact headers, names and payloads");
	if(!check(size<=sizeof(image.bytes)&&!remoteproc_dump_read(snapshot,0,image.bytes,
		size,&done)&&done==size,"read the complete ELF snapshot"))goto out;
	check(!memcmp(image.bytes,ELFMAG,SELFMAG)&&image.bytes[EI_CLASS]==(elf64?ELFCLASS64:ELFCLASS32)&&
		image.bytes[EI_DATA]==ELFDATA2LSB&&image.bytes[EI_VERSION]==EV_CURRENT,
		"ELF identity uses the requested class and little endian encoding");
	if(elf64){
		const Elf64_Ehdr*header=(const void*)image.bytes;
		check(le16toh(header->e_type)==ET_CORE&&le16toh(header->e_machine)==EM_AARCH64&&
			le32toh(header->e_version)==EV_CURRENT&&le64toh(header->e_entry)==0x8001&&
			le16toh(header->e_ehsize)==64,"ELF64 core header has exact type, machine, entry and size");
		if(sections){
			const Elf64_Shdr*section=(const void*)(image.bytes+64);
			check(!header->e_phoff&&!header->e_phnum&&le64toh(header->e_shoff)==64&&
				le16toh(header->e_shentsize)==64&&le16toh(header->e_shnum)==4&&
				le16toh(header->e_shstrndx)==1,"ELF64 section table locates four exact headers");
			check(!memcmp(section,&(Elf64_Shdr){0},sizeof(*section))&&
				le32toh(section[1].sh_type)==SHT_STRTAB&&le64toh(section[1].sh_offset)==320&&
				le64toh(section[1].sh_size)==20,"ELF64 null and name-table sections are exact");
			check(le32toh(section[2].sh_name)==9&&le32toh(section[3].sh_name)==15&&
				le64toh(section[2].sh_addr)==0x8000&&le64toh(section[2].sh_offset)==340&&
				le64toh(section[2].sh_size)==7&&le64toh(section[3].sh_addr)==fixture->second_address&&
				le64toh(section[3].sh_offset)==347&&le64toh(section[3].sh_size)==12,
				"ELF64 named sections preserve device addresses and exact file ranges");
		}else{
			const Elf64_Phdr*program=(const void*)(image.bytes+64);
			check(!header->e_shoff&&!header->e_shnum&&le64toh(header->e_phoff)==64&&
				le16toh(header->e_phentsize)==56&&le16toh(header->e_phnum)==2,
				"ELF64 program table locates two exact headers");
			check(le32toh(program[0].p_type)==PT_LOAD&&le32toh(program[0].p_flags)==7&&
				le64toh(program[0].p_offset)==176&&le64toh(program[0].p_vaddr)==0x8000&&
				program[0].p_vaddr==program[0].p_paddr&&le64toh(program[0].p_filesz)==7&&
				program[0].p_filesz==program[0].p_memsz&&!program[0].p_align&&
				le64toh(program[1].p_offset)==183&&le64toh(program[1].p_vaddr)==fixture->second_address&&
				le64toh(program[1].p_filesz)==12,"ELF64 load headers preserve noncontiguous memory ranges");
		}
	}else{
		const Elf32_Ehdr*header=(const void*)image.bytes;
		check(le16toh(header->e_type)==ET_CORE&&le16toh(header->e_machine)==EM_ARM&&
			le32toh(header->e_version)==EV_CURRENT&&le32toh(header->e_entry)==0x8001&&
			le16toh(header->e_ehsize)==52,"ELF32 core header has exact type, machine, entry and size");
		if(sections){
			const Elf32_Shdr*section=(const void*)(image.bytes+52);
			check(!header->e_phoff&&!header->e_phnum&&le32toh(header->e_shoff)==52&&
				le16toh(header->e_shentsize)==40&&le16toh(header->e_shnum)==4&&
				le16toh(header->e_shstrndx)==1,"ELF32 section table locates four exact headers");
			check(!memcmp(section,&(Elf32_Shdr){0},sizeof(*section))&&
				le32toh(section[1].sh_type)==SHT_STRTAB&&le32toh(section[1].sh_offset)==212&&
				le32toh(section[1].sh_size)==20,"ELF32 null and name-table sections are exact");
			check(le32toh(section[2].sh_name)==9&&le32toh(section[3].sh_name)==15&&
				le32toh(section[2].sh_addr)==0x8000&&le32toh(section[2].sh_offset)==232&&
				le32toh(section[2].sh_size)==7&&le32toh(section[3].sh_addr)==fixture->second_address&&
				le32toh(section[3].sh_offset)==239&&le32toh(section[3].sh_size)==12,
				"ELF32 named sections preserve device addresses and exact file ranges");
		}else{
			const Elf32_Phdr*program=(const void*)(image.bytes+52);
			check(!header->e_shoff&&!header->e_shnum&&le32toh(header->e_phoff)==52&&
				le16toh(header->e_phentsize)==32&&le16toh(header->e_phnum)==2,
				"ELF32 program table locates two exact headers");
			check(le32toh(program[0].p_type)==PT_LOAD&&le32toh(program[0].p_flags)==7&&
				le32toh(program[0].p_offset)==116&&le32toh(program[0].p_vaddr)==0x8000&&
				program[0].p_vaddr==program[0].p_paddr&&le32toh(program[0].p_filesz)==7&&
				program[0].p_filesz==program[0].p_memsz&&!program[0].p_align&&
				le32toh(program[1].p_offset)==123&&le32toh(program[1].p_vaddr)==fixture->second_address&&
				le32toh(program[1].p_filesz)==12,"ELF32 load headers preserve noncontiguous memory ranges");
		}
	}
	if(sections)check(!memcmp(image.bytes+payload-20,"\0STR_TBL\0alpha\0beta",20),
		"section string table contains exact terminated names");
	check(!memcmp(image.bytes+payload,fixture->first,7)&&
		!memcmp(image.bytes+payload+7,fixture->second,12),"snapshot copies both readers byte for byte");
	check(!remoteproc_dump_read(snapshot,payload+4,cross,sizeof(cross),&done)&&
		done==sizeof(cross)&&!memcmp(cross,expected,sizeof(expected)),"reads can cross segment boundaries");
	check(!remoteproc_dump_read(snapshot,size-2,cross,sizeof(cross),&done)&&done==2&&
		cross[0]==0x3a&&cross[1]==0x3b,"reads are truncated exactly at snapshot EOF");
	check(!remoteproc_dump_read(snapshot,UINT64_MAX,cross,sizeof(cross),&done)&&!done,
		"offsets beyond EOF return no bytes without overflow");
	check(remoteproc_dump_read(snapshot,0,NULL,1,&done)==EINVAL,
		"reject a missing destination for a nonempty read");
out:
	remoteproc_dump_put(snapshot);
	fixture_destroy(fixture);
}

static void*test_allocate(size_t size,void*private){
	dump_fixture*fixture=private;
	fixture->allocations++;
	return fixture->fail_allocation?NULL:malloc(size);
}

static void test_release(void*data,void*private){
	dump_fixture*fixture=private;
	fixture->releases++;
	free(data);
}

static void error_cases(void){
	dump_fixture*fixture=fixture_create(false,false);
	remoteproc_dump_snapshot*original=NULL,*current=NULL;
	remoteproc_dump_allocator allocator={.allocate=test_allocate,.release=test_release,.private=fixture};
	unsigned reads;
	if(!check(fixture!=NULL,"create the dump failure fixture"))return;
	if(!check(!remoteproc_coredump_capture(&fixture->rproc),"preserve a valid snapshot before errors"))goto out;
	original=remoteproc_dump_get(&fixture->rproc);
	fixture->fail_allocation=true;
	check(remoteproc_coredump_capture_with_allocator(&fixture->rproc,&allocator)==ENOMEM&&
		fixture->allocations==1&&!fixture->releases,"allocation failure publishes no incomplete snapshot");
	fixture->fail_allocation=false,fixture->read_error=EACCES;
	check(remoteproc_coredump_capture_with_allocator(&fixture->rproc,&allocator)==EACCES&&
		fixture->allocations==2&&fixture->releases==1,"denied memory reads free the incomplete snapshot once");
	fixture->read_error=0;
	current=remoteproc_dump_get(&fixture->rproc);
	check(current==original,"failed captures retain the previous completed snapshot");
	remoteproc_dump_put(current),current=NULL;
	check(remoteproc_coredump_set_elf_info(&fixture->rproc,0,EM_ARM,0,false)==EINVAL&&
		remoteproc_coredump_set_elf_info(&fixture->rproc,ELFCLASS32,EM_ARM,UINT64_C(1)<<32,false)==EOVERFLOW,
		"invalid ELF classes and truncated entry addresses are rejected");
	check(remoteproc_coredump_add_segment(&fixture->rproc,UINT64_MAX,2)==EOVERFLOW&&
		remoteproc_coredump_add_segment(&fixture->rproc,0,0)==EINVAL,
		"overflowing and empty device ranges are rejected before allocation");
	check(remoteproc_coredump_add_custom_segment(&fixture->rproc,0,1,
		"01234567890123456789012345678901",NULL,NULL)==ENAMETOOLONG,
		"section names cannot overrun fixed segment metadata");
	reads=fixture->reads;
	fixture->rproc.dump_limit=1;
	check(remoteproc_coredump_capture(&fixture->rproc)==EFBIG&&fixture->reads==reads,
		"the capture budget is checked before any source memory is read");
	fixture->rproc.dump_limit=0;
	remoteproc_coredump_clear_segments(&fixture->rproc);
	check(!remoteproc_coredump_add_segment(&fixture->rproc,UINT64_C(1)<<32,1)&&
		remoteproc_coredump_capture(&fixture->rproc)==EOVERFLOW&&fixture->reads==reads,
		"ELF32 cannot silently truncate a segment address");
	remoteproc_coredump_clear_segments(&fixture->rproc);
	check(!remoteproc_coredump_set_elf_info(&fixture->rproc,ELFCLASS64,EM_AARCH64,0,false)&&
		!remoteproc_coredump_add_segment(&fixture->rproc,0,SIZE_MAX)&&
		!remoteproc_coredump_add_segment(&fixture->rproc,0,2)&&
		remoteproc_coredump_capture(&fixture->rproc)==EOVERFLOW&&fixture->reads==reads,
		"combined segment size overflow is rejected before allocation or reads");
	remoteproc_coredump_clear_segments(&fixture->rproc);
	check(remoteproc_coredump_capture(&fixture->rproc)==ENOENT,
		"an empty segment list does not publish an empty ELF file");
out:
	remoteproc_dump_put(original);
	fixture_destroy(fixture);
}

typedef struct dump_read_race{
	remoteproc_dump_snapshot*snapshot;
	completion entered,release;
	uint8_t first[4],last[4];
}dump_read_race;

static int snapshot_reader(void*argument){
	dump_read_race*race=argument;
	size_t done=0;
	int result=remoteproc_dump_read(race->snapshot,0,race->first,sizeof(race->first),&done);
	complete(&race->entered);
	(void)wait_for_completion_uninterruptible(&race->release);
	if(!result)result=remoteproc_dump_read(race->snapshot,
		remoteproc_dump_size(race->snapshot)-4,race->last,sizeof(race->last),&done);
	remoteproc_dump_put(race->snapshot);
	return result;
}

static void reader_lifetime_case(void){
	dump_fixture*fixture=fixture_create(true,false);
	dump_read_race race={0};
	remoteproc_dump_allocator allocator={.allocate=test_allocate,.release=test_release,.private=fixture};
	task*worker=NULL;
	int code=-1;
	if(!check(fixture!=NULL,"create the snapshot lifetime fixture"))return;
	completion_init(&race.entered,"dump-read-entered");
	completion_init(&race.release,"dump-read-release");
	if(!check(!remoteproc_coredump_capture_with_allocator(&fixture->rproc,&allocator),
		"capture an independently owned snapshot buffer"))goto out;
	race.snapshot=remoteproc_dump_get(&fixture->rproc);
	worker=task_create_kernel_ex("rproc-dump-reader",snapshot_reader,&race,TASK_PRIORITY_DEFAULT,false);
	if(worker&&check(!task_start(worker),"start a snapshot stream reader")){
		if(check(!wait_for_completion_timeout(&race.entered,1000),"the snapshot reader consumes its header")){
			remoteproc_coredump_cleanup(&fixture->rproc);
			check(!fixture->releases&&!remoteproc_dump_get(&fixture->rproc)&&errno==ENOENT,
				"owner release detaches the dump while preserving an active reader's buffer");
		}
		complete(&race.release);
		check(!task_join(worker,&code)&&!code&&!memcmp(race.first,ELFMAG,4)&&
			!memcmp(race.last,"\x38\x39\x3a\x3b",4)&&fixture->releases==1,
			"the reader finishes intact and releases the final snapshot reference once");
		race.snapshot=NULL,worker=NULL;
	}else if(worker){task_free(worker);worker=NULL;}
out:
	remoteproc_dump_put(race.snapshot);
	fixture_destroy(fixture);
}

static void recovery_order_case(void){
	dump_fixture*fixture=fixture_create(true,false);
	remoteproc_dump_snapshot*snapshot=NULL;
	uint8_t bytes[7];
	size_t done=0;
	file*image=NULL;
	int result;
	if(!check(fixture!=NULL,"create the recovery dump fixture"))return;
	result=file_open(NULL,&image,"/tmp/rproc-dump-test.bin",FILE_CREATE|FILE_RW);
	if(!result)result=file_truncate(image,0);
	if(!result)result=file_write(image,"TEST",4,&done);
	if(image)file_unref(image);
	if(!check(!result&&done==4&&!remoteproc_register(&fixture->rproc)&&
		!remoteproc_boot(&fixture->rproc),"boot the fake processor before crash capture"))goto out;
	remoteproc_report_crash(&fixture->rproc,REMOTEPROC_FATAL_ERROR);
	fixture->stop_error=EACCES;
	check(remoteproc_recover(&fixture->rproc)==EACCES&&!fixture->reads&&
		!remoteproc_dump_get(&fixture->rproc)&&errno==ENOENT,
		"a failed stop never reads remote memory or publishes a dump");
	fixture->stop_error=0;
	check(!remoteproc_recover(&fixture->rproc)&&fixture->ordered&&fixture->boots==2&&
		!fixture->rproc.dump_error,"capture runs after stop and before resources or the old image are reused");
	snapshot=remoteproc_dump_get(&fixture->rproc);
	check(snapshot&&!remoteproc_dump_read(snapshot,176,bytes,sizeof(bytes),&done)&&
		done==sizeof(bytes)&&bytes[0]==0x10&&!fixture->first[0],
		"restarting over the carveout cannot overwrite its completed snapshot");
out:
	remoteproc_dump_put(snapshot);
	fixture_destroy(fixture);
}

static int remoteproc_coredump_selftest(void){
	elf_case(false,false);
	elf_case(true,false);
	elf_case(false,true);
	elf_case(true,true);
	error_cases();
	reader_lifetime_case();
	recovery_order_case();
	log_info("Remoteproc coredump self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(remoteproc_coredump,"remoteproc-coredump",
	"Remote processor ELF snapshot bounds, lifetime and recovery order",
	remoteproc_coredump_selftest,SELFTEST_DEFAULT);
