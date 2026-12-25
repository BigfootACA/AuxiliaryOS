/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/net/socket.h>
#include <kernel/security/security.h>
#include <kernel/task/perm.h>
#include <kernel/task/exec.h>
#include <kernel/task/task-api.h>
#include <kernel/task/sync.h>
#include <kernel/tests/selftest.h>
#include "mac-private.h"
#include "../../ipc/ipcbus/ipcbus-private.h"

static bool requested;
REGISTER_CMDLINE(mac_test) {
	.key="mac_test=",.type=cmd_cb_bool,
	.target.boolean=&requested,.val_len=sizeof(requested),
};

static bool expect(bool valid,const char *name)
{
	log_info("MAC test: %s %s",name,valid?"PASS":"FAIL");
	return valid;
}

static int verifier_boolean(const char *name,bool value)
{
	struct task *task=task_current();
	struct mac_cred *cred=mac_task_cred(task);
	uint32_t sid,saved=cred->sid;
	int error=mac_context_to_sid("system_u:system_r:confd_t:s0",&sid);
	if(error)return error;
	uint8_t role=task->aux_role;
	char unit[sizeof(task->aux_role_unit)];memcpy(unit,task->aux_role_unit,sizeof(unit));
	cred->sid=sid;task->aux_role=AUX_ROLE_SERVICE;
	strlcpy(task->aux_role_unit,"confd",sizeof(task->aux_role_unit));
	error=mac_change_boolean(name,value);
	cred->sid=saved;task->aux_role=role;memcpy(task->aux_role_unit,unit,sizeof(unit));
	return error;
}

static void put32(unsigned char *p,uint32_t value)
{
	for(unsigned i=0;i<4;i++)p[i]=value>>(i*8);
}
static void put64(unsigned char *p,uint64_t value)
{
	for(unsigned i=0;i<8;i++)p[i]=value>>(i*8);
}

struct reader_state { completion ready; bool stop; unsigned checks,failures; };
static int policy_reader(void *argument)
{
	struct reader_state *state=argument;
	while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)){
		if(mac_check(MAC_SID_KERNEL,MAC_SID_FILE,"file","read"))state->failures++;
		state->checks++;
		if(state->checks==1)complete(&state->ready);
		task_yield();
	}
	return 0;
}

static int replacement_test(void)
{
	file *input=NULL;
	void *data=NULL;
	size_t size=0;
	int error=file_open(NULL,&input,"/kifs/etc/security/policy.bin",FILE_READ);
	if(!error)error=file_get_size(input,&size);
	if(!error&&!(data=malloc(size)))error=ENOMEM;
	if(!error)error=file_pread(input,0,data,size);
	if(input)file_unref(input);
	if(error){free(data);return error;}
	unsigned char *bytes=data;
	unsigned char *section[18]={0};
	size_t lengths[18]={0};
	for(unsigned i=0;i<mac_u32(bytes+24);i++){
		unsigned char *descriptor=bytes+80+24*i;
		unsigned id=mac_u32(descriptor);
		if(id<=17){section[id]=bytes+mac_u64(descriptor+8);lengths[id]=mac_u64(descriptor+16);}
	}
	unsigned types=lengths[4]/8;
	for(unsigned i=0;i<types/2;i++){
		unsigned char temporary[8];
		memcpy(temporary,section[4]+i*8,8);
		memcpy(section[4]+i*8,section[4]+(types-i-1)*8,8);
		memcpy(section[4]+(types-i-1)*8,temporary,8);
	}
	for(size_t i=0;i<lengths[6];i+=4)put32(section[6]+i,types-1-mac_u32(section[6]+i));
	for(size_t i=0;i<lengths[7];i+=32){
		put32(section[7]+i,types-1-mac_u32(section[7]+i));
		put32(section[7]+i+4,types-1-mac_u32(section[7]+i+4));
	}
	for(size_t i=0;i<lengths[8];i+=24)for(unsigned field=4;field<=16;field+=4){
		if(field==12)continue;
		put32(section[8]+i+field,types-1-mac_u32(section[8]+i+field));
	}
	for(size_t i=0;i<lengths[13];i+=8)if(mac_u32(section[13]+i)==2)
		put32(section[13]+i+4,types-1-mac_u32(section[13]+i+4));
	unsigned categories=lengths[14]/4;
	for(unsigned i=0;i<categories/2;i++){
		unsigned char temporary[4];
		memcpy(temporary,section[14]+i*4,4);
		memcpy(section[14]+i*4,section[14]+(categories-i-1)*4,4);
		memcpy(section[14]+(categories-i-1)*4,temporary,4);
	}
	for(size_t i=0;i<lengths[16];i+=4)put32(section[16]+i,categories-1-mac_u32(section[16]+i));
	struct reader_state reader={0};
	completion_init(&reader.ready,"mac-reader");
	task *worker=task_create_kernel_ex("mac-reader",policy_reader,&reader,TASK_PRIORITY_DEFAULT,false);
	if(!worker){free(data);return ENOMEM;}
	int code=0;
	error=task_start(worker);
	if(error){task_free(worker);free(data);return error;}
	if(!error)error=wait_for_completion(&reader.ready);
	for(unsigned i=0;i<2&&!error;i++){
		put64(bytes+16,mac_active_serial()+1);
		error=mac_digest(data,size,bytes+32);
		if(!error)error=mac_load_image(data,size);
	}
	__atomic_store_n(&reader.stop,true,__ATOMIC_RELEASE);
	int joined=task_join(worker,&code);
	if(!error&&(joined||code||reader.failures||!reader.checks))error=EIO;
	free(data);
	return error;
}

