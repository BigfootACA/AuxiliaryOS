#define TAG "qcom-minidump-test"
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<elf.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/qcom-minidump.h"
#include"../../drivers/remoteproc/qcom-q6v5-pas/qcom-q6v5-pas.h"
#include"../../drivers/remoteproc/qcom-q6v5-mss/qcom-q6v5-mss.h"

#define DUMP_PHYSICAL UINT64_C(0x88000000)
#define DUMP_DEVICE UINT64_C(0x9000)

typedef struct minidump_fixture{
	device dev;
	remoteproc rproc;
	qcom_dump_memory memory;
	union{uint64_t alignment;uint8_t bytes[80];}toc;
	uint8_t bytes[512];
	unsigned dump_calls;
	bool deny_reclaim;
}minidump_fixture;

static unsigned passed,failed;

static bool check(bool condition,const char*message){
	if(condition){passed++;return true;}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static qcom_minidump_subsystem*subsystem(minidump_fixture*fixture){
	return (void*)(fixture->toc.bytes+16+32);
}

static qcom_minidump_region*regions(minidump_fixture*fixture){
	return (void*)(fixture->bytes+128);
}

static void reset_toc(minidump_fixture*fixture){
	qcom_minidump_toc*toc=(void*)fixture->toc.bytes;
	qcom_minidump_region*table=regions(fixture);
	memzero(&fixture->toc,sizeof(fixture->toc));
	for(unsigned index=0;index<sizeof(fixture->bytes);index++)fixture->bytes[index]=index;
	toc->status=htole32(1),toc->revision=htole32(1),toc->enabled=htole32(1);
	*subsystem(fixture)=(qcom_minidump_subsystem){
		.status=htole32(1),.enabled=htole32(QCOM_MINIDUMP_ENABLED),
		.encryption_status=htole32(QCOM_MINIDUMP_ENCRYPTION_DONE),
		.region_count=htole32(2),.regions_base=htole64(DUMP_PHYSICAL+128),
	};
	memzero(table,2*sizeof(*table));
	memcpy(table[0].name,"alpha",sizeof("alpha"));
	memcpy(table[1].name,"0123456789abcdef",16);
	table[0].valid=table[1].valid=htole32(QCOM_MINIDUMP_REGION_VALID);
	table[0].address=htole64(DUMP_PHYSICAL+300),table[0].size=htole64(4);
	table[1].address=htole64(DUMP_PHYSICAL+400),table[1].size=htole64(8);
	fixture->memory=(qcom_dump_memory){
		.mapped=fixture->bytes,.physical=DUMP_PHYSICAL,.device_address=DUMP_DEVICE,
		.size=sizeof(fixture->bytes),.stopped=true,.accessible=true,
	};
}

static int source_read(remoteproc*rproc,uint64_t address,void*out,size_t size){
	minidump_fixture*fixture=rproc->private;
	return qcom_dump_read_memory(&fixture->memory,false,address,out,size);
}

static int capture(remoteproc*rproc){
	minidump_fixture*fixture=rproc->private;
	fixture->dump_calls++;
	return qcom_minidump_capture(rproc,1,fixture->toc.bytes,sizeof(fixture->toc.bytes),&fixture->memory);
}

static int fake_load(remoteproc*rproc,const firmware*image){
	(void)rproc;
	return image&&image->size==4?0:EINVAL;
}

static int fake_start(remoteproc*rproc){
	minidump_fixture*fixture=rproc->private;
	fixture->memory.stopped=false,fixture->memory.accessible=false;
	return 0;
}

static int fake_scm_stop(remoteproc*rproc){
	minidump_fixture*fixture=rproc->private;
	if(fixture->deny_reclaim)return EACCES;
	fixture->memory.stopped=true,fixture->memory.accessible=true;
	return 0;
}

static const remoteproc_ops fixture_ops={
	.load=fake_load,.start=fake_start,.stop=fake_scm_stop,
	.dump_read=source_read,.coredump=capture,
};

static minidump_fixture*fixture_create(void){
	minidump_fixture*fixture=zalloc(sizeof(*fixture));
	int result;
	if(!fixture)return NULL;
	reset_toc(fixture);
	result=remoteproc_init(&fixture->rproc,&fixture->dev,"qcom-minidump-test",
		&fixture_ops,"/tmp/qcom-minidump-test.bin",fixture,false);
	if(!result)result=remoteproc_coredump_set_elf_info(&fixture->rproc,ELFCLASS32,EM_ARM,DUMP_DEVICE,false);
	if(!result)result=remoteproc_coredump_add_segment(&fixture->rproc,DUMP_DEVICE,16);
	if(result){remoteproc_coredump_cleanup(&fixture->rproc);free(fixture);return NULL;}
	return fixture;
}

static void fixture_destroy(minidump_fixture*fixture){
	fixture->deny_reclaim=false,fixture->memory.mapped=fixture->bytes;
	if(fixture->rproc.registered)(void)remoteproc_unregister(&fixture->rproc);
	remoteproc_coredump_cleanup(&fixture->rproc);
	free(fixture);
}

static void valid_cases(minidump_fixture*fixture){
	remoteproc_dump_snapshot*snapshot=NULL;
	remoteproc_dump_segment*full=fixture->rproc.dump_segments;
	union{Elf64_Ehdr alignment;uint8_t bytes[512];}image;
	size_t done=0;
	if(!check(!capture(&fixture->rproc),"capture a valid decrypted minidump"))return;
	check(fixture->rproc.dump_segments==full&&!fixture->rproc.dump_sections,
		"minidump capture restores the registered full-dump segments and layout");
	snapshot=remoteproc_dump_get(&fixture->rproc);
	if(check(snapshot&&!remoteproc_dump_read(snapshot,0,image.bytes,sizeof(image.bytes),&done),
		"read the completed named minidump")){
		const Elf32_Ehdr*header=(const void*)image.bytes;
		const Elf32_Shdr*section=(const void*)(image.bytes+52);
		check(done==255&&le16toh(header->e_shnum)==4&&!header->e_phnum,
			"minidump has two named ELF32 sections with exact total size");
		check(le32toh(section[2].sh_addr)==DUMP_PHYSICAL+300&&
			le32toh(section[3].sh_addr)==DUMP_PHYSICAL+400&&
			le32toh(section[2].sh_size)==4&&le32toh(section[3].sh_size)==8,
			"minidump section addresses and lengths match the validated regions");
		check(!memcmp(image.bytes+212,"\0STR_TBL\0alpha\0",15)&&
			!strcmp((char*)image.bytes+227,"0123456789abcde"),
			"unterminated firmware region names are bounded as in Linux");
		check(!memcmp(image.bytes+243,fixture->bytes+300,4)&&
			!memcmp(image.bytes+247,fixture->bytes+400,8),"minidump payload copies only the selected physical ranges");
	}
	remoteproc_dump_put(snapshot);
	subsystem(fixture)->enabled=0;
	check(!capture(&fixture->rproc),"a disabled subsystem falls back to the registered full dump");
	snapshot=remoteproc_dump_get(&fixture->rproc);
	if(check(snapshot&&!remoteproc_dump_read(snapshot,0,image.bytes,sizeof(image.bytes),&done),
		"read the full-dump fallback")){
		const Elf32_Ehdr*header=(const void*)image.bytes;
		check(done==100&&le16toh(header->e_phnum)==1&&!header->e_shnum&&
			!memcmp(image.bytes+84,fixture->bytes,16),"fallback preserves the program headers and full payload");
	}
	remoteproc_dump_put(snapshot);
	reset_toc(fixture);
}

static void invalid_cases(minidump_fixture*fixture){
	remoteproc_dump_snapshot*original=remoteproc_dump_get(&fixture->rproc),*current;
	const void*invalid=(const void*)1;
	fixture->memory.mapped=invalid;
	check(qcom_minidump_capture(&fixture->rproc,1,NULL,80,&fixture->memory)==ENOENT,
		"missing minidump TOC causes no physical read");
	check(qcom_minidump_capture(&fixture->rproc,1,invalid,15,&fixture->memory)==EMSGSIZE,
		"a short global TOC is rejected before even its status is read");
	check(qcom_minidump_capture(&fixture->rproc,UINT_MAX,fixture->toc.bytes,80,&fixture->memory)==ERANGE,
		"an overflowing subsystem index cannot escape the SMEM item");
	check(qcom_minidump_capture(&fixture->rproc,1,fixture->toc.bytes,79,&fixture->memory)==ERANGE,
		"a truncated subsystem TOC is rejected before physical reads");
	((qcom_minidump_toc*)fixture->toc.bytes)->status=0;
	check(capture(&fixture->rproc)==ENOENT,"an uninitialized global TOC causes no physical read");
	((qcom_minidump_toc*)fixture->toc.bytes)->status=htole32(1);
	subsystem(fixture)->encryption_status=0;
	check(capture(&fixture->rproc)==EAGAIN,"undecrypted data never falls back to a memory copy");
	subsystem(fixture)->encryption_status=htole32(QCOM_MINIDUMP_ENCRYPTION_DONE);
	subsystem(fixture)->region_count=htole32(UINT32_MAX);
	check(capture(&fixture->rproc)==EFBIG,"unbounded region counts are rejected before mapping the table");
	subsystem(fixture)->region_count=0;
	check(capture(&fixture->rproc)==ENODATA,"an empty initialized region table publishes no dump");
	subsystem(fixture)->region_count=htole32(2);
	subsystem(fixture)->regions_base=htole64(UINT64_MAX);
	check(capture(&fixture->rproc)==ERANGE,"an overflowing region-table pointer is outside the trusted carveout");
	reset_toc(fixture);
	regions(fixture)[1].address=htole64(DUMP_PHYSICAL+sizeof(fixture->bytes)-1);
	check(capture(&fixture->rproc)==ERANGE,"a region extending past the carveout rejects the whole mini snapshot");
	reset_toc(fixture);
	regions(fixture)[0].size=htole64(UINT64_MAX);
	check(capture(&fixture->rproc)!=0,"a corrupt 64-bit region size cannot wrap a copy range");
	reset_toc(fixture);
	regions(fixture)[0].address=htole64(UINT64_MAX);
	check(capture(&fixture->rproc)==ERANGE,"a corrupt payload address is never mapped or read");
	reset_toc(fixture);
	fixture->memory.mapped=invalid,fixture->memory.accessible=false;
	check(capture(&fixture->rproc)==EACCES,"retained secure ownership rejects minidump before any copy");
	fixture->memory.accessible=true,fixture->memory.stopped=false;
	check(capture(&fixture->rproc)==EACCES,"a live processor rejects minidump before any copy");
	reset_toc(fixture);
	current=remoteproc_dump_get(&fixture->rproc);
	check(current==original,"every invalid minidump retains the prior complete snapshot");
	remoteproc_dump_put(current),remoteproc_dump_put(original);
}

static void driver_guard_cases(void){
	qcom_pas*pas=zalloc(sizeof(*pas));
	qcom_mss*mss=zalloc(sizeof(*mss));
	uint8_t memory[16]={1,2,3,4},out[4]={0};
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	if(!check(pas&&mss,"allocate PAS and MSS dump guard fixtures"))goto out;
	pas->rproc.private=pas,pas->mem_region=(void*)1;
	pas->mem_reloc=DUMP_DEVICE,pas->mem_size=sizeof(memory);
	check(qcom_pas_dump_read(&pas->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"PAS without a successful shutdown proof cannot read even a mapped address");
	pas->dump_ready=true,pas->main_started=true;
	check(qcom_pas_dump_read(&pas->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"PAS rejects reads while firmware is running");
	pas->main_started=false,pas->assigned_count=1;
	check(qcom_pas_dump_read(&pas->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"PAS rejects reads after a failed ownership reclaim");
	pas->assigned_count=0,pas->pas_context.firmware_bridged=true;
	check(qcom_pas_dump_read(&pas->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"PAS rejects a retained firmware bridge");
	pas->pas_context.firmware_bridged=false;
	check(qcom_pas_dump_read(&pas->rproc,UINT64_MAX,out,sizeof(out))==ERANGE,
		"PAS rejects overflow addresses before accessing its mapping");
	pas->mem_region=memory;
	check(!qcom_pas_dump_read(&pas->rproc,DUMP_DEVICE,out,sizeof(out))&&
		!memcmp(out,memory,sizeof(out)),"PAS copies a bounded range after confirmed stop and reclaim");
	mss->rproc.private=mss,mss->mpss_region=(void*)1;
	mss->mpss_reloc=DUMP_DEVICE,mss->mpss_size=sizeof(memory);
	mss->mpss_perm=mss->mba_perm=hlos,mss->dump_ready=true;
	mss->reset_released=true;
	check(mss_dump_read(&mss->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"MSS rejects reads until reset is asserted");
	mss->reset_released=false,mss->mpss_perm=UINT64_C(1)<<QCOM_SCM_VMID_MSS_MSA;
	check(mss_dump_read(&mss->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"MSS rejects memory still owned by the remote VM");
	mss->mpss_perm=hlos,mss->dump_ready=false;
	check(mss_dump_read(&mss->rproc,DUMP_DEVICE,out,sizeof(out))==EACCES,
		"MSS requires a completed shutdown and reclaim proof");
	mss->dump_ready=true;
	check(mss_dump_read(&mss->rproc,DUMP_DEVICE-1,out,sizeof(out))==ERANGE,
		"MSS rejects an underflow before accessing its mapping");
	mss->mpss_region=memory;
	check(!mss_dump_read(&mss->rproc,DUMP_DEVICE,out,sizeof(out))&&
		!memcmp(out,memory,sizeof(out)),"MSS copies only HLOS-owned stopped memory");
out:
	free(pas),free(mss);
}

static void mdt_cases(minidump_fixture*fixture){
	union{Elf32_Ehdr alignment;uint8_t bytes[sizeof(Elf32_Ehdr)+3*sizeof(Elf32_Phdr)];}image={0};
	Elf32_Ehdr*header=(void*)image.bytes;
	Elf32_Phdr*program=(void*)(image.bytes+sizeof(*header));
	firmware firmware_image={.data=image.bytes,.size=sizeof(image.bytes)};
	remoteproc_dump_snapshot*snapshot;
	uint8_t identity[52];
	size_t done;
	memcpy(header->e_ident,ELFMAG,SELFMAG);
	header->e_ident[EI_CLASS]=ELFCLASS32,header->e_ident[EI_DATA]=ELFDATA2LSB;
	header->e_ident[EI_VERSION]=EV_CURRENT,header->e_type=ET_EXEC;
	header->e_version=EV_CURRENT,header->e_machine=EM_ARM,header->e_entry=DUMP_DEVICE;
	header->e_ehsize=sizeof(*header),header->e_phentsize=sizeof(*program);
	header->e_phnum=3,header->e_phoff=sizeof(*header);
	program[0]=(Elf32_Phdr){.p_type=PT_LOAD,.p_paddr=DUMP_DEVICE,.p_memsz=4};
	program[1]=(Elf32_Phdr){.p_type=PT_LOAD,.p_paddr=DUMP_DEVICE+16,.p_memsz=8};
	program[2]=(Elf32_Phdr){.p_type=PT_LOAD,.p_paddr=0xffff0000,.p_memsz=16,.p_flags=QCOM_MDT_TYPE_HASH};
	check(!qcom_register_dump_segments(&fixture->rproc,&firmware_image,DUMP_DEVICE,sizeof(fixture->bytes))&&
		!remoteproc_coredump_capture(&fixture->rproc),"register bounded loadable MDT segments while excluding hash entries");
	snapshot=remoteproc_dump_get(&fixture->rproc);
	check(snapshot&&!remoteproc_dump_read(snapshot,0,identity,sizeof(identity),&done)&&
		done==sizeof(identity)&&le16toh(((Elf32_Ehdr*)identity)->e_phnum)==2,
		"the full dump contains exactly the two data segments from MDT");
	remoteproc_dump_put(snapshot);
	program[1].p_paddr=DUMP_DEVICE+sizeof(fixture->bytes)-1;
	check(qcom_register_dump_segments(&fixture->rproc,&firmware_image,DUMP_DEVICE,sizeof(fixture->bytes))==ERANGE&&
		remoteproc_coredump_capture(&fixture->rproc)==ENOENT,"a bad MDT range leaves no partial segment registration");
	firmware_image.size=sizeof(*header)-1;
	check(qcom_register_dump_segments(&fixture->rproc,&firmware_image,DUMP_DEVICE,sizeof(fixture->bytes))!=0,
		"truncated MDT headers cannot register dump segments");
}

static void reclaim_case(void){
	minidump_fixture*fixture=fixture_create();
	remoteproc_dump_snapshot*snapshot=NULL;
	file*image=NULL;
	size_t done=0;
	int result;
	if(!check(fixture!=NULL,"create the fake SCM reclaim fixture"))return;
	result=file_open(NULL,&image,"/tmp/qcom-minidump-test.bin",FILE_CREATE|FILE_RW);
	if(!result)result=file_truncate(image,0);
	if(!result)result=file_write(image,"TEST",4,&done);
	if(image)file_unref(image);
	if(!check(!result&&done==4&&!remoteproc_register(&fixture->rproc)&&!remoteproc_boot(&fixture->rproc),
		"boot the fake remote VM before reclaim"))goto out;
	remoteproc_report_crash(&fixture->rproc,REMOTEPROC_FATAL_ERROR);
	fixture->deny_reclaim=true,fixture->memory.mapped=(const void*)1;
	check(remoteproc_recover(&fixture->rproc)==EACCES&&!fixture->dump_calls&&
		!remoteproc_dump_get(&fixture->rproc)&&errno==ENOENT,
		"fake SCM reclaim denial never invokes dump or copies inaccessible memory");
	fixture->deny_reclaim=false,fixture->memory.mapped=fixture->bytes;
	check(!remoteproc_recover(&fixture->rproc)&&fixture->dump_calls==1,
		"successful reclaim permits one dump before restarting the remote VM");
	snapshot=remoteproc_dump_get(&fixture->rproc);
	check(snapshot&&remoteproc_dump_size(snapshot)==255&&!fixture->memory.accessible,
		"completed snapshot survives after memory is assigned back to the remote VM");
out:
	remoteproc_dump_put(snapshot);
	fixture_destroy(fixture);
}

static int qcom_minidump_selftest(void){
	minidump_fixture*fixture=fixture_create();
	check(sizeof(qcom_minidump_region)==40&&sizeof(qcom_minidump_subsystem)==32&&
		offsetof(qcom_minidump_toc,subsystems)==16,"minidump ABI has the upstream fixed offsets and sizes");
	if(check(fixture!=NULL,"allocate the minidump metadata fixture")){
		valid_cases(fixture);
		invalid_cases(fixture);
		mdt_cases(fixture);
		fixture_destroy(fixture);
	}
	driver_guard_cases();
	reclaim_case();
	log_info("Qualcomm minidump self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_minidump,"qcom-minidump",
	"Qualcomm minidump metadata, ownership and bounded readers",
	qcom_minidump_selftest,SELFTEST_DEFAULT);
