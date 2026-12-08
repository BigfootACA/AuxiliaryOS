/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<crc.h>
#include<endian.h>
#include<errno.h>
#include<fcntl.h>
#include<gpt.h>
#include<auxinstall/meta.h>
#include<auxinstall/slot-backend.h>
#include<bootctrl.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/reboot.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define BOOT_A UINT64_C(0x10af000000000001)
#define BOOT_A_OK UINT64_C(0x106f000000000001)
#define BOOT_A_AUTO UINT64_C(0x102f000000000001)
#define BOOT_A_AUTO_RETRY UINT64_C(0x1027000000000001)
#define BOOT_A_AUTO_RETRY2 UINT64_C(0x101f000000000001)
#define BOOT_A_STALE UINT64_C(0x404a000000000004)
#define BOOT_B_STALE UINT64_C(0x102f000000000001)

static unsigned failures,checks,write_count,fail_write;
static uint64_t first_offset;
static uint64_t fail_read_offset;

static bool cmdline_has(const char *needle)
{
	static char cmdline[4096];
	int fd = open("/proc/cmdline", O_RDONLY);
	ssize_t count;

	if (fd < 0)
		return false;
	count = read(fd, cmdline, sizeof(cmdline) - 1U);
	close(fd);
	return count > 0 && strstr(cmdline, needle) != NULL;
}

static bool write_activation_evidence(void)
{
	static const char signed_manifest[] = "signed-manifest";
	static const char slot_manifest[] =
		"{\"version\":1,\"install_id\":\"11111111-1111-4111-8111-111111111111\","
		"\"partitions\":["
		"{\"name\":\"boot\",\"image_bytes\":1,\"image_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\","
		"\"partition_bytes\":512,\"partition_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"name\":\"init_boot\",\"image_bytes\":1,\"image_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\","
		"\"partition_bytes\":512,\"partition_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"name\":\"vendor_boot\",\"image_bytes\":1,\"image_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\","
		"\"partition_bytes\":512,\"partition_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"name\":\"dtbo\",\"image_bytes\":1,\"image_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\","
		"\"partition_bytes\":512,\"partition_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"name\":\"vbmeta\",\"image_bytes\":1,\"image_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\","
		"\"partition_bytes\":512,\"partition_sha256\":\""
		"0000000000000000000000000000000000000000000000000000000000000000\"}]}";
	struct aux_slot_activation_record record = {
		.target_slot = 0,
		.state = AUX_SLOT_ACTIVATION_COMPLETE,
		.generation = 1,
	};
	struct aux_install_slot_manifest manifest;
	uint8_t manifest_digest[AUX_INSTALL_SHA256_SIZE];
	int meta, journal;
	bool ok;

	if (mkdir("/auxos_meta", 0755) < 0 && errno != EEXIST)
		return false;
	if (mkdir(AUX_INSTALL_META_PATH, 0700) < 0 && errno != EEXIST)
		return false;
	aux_slot_activation_seal(&record);
	meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY);
	if (meta < 0)
		return false;
	if (aux_install_slot_manifest_digest(slot_manifest, strlen(slot_manifest),
			&manifest, manifest_digest) ||
		aux_install_manifest_digest(signed_manifest, strlen(signed_manifest),
			manifest_digest) ||
		aux_install_meta_write(meta, AUX_INSTALL_META_MANIFEST_NAME,
			slot_manifest, strlen(slot_manifest)) ||
		aux_install_meta_write(meta, AUX_INSTALL_META_SIGNED_MANIFEST_NAME,
			signed_manifest, strlen(signed_manifest))) {
		close(meta);
		return false;
	}
	memcpy(record.install_id, manifest.install_id, sizeof(record.install_id));
	memcpy(record.manifest_sha256, manifest_digest,
		sizeof(record.manifest_sha256));
	aux_slot_activation_seal(&record);
	journal = openat(meta, "slot-transaction.journal",
		O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (journal < 0) {
		close(meta);
		return false;
	}
	ok = pwrite(journal, &record, sizeof(record),
		AUX_SLOT_ACTIVATION_RECORD_OFFSET) == (ssize_t)sizeof(record) &&
		!fsync(journal);
	close(journal);
	close(meta);
	return ok;
}

