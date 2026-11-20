/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<install-partition.h>
#include<install-stream.h>
#include<writer.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_FILE "/tmp/libinstall-selftest.bin"

static unsigned passed,failed;

static void check(bool condition,const char*message){
	printf("libinstall selftest: %s: %s\n",condition?"ok":"FAIL",message);
	if(condition)passed++;
	else failed++;
}

static bool digest_from_text(const char*text,uint8_t digest[32]){
	for(size_t i=0;i<32;i++){
		int high,low;
		char a=text[i*2],b=text[i*2+1];
		if(a>='0'&&a<='9')high=a-'0';
		else if(a>='a'&&a<='f')high=a-'a'+10;
		else return false;
		if(b>='0'&&b<='9')low=b-'0';
		else if(b>='a'&&b<='f')low=b-'a'+10;
		else return false;
		digest[i]=(uint8_t)((high<<4)|low);
	}
	return true;
}

static int measure_chunks(install_stream_kind kind,
	const char*const*chunks,const size_t*lengths,size_t count,
	install_stream_measurement*measurement
){
	install_stream_hasher*hasher=install_stream_hasher_begin(kind);
	if(!hasher)return -errno;
	for(size_t i=0;i<count;i++){
		int result=install_stream_hasher_update(hasher,chunks[i],lengths[i]);
		if(result){install_stream_hasher_abort(hasher);return result;}
	}
	return install_stream_hasher_finish(hasher,measurement);
}


#ifdef INSTALL_WRITER_TEST_UNALLOCATED
#define GPT_TEST_BLOCK 4096U
#define GPT_TEST_SECTORS 4096U
#define GPT_TEST_ENTRIES 32U
#define GPT_TEST_ENTRY_SIZE 128U

static uint32_t gpt_crc32(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t crc=0xffffffffU;
	for(size_t i=0;i<length;i++){
		crc^=bytes[i];
		for(unsigned bit=0;bit<8;bit++)
			crc=(crc>>1)^(0xedb88320U&(uint32_t)-(int32_t)(crc&1U));
	}
	return ~crc;
}

static void gpt_put32(uint8_t*p,uint32_t v){
	p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);
}

static void gpt_put64(uint8_t*p,uint64_t v){
	gpt_put32(p,(uint32_t)v);gpt_put32(p+4,(uint32_t)(v>>32));
}