static int device_alias_test(void)
{
	file *parent=NULL,*node=NULL,*opened=NULL;
	int error=file_open(NULL,&parent,"/tmp",FILE_READ|FILE_DIR);
	if(!error)error=file_mknod(parent,&node,"mac-null",FILE_CHAR,0600,makedev(1,3));
	if(!error)error=file_open(parent,&opened,"mac-null",FILE_RW);
	uint32_t sid=0,expected=0,reader=0;
	if(!error)error=mac_context_to_sid("system_u:object_r:null_device_t:s0",&expected);
	if(!error)error=mac_file_sid(opened,&sid);
	if(!error&&sid!=expected)error=EIO;
	if(!error)error=mac_context_to_sid("system_u:system_r:test_device_reader_t:s0",&reader);
	if(!error)error=mac_set_mode(2);
	if(!error){
		struct mac_cred *cred=mac_task_cred(task_current());
		uint32_t saved=cred->sid;
		cred->sid=reader;
		size_t written=0,read=1;
		char byte=0;
		bool denied=file_write(opened,&byte,1,&written)==EACCES&&!written;
		bool readable=!file_read(opened,&byte,1,&read)&&!read;
		cred->sid=saved;
		int restored=mac_set_mode(1);
		if(!denied||!readable||restored)error=EIO;
	}
	if(opened)file_unref(opened);
	if(node){file_remove(node);file_unref(node);}
	if(parent)file_unref(parent);
	return error;
}

static int invalid_label_test(void)
{
	file *file=NULL;
	int error=file_open(NULL,&file,"/tmp/mac-invalid-label",FILE_CREATE|FILE_RW);
	if(error)return error;
	char value[MAC_CONTEXT_MAX+1];memset(value,'x',sizeof(value));
	error=file->fs->drv->fs_setxattr(file,"security.auxlabel",value,sizeof(value),0);
	uint32_t sid=0;
	if(!error)error=mac_file_sid(file,&sid);
	if(!error&&sid!=MAC_SID_UNLABELED)error=EIO;
	file_remove(file);file_unref(file);
	return error;
}

static int creation_label(struct file *file,const char *name,void *value,size_t capacity,size_t *length)
{
	(void)file;
	const char label[]="system_u:object_r:test_object_t:s0";
	if(strcmp(name,"security.auxlabel"))return ENODATA;
	*length=sizeof(label)-1;
	if(capacity<*length)return ERANGE;
	memcpy(value,label,*length);
	return 0;
}

static __attribute__((noinline)) int storage_label_test(uint32_t object)
{
	static fs_driver driver={.name="tmpfs",.fs_getxattr=creation_label};
	struct filesystem *filesystem=calloc(1,sizeof(*filesystem));
	if(!filesystem)return ENOMEM;
	filesystem->drv=&driver;
	file parent={.fs=filesystem,.type=FILE_FOLDER,.name="parent"};
	file child={.fs=filesystem,.type=FILE_NORMAL,.name="child",.parent=&parent};
	struct mac_cred *cred=mac_task_cred(task_current());
	uint32_t saved=cred->fscreate;
	int error=0;
	for(unsigned i=0;i<2;i++){
		cred->fscreate=i?object:0;
		if(security_inode_init_security(&child,&parent)!=EOPNOTSUPP)error=EIO;
	}
	cred->fscreate=saved;
	free(filesystem);
	return error;
}