ssize_t __real_pread(int fd,void*buf,size_t size,off_t offset);
ssize_t __wrap_pread(int fd,void*buf,size_t size,off_t offset){
	ssize_t n=__real_pread(fd,buf,size,offset);
	if(n>0&&write_count==2&&fail_read_offset&&(uint64_t)offset==fail_read_offset){
		*(uint8_t*)buf^=1;
		fail_read_offset=0;
	}
	return n;
}

ssize_t __real_pwrite(int fd,const void*buf,size_t size,off_t offset);
ssize_t __wrap_pwrite(int fd,const void*buf,size_t size,off_t offset){
	if(!write_count)first_offset=offset;
	if(++write_count==fail_write&&size>1){
		if(__real_pwrite(fd,buf,size/2,offset)!=(ssize_t)(size/2))return -1;
		errno=EIO;
		return -1;
	}
	return __real_pwrite(fd,buf,size,offset);
}

static void check(bool pass,const char*what){
	checks++;
	if(!pass)failures++;
	printf("%s: %s\n",pass?"PASS":"FAIL",what);
	fflush(stdout);
}

static int read_named_boot_entry(const char *path, const char *name,
		gpt_entry *entry)
{
	gpt*t=NULL;
	int fd=open(path,O_RDONLY);
	int r=0;
	if(fd>=0&&gpt_load(fd,0,&t)==0)
		for(size_t i=0;i<gpt_count(t);i++){
			if(gpt_get(t,i,entry)==0&&
			   !strcmp(entry->name, name)){r=1;break;}
		}
	gpt_free(t);
	if(fd>=0)close(fd);
	return r;
}

static int read_boot_entry(const char *path, gpt_entry *entry)
{
	return read_named_boot_entry(path, "boot_a", entry) ||
		read_named_boot_entry(path, "boot_b", entry);
}

static bool status(const char*path,uint64_t attributes){
	gpt_entry entry;
	return read_boot_entry(path,&entry)&&entry.attributes==attributes;
}

static bool named_status(const char *path, const char *name,
	uint64_t attributes)
{
	gpt_entry entry;

	return read_named_boot_entry(path, name, &entry) &&
		entry.attributes == attributes;
}

static int command(bool as_user,const char*arg1,const char*arg2){
	pid_t child=fork();
	if(child<0)return -1;
	if(!child){
		if(as_user&&setuid(1000)<0)_exit(126);
		char*args[]={"bootctrl",(char*)arg1,(char*)arg2,NULL};
		execv("/bin/bootctrl",args);
		_exit(127);
	}
	int s;
	return waitpid(child,&s,0)==child&&WIFEXITED(s)?WEXITSTATUS(s):-1;
}

static int command3(bool as_user, const char *arg1, const char *arg2,
	const char *arg3)
{
	pid_t child = fork();
	int s;

	if (child < 0)
		return -1;
	if (!child) {
		char *const args[] = {"bootctrl", (char *)arg1, (char *)arg2,
			(char *)arg3, NULL};

		if (as_user && setuid(1000) < 0)
			_exit(126);
		execv("/bin/bootctrl", args);
		_exit(127);
	}
	return waitpid(child, &s, 0) == child && WIFEXITED(s) ?
		WEXITSTATUS(s) : -1;
}

static void set32(uint8_t*p,uint32_t v){
	v=htole32(v);
	memcpy(p,&v,sizeof(v));
}

static bool rejected(int fd){
	gpt*t=NULL;
	bool result=gpt_load(fd,0,&t)<0&&errno==EILSEQ;
	gpt_free(t);
	return result;
}