static int gpt_test_build(int fd,uint32_t protective_size,uint64_t primary_lba,
	uint64_t backup_lba,bool same_guid){
	uint8_t *entries=malloc(GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE);
	uint8_t header[92]={0},backup[92]={0};
	uint8_t mbr[512]={0};
	uint32_t entries_crc;
	int r=-1;
	if(!entries)return -1;
	memset(entries,0,GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE);
	mbr[510]=0x55;mbr[511]=0xaa;
	mbr[450]=0xee;
	gpt_put32(mbr+454,1);
	gpt_put32(mbr+458,protective_size);
	memcpy(entries,"\x11\x22\x33\x44\x55\x66\x77\x88\x99\xaa\xbb\xcc\xdd\xee\xff\x00",16);
	memcpy(entries+16,"\x21\x22\x23\x24\x25\x26\x27\x28\x29\x2a\x2b\x2c\x2d\x2e\x2f\x30",16);
	gpt_put64(entries+32,6);gpt_put64(entries+40,100);
	memcpy(entries+GPT_TEST_ENTRY_SIZE,"\x31\x32\x33\x34\x35\x36\x37\x38"
		"\x39\x3a\x3b\x3c\x3d\x3e\x3f\x40",16);
	memcpy(entries+GPT_TEST_ENTRY_SIZE+16,"\x41\x42\x43\x44\x45\x46\x47\x48"
		"\x49\x4a\x4b\x4c\x4d\x4e\x4f\x50",16);
	gpt_put64(entries+GPT_TEST_ENTRY_SIZE+32,200);
	gpt_put64(entries+GPT_TEST_ENTRY_SIZE+40,300);
	/* Type-zero unused entry with stale unique GUID and range. */
	memcpy(entries+2*GPT_TEST_ENTRY_SIZE+16,"\x91\x92\x93\x94\x95\x96\x97\x98"
		"\x99\x9a\x9b\x9c\x9d\x9e\x9f\xa0",16);
	gpt_put64(entries+2*GPT_TEST_ENTRY_SIZE+32,1024);
	gpt_put64(entries+2*GPT_TEST_ENTRY_SIZE+40,1280);
	entries_crc=gpt_crc32(entries,GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE);
#define GPT_HEADER(_buf,_current,_backup_lba,_entries_lba) do{ \
	memcpy((_buf),"EFI PART",8);gpt_put32((_buf)+8,0x00010000U); \
	gpt_put32((_buf)+12,92);gpt_put64((_buf)+24,(_current)); \
	gpt_put64((_buf)+32,(_backup_lba));gpt_put64((_buf)+40,6); \
	gpt_put64((_buf)+48,GPT_TEST_SECTORS-3U); \
	for(unsigned g=0;g<16;g++)(_buf)[56+g]=(uint8_t)(0xa0+g); \
	gpt_put64((_buf)+72,(_entries_lba));gpt_put32((_buf)+80,GPT_TEST_ENTRIES); \
	gpt_put32((_buf)+84,GPT_TEST_ENTRY_SIZE);gpt_put32((_buf)+88,entries_crc); \
	gpt_put32((_buf)+16,gpt_crc32((_buf),92)); \
}while(0)
	GPT_HEADER(header,1,GPT_TEST_SECTORS-1,primary_lba);
	GPT_HEADER(backup,GPT_TEST_SECTORS-1,1,backup_lba);
	if(!same_guid){
		backup[56]^=1;
		gpt_put32(backup+16,0);
		gpt_put32(backup+16,gpt_crc32(backup,sizeof(backup)));
	}
#undef GPT_HEADER
	if(ftruncate(fd,GPT_TEST_BLOCK*GPT_TEST_SECTORS)<0)goto out;
	if(pwrite(fd,mbr,sizeof(mbr),0)!=(ssize_t)sizeof(mbr))goto out;
	if(pwrite(fd,header,sizeof(header),GPT_TEST_BLOCK)!=(ssize_t)sizeof(header))goto out;
	if(pwrite(fd,entries,GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE,
		primary_lba*GPT_TEST_BLOCK)!=(ssize_t)(GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE))goto out;
	if(pwrite(fd,entries,GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE,
		backup_lba*GPT_TEST_BLOCK)!=
		(ssize_t)(GPT_TEST_ENTRIES*GPT_TEST_ENTRY_SIZE))goto out;
	if(pwrite(fd,backup,sizeof(backup),
		(GPT_TEST_SECTORS-1)*GPT_TEST_BLOCK)!=(ssize_t)sizeof(backup))goto out;
	r=0;
out:
	free(entries);
	return r;
}