static __attribute__((noinline)) int native_creation_label_test(void)
{
	static fs_driver driver={.name="devtmpfs"};
	struct filesystem *filesystem=calloc(1,sizeof(*filesystem));
	if(!filesystem)return ENOMEM;
	filesystem->drv=&driver;
	file parent={.fs=filesystem,.type=FILE_FOLDER,.name="parent"};
	file child={.fs=filesystem,.name="child",.parent=&parent};
	int error=0;
	for(unsigned i=0;i<2&&!error;i++){
		child.type=i?FILE_BLOCK:FILE_CHAR;
		error=security_inode_init_security(&child,&parent);
		uint32_t sid;
		if(!error)error=mac_file_sid(&child,&sid);
		if(!error&&sid!=MAC_SID_DEVICE)error=EIO;
	}
	free(filesystem);
	return error;
}

static int entrypoint_test(uint32_t denied)
{
	char *arguments[]={"confctl","--help",NULL};
	char *environment[]={"PATH=/bin",NULL};
	task *child=user_task_create_args("mac-entrypoint","/kifs/bin/confctl",arguments,environment);
	if(!child)return ENOMEM;
	struct mac_cred *cred=mac_task_cred(child);
	if(!cred){user_task_discard(child);return EINVAL;}
	cred->exec=denied;
	int error=mac_set_mode(2),code=0;
	if(!error)error=task_start(child);
	if(error)user_task_discard(child);
	else {
		error=task_join(child,&code);
		if(!error&&code!=EACCES)error=EIO;
	}
	int restored=mac_set_mode(1);
	return error?:restored;
}

static __attribute__((noinline)) int secure_exec_test(unsigned mode)
{
	const char *path="/tmp/mac-fixtures/exec-probe";
	file *input=NULL;
	int error=file_open(NULL,&input,path,FILE_READ);
	const char label[]="system_u:object_r:exec_t:s0";
	if(!error)error=security_inode_setxattr(input,"security.auxlabel",label,sizeof(label)-1,0);
	if(!error)error=input->fs->drv->fs_setxattr(input,"security.auxlabel",label,sizeof(label)-1,0);
	if(!error)security_inode_post_setxattr(input,"security.auxlabel");
	if(input)file_unref(input);
	if(error)return error;
	char *arguments[]={"mac-exec-probe",mode?"0":"1",mode==2?"0":"1",
		mode==1?"system_u:system_r:sysadm_t:s0":"system_u:system_r:init_t:s0",NULL};
	char *environment[]={"PATH=/bin","HOME=/tmp/mac-home","LD_LIBRARY_PATH=/tmp/mac-home/.local/lib",NULL};
	task *child=user_task_create_args("mac-secure-exec",path,arguments,environment);
	if(!child)return ENOMEM;
	uint32_t source=0,destination=0;
	error=mac_context_to_sid(mode==2?"system_u:system_r:init_t:s0":
		"system_u:system_r:test_exec_source_t:s0",&source);
	if(!error)error=mac_context_to_sid(mode==1?"system_u:system_r:sysadm_t:s0":
		"system_u:system_r:init_t:s0",&destination);
	struct mac_cred *cred=mac_task_cred(child);
	if(!error&&!cred)error=EINVAL;
	if(!error){cred->sid=source;cred->exec=mode==1?destination:0;error=mac_set_mode(2);}
	int code=0;
	if(!error)error=task_start(child);
	if(error)user_task_discard(child);
	else {
		error=task_join(child,&code);
		if(!error&&code)error=EIO;
	}
	int restored=mac_set_mode(1);
	return error?:restored;
}

static int capability_fixture(ipcbus_kcall *call,void *argument)
{
	if(!ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN))return -EACCES;
	(*(unsigned *)argument)++;
	return 0;
}