static void invalid_copies(int fd,gpt_region header,gpt_region entries){
	static uint8_t h[512],broken[512],e[16384];
	if(pread(fd,h,sizeof(h),header.offset)!=sizeof(h)||
		entries.size!=sizeof(e)||pread(fd,e,sizeof(e),entries.offset)!=sizeof(e)){
		check(false,"read fixture metadata");
		return;
	}
	memcpy(broken,h,sizeof(h));
	broken[16]^=1;
	check(pwrite(fd,broken,sizeof(broken),header.offset)==sizeof(broken)&&rejected(fd),
		"bad backup header CRC is rejected");
	check(pwrite(fd,h,sizeof(h),header.offset)==sizeof(h),"restore fixture header");
	e[48]^=1;
	check(pwrite(fd,e,sizeof(e),entries.offset)==sizeof(e)&&rejected(fd),
		"bad backup table CRC is rejected");
	memcpy(broken,h,sizeof(h));
	set32(broken+88,crc32(e,sizeof(e)));
	set32(broken+16,0);
	set32(broken+16,crc32(broken,92));
	check(pwrite(fd,broken,sizeof(broken),header.offset)==sizeof(broken)&&rejected(fd),
		"independently valid but different copies are rejected");
	e[48]^=1;
	check(pwrite(fd,e,sizeof(e),entries.offset)==sizeof(e)&&
		pwrite(fd,h,sizeof(h),header.offset)==sizeof(h),"restore fixture metadata");
}

static void recover_single_copy(int fd,gpt_region header)
{
	uint8_t *original=malloc(header.size),*broken=malloc(header.size);
	gpt *table=NULL;
	bool saved=original&&broken&&pread(fd,original,header.size,header.offset)==
		(ssize_t)header.size;
	check(saved,"snapshot one GPT header for recovery");
	if(!saved)goto out;
	memcpy(broken,original,header.size);
	broken[16]^=1;
	check(pwrite(fd,broken,header.size,header.offset)==(ssize_t)header.size&&
		!gpt_load_recover(fd,0,&table),"repair a torn GPT copy from its peer");
	gpt_free(table);
	table=NULL;
	check(!gpt_load(fd,0,&table),"recovered GPT has two valid copies");
	gpt_free(table);
	check(pwrite(fd,original,header.size,header.offset)==(ssize_t)header.size,
		"restore recovered GPT fixture");
out:
	free(original);
	free(broken);
}

static void rollback(const char*disk){
	int fd=open(disk,O_RDWR);
	gpt*t=NULL;
	gpt_region regions[4];
	if(fd<0||gpt_load(fd,0,&t)<0){
		check(false,"open GPT rollback fixture");
		if(fd>=0)close(fd);
		return;
	}
	for(unsigned i=0;i<2;i++)gpt_regions(t,i,&regions[2*i],&regions[2*i+1]);
	uint8_t *before[4]={0},*buf=malloc(regions[1].size);
	bool saved=buf!=NULL;
	for(unsigned i=0;i<4;i++){
		before[i]=malloc(regions[i].size);
		if(!before[i]||pread(fd,before[i],regions[i].size,regions[i].offset)!=(ssize_t)regions[i].size)saved=false;
	}
	check(saved,"snapshot GPT sectors");
	if(!saved)goto out;
	invalid_copies(fd,regions[2],regions[3]);
	recover_single_copy(fd,regions[2]);
	check(gpt_set_attributes(t,0,BOOT_A_OK)==0,"stage a boot attribute edit");
	for(unsigned i=1;i<=4;i++){
		fail_write=i,write_count=0,first_offset=0;
		check(gpt_commit(t)<0&&errno==EIO,"partial write signals the original error");
		check(first_offset==regions[3].offset,"backup entry array is written first");
		bool same=true;
		for(unsigned j=0;j<4;j++){
			gpt_region r=regions[j];
			if(pread(fd,buf,r.size,r.offset)!=(ssize_t)r.size||memcmp(buf,before[j],r.size))same=false;
		}
		check(same,"both GPT copies are restored byte for byte");
		if(!same)for(unsigned j=0;j<4;j++){
			gpt_region r=regions[j];
			(void)pwrite(fd,before[j],r.size,r.offset);
		}
	}
	fail_write=0;
	fail_read_offset=regions[2].offset;
	write_count=0;
	check(gpt_commit(t)<0&&errno==ESTALE&&write_count==4,
		"failed backup verification rolls back before writing primary");
	fail_read_offset=0;
	bool restored=true;
	for(unsigned j=0;j<4;j++){
		gpt_region r=regions[j];
		if(pread(fd,buf,r.size,r.offset)!=(ssize_t)r.size||memcmp(buf,before[j],r.size))restored=false;
	}
	check(restored,"backup verification failure restores the original bytes");
	if(!restored)for(unsigned j=0;j<4;j++)
		(void)pwrite(fd,before[j],regions[j].size,regions[j].offset);
out:
	free(buf);
	for(unsigned i=0;i<4;i++)free(before[i]);
	gpt_free(t);
	close(fd);
}