static void test_gpt_validation(void){
	static const char path[]="/tmp/libinstall-gpt.img";
	char message[128];
	uint8_t scratch;
	int fd,r;
	unlink(path);
	fd=open(path,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	check(fd>=0&&!gpt_test_build(fd,GPT_TEST_SECTORS-1,2,GPT_TEST_SECTORS-2,true),"build a synthetic GPT image");
	if(fd<0)return;
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		1024*GPT_TEST_BLOCK,256*GPT_TEST_BLOCK,message,sizeof(message))==0,
		"accept a range inside a GPT free range");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		1024*GPT_TEST_BLOCK,256*GPT_TEST_BLOCK,message,sizeof(message))==0,
		"a type-zero unused entry with stale fields is ignored");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		50*GPT_TEST_BLOCK,100*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject a range overlapping a GPT entry");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		0,8*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject a range overlapping the primary GPT");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		(GPT_TEST_SECTORS-4)*GPT_TEST_BLOCK,4*GPT_TEST_BLOCK,
		message,sizeof(message))<0,
		"reject a range overlapping the backup GPT");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		1024*GPT_TEST_BLOCK+1,256*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject an unaligned unallocated range");
	check(install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		4000*GPT_TEST_BLOCK,256*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject a range outside the GPT usable area");
	r=pread(fd,&scratch,1,GPT_TEST_BLOCK+20);
	scratch^=0x5a;
	check(r==1&&pwrite(fd,&scratch,1,GPT_TEST_BLOCK+20)==1&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		1024*GPT_TEST_BLOCK,256*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject a bad primary GPT header CRC");
	scratch^=0x5a;
	pwrite(fd,&scratch,1,GPT_TEST_BLOCK+20);
	r=pread(fd,&scratch,1,2*GPT_TEST_BLOCK+20);
	scratch^=0x5a;
	check(r==1&&pwrite(fd,&scratch,1,2*GPT_TEST_BLOCK+20)==1&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,
		1024*GPT_TEST_BLOCK,256*GPT_TEST_BLOCK,message,sizeof(message))<0,
		"reject a bad GPT entries CRC");
	scratch^=0x5a;
	pwrite(fd,&scratch,1,2*GPT_TEST_BLOCK+20);
	const uint64_t last_table=GPT_TEST_SECTORS-2;
	check(!gpt_test_build(fd,16,2,last_table,true)&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))<0,"reject incomplete protective MBR coverage");
	scratch=0x83;
	check(pwrite(fd,&scratch,1,450)==1&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))<0,"require a protective MBR partition");
	check(!gpt_test_build(fd,GPT_TEST_SECTORS-1,1024,last_table,true)&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))<0,"reject a primary entry array in usable space");
	check(!gpt_test_build(fd,GPT_TEST_SECTORS-1,2,1024,true)&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))<0,"reject a backup entry array in usable space");
	check(!gpt_test_build(fd,GPT_TEST_SECTORS-1,2,last_table,false)&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))<0,"require matching primary and backup disk GUIDs");
	check(!gpt_test_build(fd,UINT32_MAX,2,last_table,true)&&
		install_writer_test_validate_gpt(fd,GPT_TEST_BLOCK,1024*GPT_TEST_BLOCK,
			GPT_TEST_BLOCK,message,sizeof(message))==0,
		"accept the UEFI full-disk protective MBR size");
	close(fd);
	unlink(path);
}
#endif