static bool snapshot_capability_test(struct mac_cred *cred,uint32_t denied)
{
	unsigned actions=0;
	ipcbus_kmethod *method=NULL;
	int error=ipcbus_kmethod_create_group("/kernel/mac-test","Capability",0,0,0700,
		capability_fixture,&actions,&method);
	if(!expect(!error,"create capability fixture"))return false;

	uint32_t saved=cred->sid;
	perm_cred sender;
	cred->sid=denied;
	perm_cred_current(&sender);
	cred->sid=saved;
	sender.caps=(1ULL<<NS_CAP_SYS_ADMIN)|(1ULL<<NS_CAP_DAC_READ_SEARCH)|
		(1ULL<<NS_CAP_DAC_OVERRIDE)|(1ULL<<NS_CAP_FOWNER)|(1ULL<<NS_CAP_CHOWN);
	sender.uid=sender.gid=1;
	ipcbus_kcall call={.cred=&sender};
	int32_t status=0;
	error=ipcbus_kmethod_invoke(method,&call,&status);
	bool valid=expect(!error&&status==-EACCES&&!actions,"MAC denies the kcall with sys_admin set");
	valid&=expect(perm_check(&sender,2,2,0,NULL,PERM_READ)==EACCES,
		"MAC denies DAC overrides in the captured credential");
	valid&=expect(!perm_is_owner(&sender,2)&&!perm_may_chgrp(&sender,2),
		"MAC denies owner and group overrides in the captured credential");

	call=(ipcbus_kcall){0};
	actions=0;
	error=ipcbus_kmethod_invoke(method,&call,&status);
	valid&=expect(!error&&!status&&actions==1,"kernel caller retains kcall privilege");
	ipcbus_kmethod_destroy(method);
	return valid;
}

static bool storaged_domain_test(void)
{
	uint32_t storaged,executable,init,block,uevent,bus,transitioned=0;
	if(mac_context_to_sid("system_u:system_r:storaged_t:s0",&storaged)||
		mac_context_to_sid("system_u:object_r:storaged_exec_t:s0",&executable)||
		mac_context_to_sid("system_u:system_r:init_t:s0",&init)||
		mac_context_to_sid("system_u:object_r:storaged_block_t:s0",&block)||
		mac_context_to_sid("system_u:object_r:storaged_uevent_t:s0",&uevent)||
		mac_context_to_sid("system_u:object_r:storaged_bus_t:s0",&bus))
		return expect(false,"storaged has a dedicated MAC domain");
	bool valid=expect(mac_match_label(3,"kifs:/bin/storaged",MAC_SID_FILE)==executable,
		"storaged executable has its own label");
	valid&=expect(!mac_transition(2,init,executable,NULL,NULL,&transitioned)&&
		transitioned==storaged,"storaged starts in its restricted domain");
	valid&=expect(!mac_check(storaged,storaged,"capability","sys_admin")&&
		mac_check(storaged,storaged,"capability","sys_boot")==EACCES,
		"storaged receives only its required capability");
	valid&=expect(!mac_check(storaged,block,"ipcbus_method","call")&&
		!mac_check(storaged,block,"ipcbus_property","read")&&
		!mac_check(storaged,uevent,"ipcbus_channel","subscribe")&&
		mac_check(storaged,MAC_SID_BUS,"ipcbus_method","call")==EACCES,
		"storaged can use storage IPCBUS paths only");
	valid&=expect(!mac_check(storaged,bus,"ipcbus_name","create")&&
		!mac_check(storaged,bus,"ipcbus_property","write")&&
		!mac_check(storaged,bus,"ipcbus_channel","send"),
		"storaged can publish only its storage service objects");
	valid&=expect(!mac_check(storaged,MAC_SID_FILE,"filesystem","mount")&&
		!mac_check(storaged,MAC_SID_FILE,"filesystem","unmount"),
		"storaged can mount and unmount managed volumes");
	return valid;
}