int main(int argc,char**argv){
	bool automatic=(argc>1&&!strcmp(argv[1],"auto")) ||
		cmdline_has("bootctrl_selftest=auto");
	check(bootctrl_get_current_slot("androidboot.slot_suffix=_a") == 0 &&
		bootctrl_get_current_slot("androidboot.slot=a") == 0 &&
		bootctrl_get_current_slot("androidboot.slot=a androidboot.slot_suffix=_b") < 0,
		"public slot parser accepts matching suffixes and rejects conflicts");
	const char *boot_a=NULL,*boot_b=NULL;
	bool stale_slot = false;
	char paths[8][16];
	for(unsigned i=0;i<ARRAY_SIZE(paths);i++){
		snprintf(paths[i],sizeof(paths[i]),"/dev/vd%c",'a'+i);
		gpt_entry entry;
		if (read_named_boot_entry(paths[i], "boot_a", &entry)) {
			boot_a = paths[i];
			stale_slot = entry.attributes == BOOT_A_STALE;
		}
		if (read_named_boot_entry(paths[i], "boot_b", &entry))
			boot_b = paths[i];
	}
	if(!boot_a)check(false,"discover the current fixture disk");
	else if(automatic){
		bool same_disk = boot_b && !strcmp(boot_a, boot_b);

		check(command3(false, "boot-completed", NULL, NULL) == 1 &&
				status(boot_a, stale_slot ? BOOT_A_STALE :
					same_disk ? BOOT_A_AUTO : BOOT_A_AUTO),
				stale_slot ? "stale cmdline rejects completion without rollback" :
				same_disk ? "production boot-completed preserves a healthy slot without metadata" :
				"production boot-completed rejects missing metadata");
		if (same_disk && !stale_slot) {
			check(write_activation_evidence(),
				"prepare activation evidence for completion rollback");
			check(command3(false, "boot-completed", NULL, NULL) == 1 &&
				status(boot_a, BOOT_A_AUTO_RETRY),
				"activation evidence permits completion rollback");
		}
		else if (stale_slot)
			check(named_status(boot_b, "boot_b", BOOT_B_STALE),
				"stale cmdline leaves the GPT-active slot unchanged");
	}
	else{
		(void)mkdir("/run",0755);
		rollback(boot_a);
		check(status(boot_a,BOOT_A),"fixture starts with an unsuccessful slot");
		check(command(true,"mark-successful",NULL)==1&&status(boot_a,BOOT_A),
			"unprivileged command leaves GPT alone");
		check(command(false,"--dry-run","mark-successful")==0&&status(boot_a,BOOT_A),
			"dry run leaves GPT alone");
		check(command3(false, "--execute", "mark-successful", NULL) == 0 &&
			status(boot_a, BOOT_A_OK),
			"mark-successful preserves retry and priority and clears unbootable");
		check(command3(false, "--execute", "mark-successful", NULL) == 0 &&
			status(boot_a, BOOT_A_OK),
			"repeated mark-successful is idempotent");
		check(command3(false, "--execute", "activate-verified", "b") == 1,
			"production activate-verified rejects missing signed metadata");
		check(command3(false, "--execute", "stage-verified", "b") == 1 &&
			status(boot_b, UINT64_C(0x404a000000000004)),
			"production staging rejects a cross-disk slot pair");
		check(command3(false, "--execute", "set-active", "b") == 1 &&
				status(boot_b, UINT64_C(0x404a000000000004)),
				"set-active rejects a cross-disk slot pair");
		check(command3(false, "--execute", "boot-failed", NULL) == 1 &&
				status(boot_a, BOOT_A_OK) &&
				status(boot_b, UINT64_C(0x404a000000000004)),
				"boot-failed rejects a cross-disk slot pair");
	}
	printf("bootctrl selftest: %u passed, %u failed\n",checks-failures,failures);
	fflush(stdout);
	if(automatic)reboot(RB_POWER_OFF);
	return failures?1:0;
}