static void test_digest_stream(void){
	static const char*const abc[]={"a","b","c"};
	static const size_t abc_lengths[]={1,1,1};
	static const char*const half[]={"abc",""};
	static const size_t half_lengths[]={3,0};
	install_stream_measurement abc_measurement,empty_measurement;
	install_stream_measurement target_measurement;
	install_stream_expectation expected={0};
	uint8_t abc_digest[32],empty_digest[32],output_digest[32];
	install_stream_hasher*hasher;
	int fd=-1;
	bool ok;

	ok=digest_from_text(
		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
		abc_digest)&&digest_from_text(
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
		empty_digest)&&digest_from_text(
		"9b56ca8566a48b98a8c29a7fd307038ed555123439a937eb85d9c45166881e6e",
		output_digest);
	check(ok,"known SHA-256 vectors are encoded correctly");
	check(!measure_chunks(INSTALL_STREAM_ENCODED_SOURCE,abc,abc_lengths,3,
		&abc_measurement),"streamed encoded-source digest completes");
	check(abc_measurement.kind==INSTALL_STREAM_ENCODED_SOURCE&&
		abc_measurement.length==3&&!memcmp(abc_measurement.sha256,
		abc_digest,sizeof(abc_digest)),
		"chunking does not change length or encoded-source digest");
	check(!measure_chunks(INSTALL_STREAM_DECODED_OUTPUT,half,half_lengths,2,
		&empty_measurement),"decoded output accepts zero-length updates");
	check(empty_measurement.kind==INSTALL_STREAM_DECODED_OUTPUT&&
		empty_measurement.length==3&&!memcmp(empty_measurement.sha256,
		abc_digest,sizeof(abc_digest)),
		"decoded output has its own role and digest");
	expected.have_length=true,expected.length=3;
	expected.have_sha256=true;
	memcpy(expected.sha256,abc_digest,sizeof(abc_digest));
	check(!install_stream_verify(INSTALL_STREAM_ENCODED_SOURCE,
		&abc_measurement,&expected),"matching length and digest verify");
	expected.have_length=false;
	check(!install_stream_verify(INSTALL_STREAM_ENCODED_SOURCE,
		&abc_measurement,&expected),"digest-only verification is allowed");
	check(install_stream_verify(INSTALL_STREAM_DECODED_OUTPUT,
		&abc_measurement,&expected)==-EINVAL&&errno==EINVAL,
		"a stream role cannot be verified under another role");
	expected.have_length=true,expected.length=4;
	check(install_stream_verify(INSTALL_STREAM_ENCODED_SOURCE,
		&abc_measurement,&expected)==-EIO&&errno==EIO,
		"a length mismatch reports EIO");
	expected.length=3;
	ok=true;
	for(size_t i=0;i<sizeof(expected.sha256);i++){
		expected.sha256[i]^=1;
		errno=0;
		if(install_stream_verify(INSTALL_STREAM_ENCODED_SOURCE,
			&abc_measurement,&expected)!=-EIO||errno!=EIO)ok=false;
		expected.sha256[i]^=1;
	}
	check(ok,"a mismatch at any of the 32 SHA-256 bytes reports EIO");
	expected.have_length=false,expected.have_sha256=false;
	check(install_stream_verify(INSTALL_STREAM_ENCODED_SOURCE,
		&abc_measurement,&expected)==-EINVAL,
		"an empty expectation is rejected");
	errno=0;
	check(!install_stream_hasher_begin(INSTALL_STREAM_KIND_COUNT)&&
		errno==EINVAL,"an unknown stream role is rejected");
	errno=0;
	hasher=install_stream_hasher_begin(INSTALL_STREAM_TARGET_RANGE);
	check(hasher&&install_stream_hasher_update(hasher,NULL,1)==-EINVAL&&
		errno==EINVAL,"a nonempty update without data reports EINVAL");
	if(hasher)install_stream_hasher_abort(hasher);
	check(!strcmp(install_stream_kind_name(INSTALL_STREAM_ENCODED_SOURCE),
		"encoded-source")&&!strcmp(install_stream_kind_name(
		INSTALL_STREAM_DECODED_OUTPUT),"decoded-output")&&
		!strcmp(install_stream_kind_name(INSTALL_STREAM_TARGET_RANGE),
		"target-range"),"stream roles have stable diagnostic names");

	fd=open(TEST_FILE,O_RDWR|O_CREAT|O_TRUNC,0600);
	if(fd<0)check(false,"create the range digest fixture");
	else{
		int range_result;
		check(write(fd,"0123456789",10)==10,
			"write the range digest fixture");
		range_result=install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,fd,
			2,5,&target_measurement);
		check(!range_result,"measured target range completes");
		if(range_result||target_measurement.length!=5||
			memcmp(target_measurement.sha256,output_digest,
			sizeof(output_digest))){
			printf("libinstall target debug: rc=%d length=%llu digest=",
				range_result,(unsigned long long)target_measurement.length);
			for(size_t i=0;i<sizeof(target_measurement.sha256);i++)
				printf("%02x",target_measurement.sha256[i]);
			printf(" expected=");
			for(size_t i=0;i<sizeof(output_digest);i++)
				printf("%02x",output_digest[i]);
			printf("\n");
		}
		check(target_measurement.kind==INSTALL_STREAM_TARGET_RANGE&&
			target_measurement.length==5&&!memcmp(target_measurement.sha256,
			output_digest,sizeof(output_digest)),
			"target range hashes exactly the requested bytes");
		check(!install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,fd,
			2,0,&target_measurement)&&target_measurement.length==0,
			"a zero-length target range measures cleanly");
		check(install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,fd,
			UINT64_MAX,2,&target_measurement)==-EOVERFLOW,
			"target offset overflow is rejected before I/O");
		close(fd),unlink(TEST_FILE);
	}
}