static bool symlink_read_test(struct mac_cred *cred)
{
	file *parent=NULL,*link=NULL,*opened=NULL;
	const char name[]="mac-link";
	const char target[]="mac-enforcing";
	char buffer[sizeof(target)];
	size_t used=0;
	uint32_t denied=0;
	int error=mac_context_to_sid("system_u:system_r:test_symlink_reader_t:s0",&denied);
	if(!expect(!error,"resolve symlink test domain"))return false;
	error=file_open(NULL,&parent,"/tmp",FILE_READ|FILE_DIR);
	if(!error)error=file_symlink(parent,&link,name,target);
	bool valid=expect(!error,"create symlink fixture");
	if(error)goto out;

	error=file_readlink(link,buffer,sizeof(buffer),&used);
	valid&=expect(!error&&used==sizeof(target)-1&&!memcmp(buffer,target,used),
		"authorized caller reads the symlink target");
	uint32_t saved=cred->sid;
	cred->sid=denied;
	error=file_open(parent,&opened,name,FILE_PATH|FILE_NOFOLLOW);
	valid&=expect(!error&&opened&&opened->type==FILE_SYMLINK,"MAC allows opening the link itself");
	if(!error){
		error=file_readlink(opened,buffer,sizeof(buffer),&used);
		valid&=expect(error==EACCES&&!used,"MAC denies reading the symlink target");
		file_unref(opened);
	}
	opened=NULL;
	error=file_open(parent,&opened,target,FILE_READ);
	valid&=expect(!error,"MAC allows opening the destination directly");
	if(opened)file_unref(opened);
	opened=NULL;
	error=file_open(parent,&opened,name,FILE_READ);
	valid&=expect(error==EACCES,"MAC denies following the symlink");
	if(opened)file_unref(opened);
	cred->sid=saved;
out:
	if(link){file_remove(link);file_unref(link);}
	if(parent)file_unref(parent);
	return valid;
}

static bool rename_policy_test(struct mac_cred *cred, file *source)
{
	file *parent=NULL;
	uint32_t denied=0;
	int error=mac_context_to_sid("system_u:system_r:test_rename_source_t:s0",&denied);
	bool valid=expect(!error,"resolve rename test domain");
	if(error)return false;
	error=file_open(NULL,&parent,"/tmp",FILE_READ|FILE_DIR);
	valid&=expect(!error,"open rename test parent");
	if(error)return false;
	uint32_t saved=cred->sid;
	cred->sid=denied;
	valid&=expect(security_inode_rename(source,parent,"mac-replaced")==EACCES,
		"MAC denies a protected rename source");
	valid&=expect(security_inode_unlink(parent,source)==EACCES,
		"MAC denies replacing a protected rename target");
	cred->sid=saved;
	file_unref(parent);
	return valid;
}

static int idle_thread(void *arg)
{
	(void)arg;
	return 0;
}

/* A user process makes the kernel create a thread, then forks. */
static bool kernel_thread_label_test(struct mac_cred *cred)
{
	uint32_t domain;
	if(!expect(!mac_context_to_sid("system_u:system_r:init_t:s0",&domain),"thread creator SID"))return false;
	struct mac_cred saved=*cred;
	cred->sid=cred->exec=cred->fscreate=domain;
	struct task *kernel=task_create_kernel_ex("mac-kernel",idle_thread,NULL,TASK_PRIORITY_DEFAULT,true);
	struct task *forked=task_create_ex("mac-fork",idle_thread,NULL,TASK_PRIORITY_DEFAULT,true);
	*cred=saved;
	struct mac_cred *label=kernel?mac_task_cred(kernel):NULL,*inherited=forked?mac_task_cred(forked):NULL;
	bool valid=expect(label&&label->sid==MAC_SID_KERNEL&&!label->exec&&!label->fscreate,
		"a kernel thread a user process triggers runs as the kernel");
	valid&=expect(inherited&&inherited->sid==domain&&inherited->exec==domain,
		"a forked task keeps its parent's label");
	if(kernel)task_free(kernel);
	if(forked)task_free(forked);
	return valid;
}