static void test_partition_policy(void){
	uint8_t boot_type[16],safe_type[16],firmware_type[16],wrapped_type[16];
	uint8_t unique[32],unique_identity[16],bad_guid[16];
	uint8_t zero_guid[16]={0};
	uint8_t unknown[16]={0};
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE];
	char long_name[513];
	char nongpt_label[]={'p','e','r','s','i','s','t','_','a'};
	install_partition_identity identity={0};
	install_partition_guid_set deny={0};
	const char *const allow[]={"boot_a","esp"};
	install_partition_authorization auth={.verified=true,
		.allow_labels=allow,.allow_label_count=2,.active_slot=0};
	int result;

	check(install_protected_partition_name_matches("persist_b",9)&&
		install_protected_partition_name_matches("rpmb_a",6)&&
		install_protected_partition_name_matches("FSG_B",5)&&
		!install_protected_partition_name_matches("userdata",8),
		"shared policy header is usable by user space");

	memset(long_name,'x',sizeof(long_name)-1);
	long_name[sizeof(long_name)-1]=0;
	check(!install_partition_guid_parse(
		"20117f86-e985-4357-b9ee-374bc1d8487d",boot_type)&&
		!install_partition_guid_parse(
		"0fc63daf-8483-4772-8e79-3d69d8477de4",safe_type)&&
		!install_partition_guid_parse(
		"a11d2a7c-d82a-4c2f-8a01-1805240e6626",firmware_type)&&
		!install_partition_guid_parse(
		"{20117f86-e985-4357-b9ee-374bc1d8487d}",wrapped_type),
		"canonical, lowercase, and braced GUID text parse");
	check(!memcmp(boot_type,wrapped_type,16)&&
		!install_partition_guid_format(boot_type,text)&&
		!strcmp(text,"20117f86-e985-4357-b9ee-374bc1d8487d"),
		"GUID parse and format round trip in GPT byte order");
	check(install_partition_guid_parse("not-a-guid",bad_guid)==-EINVAL&&
		install_partition_guid_parse(
		"20117f86e985-4357-b9ee-374bc1d8487d",bad_guid)==-EINVAL,
		"malformed GUID text is rejected");
	check(install_partition_name_protected("persist")&&
		install_partition_name_protected("PERSIST_A")&&
		install_partition_name_protected("persist_b")&&
		install_partition_name_protected(" modem ")&&
		install_partition_name_protected_n(nongpt_label,
		sizeof(nongpt_label)),"plain, _a, _b, case, and bounded names deny");
	check(!install_partition_name_protected("userdata")&&
		!install_partition_name_protected("test_partition_a")&&
		!install_partition_name_protected("modem-a")&&
		!install_partition_name_protected("persist_")&&
		!install_partition_name_protected("_a")&&
		!install_partition_name_protected(long_name),
		"safe, noncanonical, short, and long names are not overmatched");
	check(!install_partition_type_protected(boot_type)&&
		!install_partition_type_protected(safe_type)&&
		!install_partition_type_protected(unknown),
		"boot types are install targets, not always-denied firmware");
	check(install_partition_classify("persist",7,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_partition_classify("rpmb",4,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_partition_classify("fsg_a",5,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_partition_classify("boot_a",6,boot_type)==
		INSTALL_PARTITION_INSTALL_TARGET&&
		install_partition_classify("userdata",8,safe_type)==
		INSTALL_PARTITION_NORMAL,
		"policy exposes always-deny, install-target and normal classes");
	check(install_partition_classify("boot_a",6,firmware_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_partition_classify("userdata",8,boot_type)==
		INSTALL_PARTITION_INSTALL_TARGET,
		"always-deny GUIDs outrank install-target names and the reverse");

	identity.label="userdata";
	identity.label_length=strlen(identity.label);
	identity.has_parent=true;
	identity.type_guid=safe_type;
	check(!install_partition_check(&identity,NULL),"an ordinary partition passes");
	identity.has_parent=false;
	check(install_partition_check(&identity,NULL)==-EPERM&&errno==EPERM,
		"a whole disk or unparented node is refused as not-a-partition");
	identity.has_parent=true,identity.label="modem_b";
	identity.label_length=strlen(identity.label);
	check(install_partition_check(&identity,NULL)==-EPERM,
		"a protected slot partition is refused");
	identity.label="rpmb_a",identity.label_length=6;
	check(install_partition_check(&identity,NULL)==-EPERM,
		"an rpmb protected label is refused");
	identity.label="FSG_B",identity.label_length=5;
	check(install_partition_check(&identity,NULL)==-EPERM,
		"an fsg protected label is refused");
	identity.label="test_data",identity.label_length=strlen(identity.label);
	identity.type_guid=boot_type;
	check(install_partition_check(&identity,NULL)==-EPERM,
		"an install-target GPT type requires authorization");
	identity.label="boot_a",identity.label_length=6,identity.type_guid=boot_type;
	check(install_partition_check(&identity,NULL)==-EPERM,
		"an install target without authorization is refused");
	auth.active_slot=0;
	check(install_partition_check_authorized(&identity,NULL,&auth)==-EPERM,
		"the active slot is always refused");
	auth.active_slot=1;
	check(install_partition_check_authorized(&identity,NULL,&auth)==0,
		"a verified non-active allowlisted slot is permitted");
	auth.active_slot=0,identity.label="boot_b",identity.label_length=6;
	check(install_partition_check_authorized(&identity,NULL,&auth)==-EPERM,
		"the allowlist is exact and does not authorize another slot");
	auth.active_slot=1,identity.label="persist",identity.label_length=7;
	check(install_partition_check_authorized(&identity,NULL,&auth)==-EPERM,
		"authorization never permits an always-deny partition");
	identity.label="test_data",identity.label_length=9;
	identity.type_guid=safe_type;
	identity.type_guid=NULL;
	check(install_partition_check(&identity,NULL)==-EINVAL,
		"missing GPT type information is rejected, not trusted");
	memset(unique_identity,0x33,sizeof(unique_identity));
	identity.type_guid=safe_type,identity.unique_guid=unique_identity;
	memcpy(unique,unique_identity,sizeof(unique_identity));
	memcpy(unique+16,boot_type,16);
	deny.guids=unique,deny.count=2;
	result=install_partition_check(&identity,&deny);
	check(result==-EPERM&&errno==EPERM,
		"a caller-supplied unique-GUID deny always wins");
	memset(unique,0x5a,sizeof(unique));
	check(!install_partition_check(&identity,&deny),
		"an unmatched unique GUID does not block the partition");
	identity.unique_guid=zero_guid;
	check(install_partition_check(&identity,NULL)==-EPERM,
		"a zero unique GUID is an unused entry and cannot pass");
	identity.unique_guid=unique_identity;
	deny.guids=zero_guid,deny.count=1;
	check(install_partition_check(&identity,&deny)==-EINVAL,
		"a zero GUID in the deny set is a malformed policy input");
	deny.guids=NULL,deny.count=1;
	check(install_partition_check(&identity,&deny)==-EINVAL,
		"a malformed unique-GUID deny set is rejected");
}

int main(void){
	test_digest_stream();
	test_partition_policy();
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	test_gpt_validation();
#endif
	printf("libinstall selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