static int mac_enforcement_test(void)
{
	if(!requested)return EOPNOTSUPP;
	uint64_t denials=mac_denial_count();
	uint32_t denied,same,object,categorized=0;
	bool valid=!mac_context_to_sid("system_u:system_r:test_denied_t:s0",&denied)&&
		!mac_context_to_sid("system_u:system_r:test_denied_t:s0",&same)&&
		!mac_context_to_sid("system_u:object_r:test_object_t:s0",&object);
	valid&=expect(valid&&denied==same,"stable context SID");
	if(!valid)return EIO;
	valid&=expect(!mac_avc_test(denied,object),"cached denials reach Events in permissive and enforcing modes");
	valid&=expect(!mac_context_to_sid("system_u:system_r:init_t:s0:c0,c1",&categorized),"intern MCS context");
	valid&=expect(!mac_update_test(),"signed confd updates and malicious policy preservation");
	valid&=expect(!replacement_test(),"RCU replacement preserves labels across type reordering");
	valid&=expect(!mac_context_to_sid("system_u:system_r:init_t:s0:c1,c0",&same)&&same==categorized,
		"SID survives category reordering");
	valid&=expect(mac_denial_count()==denials+8,"signed updates and RCU readers have zero denials");
	valid&=expect(!secure_exec_test(0),"domain transition enables secure exec and cleans unsafe environment");
	valid&=expect(!secure_exec_test(1),"noatsecure preserves environment but transition stays nondumpable");
	valid&=expect(!secure_exec_test(2),"same domain exec preserves normal environment and dumpability");
	valid&=expect(!mac_object_test(),"native policy and relabel calls release every file reference");
	valid&=expect(!device_alias_test(),"device alias cannot bypass the registry label on I/O");
	valid&=expect(!entrypoint_test(denied),"exec requires destination entrypoint permission");
	valid&=expect(!invalid_label_test(),"oversized inode label resolves to unlabeled");
	valid&=expect(!native_creation_label_test(),"policy device labels need no inode xattr storage");
	valid&=expect(!storage_label_test(object),"creation label requires persistent storage");
	file *context_file=NULL;
	uint32_t context_sid=0;
	int context_error=file_open(NULL,&context_file,"/tmp/mac-context",FILE_CREATE|FILE_RW);
	if(!context_error)context_error=mac_file_sid(context_file,&context_sid);
	valid&=expect(!context_error&&context_sid==object,"initial kernel creation applies file_context");
	if(context_file){file_remove(context_file);file_unref(context_file);}
	valid&=expect(!mac_context_to_sid("system_u:system_r:test_denied_t:s0",&same)&&same==denied,"SID survives policy replacement");
	uint64_t serial=mac_active_serial(),generation=mac_active_generation();
	unsigned char malformed[80]={0};
	valid&=expect(mac_load_image(malformed,sizeof(malformed))!=0&&
		mac_active_serial()==serial&&mac_active_generation()==generation,"bad policy preserves active generation");
	valid&=expect(mac_load_image(malformed,MAC_POLICY_MAX_SIZE+1)==E2BIG&&
		mac_active_serial()==serial&&mac_active_generation()==generation,"oversized policy preserves active generation");
	file *opened=NULL;
	int error=file_open(NULL,&opened,"/tmp/mac-enforcing",FILE_CREATE|FILE_RW);
	if(error)return error;
	struct socket socket={.domain=AF_INET,.type=SOCK_STREAM};
	struct filesystem *filesystem=calloc(1,sizeof(*filesystem));
	if(!filesystem){file_remove(opened);file_unref(opened);return ENOMEM;}
	error=security_blob_alloc(SECURITY_BLOB_SOCKET,&socket.security);
	if(!error)error=security_socket_alloc(&socket);
	if(!error)error=security_blob_alloc(SECURITY_BLOB_SUPERBLOCK,&filesystem->security);
	ipcbus_entry *entry=calloc(1,sizeof(*entry)+sizeof("/kernel/test"));
	if(!entry)error=ENOMEM;
	if(!error){
		memcpy(entry->key,"/kernel/test",sizeof("/kernel/test"));
		error=security_blob_alloc(SECURITY_BLOB_IPCBUS_ENTRY,&entry->lsm_security);
		if(!error)error=security_ipcbus_entry_alloc(entry);
	}
	if(error)goto out;
	valid&=expect(!mac_vfs_test(false),"permissive VFS changes go through and are recorded");
	// a new rate window, for the enforcing run to leave detailed records as well
	task_msleep(1000);
	denials=mac_denial_count();
	valid&=expect(!mac_set_mode(2),"enter enforcing");
	valid&=storaged_domain_test();
	struct mac_cred *cred=mac_task_cred(task_current());
	uint32_t saved=cred->sid;
	cred->sid=denied;
	perm_cred sender;
	perm_cred_current(&sender);
	valid&=expect(security_file_permission(opened,FILE_READ)==EACCES,"file read denied");
	char byte='x';
	valid&=expect(file_pread(opened,0,&byte,1)==EACCES,"a read of an open file denied");
	valid&=expect(file_pwrite(opened,0,&byte,1)==EACCES,"a write to an open file denied");
	valid&=expect(security_task_kill(task_current(),task_current(),0)==EACCES,"process signal denied");
	valid&=expect(security_socket_bind(&socket,NULL)==EACCES,"socket bind denied");
	valid&=expect(security_device_open(opened,NULL)==EACCES,"device open denied");
	valid&=expect(security_settime()==EACCES,"system settime denied");
	valid&=expect(security_sb_set_mnt_opts(filesystem,"context=system_u:object_r:file_t:s0")==EACCES,
		"forced mount context requires relabel permission");
	valid&=expect(security_ipcbus_method_call(&sender,entry)==EACCES,"IPCBUS method denied");
	uint64_t audited=mac_denial_count();
	valid&=expect(security_capable_noaudit(task_current(),NS_CAP_FSETID)==EACCES&&mac_denial_count()==audited,
		"an unaudited capability probe is refused without a denial record");
	struct task_ptrace_creds tracer;
	task_ptrace_creds_current(&tracer);
	valid&=expect(security_ptrace_access_check_noaudit(task_current(),TASK_PTRACE_FSCREDS|TASK_PTRACE_NOAUDIT,&tracer)==EACCES&&
		mac_denial_count()==audited,"an unaudited ptrace probe is refused without a denial record");
	cred->sid=saved;
	valid&=expect(security_ipcbus_method_call(&sender,entry)==EACCES,"deferred sender keeps original SID");
	valid&=expect(!verifier_boolean("permissive_test_denied_t",true),"domain permissive enabled");
	cred->sid=denied;
	valid&=expect(!security_file_permission(opened,FILE_READ),"domain permissive admits denied read");
	valid&=expect(!mac_check(denied,object,"file","write"),"domain permissive admits cached write");
	cred->sid=saved;
	valid&=expect(!verifier_boolean("permissive_test_denied_t",false),"domain permissive disabled");
	valid&=expect(mac_check(denied,object,"file","write")==EACCES,"boolean update invalidates a permissive decision");
	valid&=expect(!mac_set_mode(1),"return permissive");
	valid&=expect(!verifier_boolean("policy_locked",true)&&mac_get_mode()==2,"lock policy enters enforcing");
	valid&=expect(mac_set_mode(1)==EPERM,"locked policy rejects permissive");
	valid&=expect(verifier_boolean("policy_locked",false)==EPERM,"locked policy rejects unlocking");
	valid&=expect(mac_denial_count()==denials+15,"only expected denials occurred");
	valid&=expect(!mac_avc_flood_test(denied,object),"a denial flood cannot rotate an earlier audit record out of the ring");
	valid&=kernel_thread_label_test(cred);
	valid&=snapshot_capability_test(cred,denied);
	valid&=symlink_read_test(cred);
	valid&=rename_policy_test(cred,opened);
	valid&=expect(!mac_vfs_test(true),"enforcing VFS changes are refused before they happen");
	// the machine powers off next, which has to write these out first: five, and that there were more
	struct task *task=task_current();
	uint64_t caps=task->cap_effective;
	uid_t euid=task->euid;
	uint32_t last=0;
	unsigned refused=0;
	valid&=expect(!mac_context_to_sid("system_u:system_r:test_device_reader_t:s0",&last),"last denied domain");
	task->cap_effective=caps&~(1ULL<<NS_CAP_AUDIT_CONTROL);
	task->euid=60123;
	for(unsigned i=0;i<12;i++)refused+=mac_check(last,object,"file","unlink")==EACCES;
	task->euid=euid;
	task->cap_effective=caps;
	valid&=expect(refused==12,"last denials before the power goes");
out:
	if(entry){security_ipcbus_entry_free(entry);security_blob_free(entry->lsm_security);free(entry);}
	security_socket_free(&socket);security_blob_free(socket.security);
	security_sb_free(filesystem);security_blob_free(filesystem->security);free(filesystem);
	file_remove(opened);file_unref(opened);
	return error?error:valid?0:EIO;
}
REGISTER_DRIVER_SELFTEST(mac_enforcement,"mac-enforcement","MAC enforcement",
	mac_enforcement_test,SELFTEST_EXPLICIT);
