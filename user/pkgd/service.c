/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<pkgd/builtin.h>
#include<conf.h>
#include<cJSON.h>
#include<aux-log.h>
#include<gui/app-principal.h>
#include<gui/task-context.h>
#include<ipcbus.h>
#include<gui/task-context.h>
#include<linux/posix_acl.h>
#include<linux/posix_acl_xattr.h>
#include<stddef.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<signal.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/pidfd.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/window.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/eventfd.h>
#include<poll.h>
#include<task-role.h>
#include<time.h>
#include<tzdata.h>
#include<unistd.h>
#include<zip.h>

#define PKGD_INDEX_MAX (4U*1024U*1024U)
#define PKGD_ROOT_MAX 64U
#define PKGD_TXN PKGD_STORE "/transaction.json"
#define PKGD_TXN_INDEX PKGD_STORE "/transaction.index"
#define PKGD_TXN_TMP PKGD_TXN ".tmp"
#define PKGD_TXN_INDEX_TMP PKGD_TXN_INDEX ".tmp"
#define PKGD_INDEX_TMP PKGD_INDEX ".tmp"
#define PKGD_TXN_MAX (64U*1024U)
#define PKGD_GRANTS_PAGE_MAX 1U
#define PKGD_RECONCILE_DELAY_MIN 1000U
#define PKGD_RECONCILE_DELAY_MAX 60000U
#define PKGD_SYSTEM_IMAGE_INVENTORY "/kifs/share/auxiliaryos/security/system-packages"

static const char*system_image_inventory=PKGD_SYSTEM_IMAGE_INVENTORY;
static const char*system_packages_dir=PKGD_SYSTEM_PACKAGES_DIR;
#ifdef PKGD_TEST
static int test_drop_privileges_error;
static const char*test_permission_table;
static const char*test_permission_groups;
static const char*test_privapp_permissions;

static const char*test_policy_path(const char*local,const char*path){
	return local?local:(access(path,R_OK)==0?path:NULL);
}
#endif

static const char*permission_table_path(void){
#ifdef PKGD_TEST
	if(test_permission_table)return test_permission_table;
	if(test_policy_path(NULL,"/tmp/pkgd-service-permissions"))
		return "/tmp/pkgd-service-permissions";
#endif
	return PKGD_PERMISSION_TABLE;
}

static const char*permission_groups_path(void){
#ifdef PKGD_TEST
	if(test_permission_groups)return test_permission_groups;
	if(test_policy_path(NULL,"/tmp/pkgd-service-permission-groups"))
		return "/tmp/pkgd-service-permission-groups";
#endif
	return PKGD_PERMISSION_GROUPS;
}

static const char*privapp_permissions_path(void){
#ifdef PKGD_TEST
	if(test_privapp_permissions)return test_privapp_permissions;
	if(test_policy_path(NULL,"/tmp/pkgd-service-privapp-permissions"))
		return "/tmp/pkgd-service-privapp-permissions";
#endif
	return PKGD_PRIVAPP_PERMISSIONS;
}

#define PKGD_APP_SECUREBITS \
	(SECBIT_NOROOT|SECBIT_NOROOT_LOCKED|SECBIT_NO_SETUID_FIXUP| \
	 SECBIT_NO_SETUID_FIXUP_LOCKED)

static int package_drop_bounding(uint64_t keep){
	for(unsigned cap=0;cap<64;cap++)
		if(!(keep&UINT64_C(1)<<cap)&&
			prctl(PR_CAPBSET_DROP,cap,0,0,0)<0&&errno!=EINVAL)return errno;
	return 0;
}

static int package_drop_privileges(
	uid_t uid,gid_t gid,const gui_desktop_entry*desktop
){
#ifdef PKGD_TEST
	if(test_drop_privileges_error)return test_drop_privileges_error;
#endif
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct caps[2]={{0}};
	gid_t groups[GUI_DESKTOP_ENTRY_GROUPS_MAX+1];
	uint32_t group_values[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	uint64_t capability_mask=desktop?desktop->capabilities:0;
	size_t group_count=gui_desktop_entry_group_ids(
		desktop?desktop->groups:0,group_values,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	int error;
	if(prctl(PR_SET_SECUREBITS,PKGD_APP_SECUREBITS,0,0,0)<0&&errno!=EPERM)return errno;
	if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)<0)return errno;
	if(group_count>=ARRAY_SIZE(groups))return E2BIG;
	for(size_t i=0;i<group_count;i++)groups[i]=(gid_t)group_values[i];
	if(group_count&&groups[0]!=WINDOW_GUI_CLIENT_GID){
		bool present=false;
		for(size_t i=0;i<group_count;i++)
			if(groups[i]==WINDOW_GUI_CLIENT_GID)present=true;
		if(!present)groups[group_count++]=WINDOW_GUI_CLIENT_GID;
	}else if(!group_count)groups[group_count++]=WINDOW_GUI_CLIENT_GID;
	if((error=package_drop_bounding(capability_mask))&&error!=EPERM)return error;
	if(desktop&&desktop->session_identity)
		return gui_session_app_principal(capability_mask,desktop->groups)<0?errno:0;
	if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)return errno;
	caps[0].effective=(uint32_t)capability_mask;
	caps[0].permitted=(uint32_t)capability_mask;
	caps[0].inheritable=(uint32_t)capability_mask;
	caps[1].effective=(uint32_t)(capability_mask>>32);
	caps[1].permitted=(uint32_t)(capability_mask>>32);
	caps[1].inheritable=(uint32_t)(capability_mask>>32);
	if(setgroups(group_count,groups)<0||setresgid(gid,gid,gid)<0||
		setresuid(uid,uid,uid)<0)return errno;
	if(capset(&header,caps)<0)return errno;
	if(prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)<0)return errno;
	for(unsigned cap=0;cap<64;cap++)
		if(capability_mask&UINT64_C(1)<<cap&&
			prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_RAISE,cap,0,0)<0)return errno;
	return 0;
}

typedef struct pkgd_record{
	pkgd_manifest manifest;
	char hash[65];
	char signer[65];
	char root[PKGD_ROOT_MAX];
	uid_t owner;
	gid_t group;
	uid_t runtime;
	bool registered;
	bool system_package;
	/* The stored manifest is no longer accepted: only installing over it or removing it works. */
	bool broken;
}pkgd_record;

/* A window over the whole output could pose as the lock screen or a system dialog. */
static int package_window_policy(const pkgd_record*record,const pkgd_activity*activity){
	return activity->fullscreen&&!record->system_package?EPERM:0;
}

static int package_desktop_policy(const pkgd_record*record){
	if(!record)return EINVAL;
	for(size_t i=0;i<record->manifest.activity_count;i++)
		if(package_window_policy(record,record->manifest.activities+i))return EPERM;
	if(!record->system_package&&
		(record->manifest.desktop.groups||record->manifest.desktop.capabilities||
		record->manifest.desktop.session_identity))
		return EPERM;
	return 0;
}

/*
 * The user and group a package runs as: its own, or those of the session's apps
 * for a system package whose verified desktop file says so. record->runtime names
 * the package either way, and owns its namespace and data.
 */
static int package_principal(const pkgd_record*record,const gui_desktop_entry*desktop,
	uid_t*uid,gid_t*gid){
	*uid=record->runtime;
	*gid=record->runtime;
	if(!desktop->session_identity)return 0;
	if(!record->system_package){errno=EPERM;return -1;}
	gui_session_app_ids(uid,gid);
	return 0;
}

static const gui_desktop_entry*package_effective_desktop(
	const pkgd_record*record,const gui_desktop_entry*desktop
){
	return record&&record->system_package?desktop:NULL;
}

#ifdef PKGD_TEST
int pkgd_test_session_policy(bool system){
	pkgd_record record={0};
	record.system_package=system;
	record.manifest.desktop.session_identity=true;
	return package_desktop_policy(&record);
}

int pkgd_test_window_policy(bool system,const pkgd_activity*activity){
	pkgd_record*record=calloc(1,sizeof(*record));
	int result;
	if(!record)return ENOMEM;
	record->system_package=system;
	record->manifest.activity_count=1;
	record->manifest.activities[0]=*activity;
	result=package_desktop_policy(record);
	free(record);
	return result;
}

int pkgd_test_principal(bool system,bool session,uid_t runtime,uid_t*uid,gid_t*gid){
	pkgd_record record={0};
	gui_desktop_entry desktop={.session_identity=session};
	record.system_package=system;
	record.runtime=runtime;
	return package_principal(&record,&desktop,uid,gid);
}

/* The child of a launch, as far as its credentials go. */
int pkgd_test_drop_session(uint32_t groups,uint64_t capabilities){
	gui_desktop_entry desktop={.groups=groups,.capabilities=capabilities,.session_identity=true};
	uid_t uid;
	gid_t gid;
	gui_session_app_ids(&uid,&gid);
	return package_drop_privileges(uid,gid,&desktop);
}

int pkgd_test_desktop_policy(bool system,uint32_t groups,uint64_t capabilities){
	pkgd_record record={0};
	record.system_package=system;
	record.manifest.desktop.groups=groups;
	record.manifest.desktop.capabilities=capabilities;
	return package_desktop_policy(&record);
}

int pkgd_test_effective_desktop(bool system,uint32_t groups,uint64_t capabilities,
	uint32_t*out_groups,uint64_t*out_capabilities){
	pkgd_record record={0};
	gui_desktop_entry desktop={.groups=groups,.capabilities=capabilities};
	const gui_desktop_entry*effective;
	record.system_package=system;
	effective=package_effective_desktop(&record,&desktop);
	if(out_groups)*out_groups=effective?effective->groups:0;
	if(out_capabilities)*out_capabilities=effective?effective->capabilities:0;
	return 0;
}

int pkgd_test_headless_effective_desktop(bool system,uint32_t groups,
	uint64_t capabilities,uint32_t*out_groups,uint64_t*out_capabilities){
	return pkgd_test_effective_desktop(system,groups,capabilities,
		out_groups,out_capabilities);
}
#endif

typedef struct pkgd_dir_entry{
	uint64_t inode,offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}pkgd_dir_entry;

typedef enum pkgd_transaction_kind{
	PKGD_TRANSACTION_INSTALL,
	PKGD_TRANSACTION_REMOVE,
}pkgd_transaction_kind;

typedef struct pkgd_transaction{
	pkgd_transaction_kind kind;
	bool committed,old_index;
	char root[PKGD_ROOT_MAX];
	char old_root[PKGD_ROOT_MAX];
	char stage[PKGD_ROOT_MAX];
	char trash[PKGD_ROOT_MAX];
	char data_id[PKGD_ACTIVITY_ID_MAX];
	uid_t data_uid;
	bool data_root_existing,data_files_existing,data_cache_existing;
	bool data_root_created,data_files_created,data_cache_created;
	bool data_root_create_started;
	bool data_remove_done;
	bool data_root_identity_valid;
	uint64_t data_root_dev,data_root_ino;
}pkgd_transaction;

typedef enum pkgd_method{
	PKGD_METHOD_LIST,
	PKGD_METHOD_INSTALL,
	PKGD_METHOD_REMOVE,
	PKGD_METHOD_LAUNCH,
	PKGD_METHOD_CHECK_DRIVING,
	PKGD_METHOD_STOP,
	PKGD_METHOD_CLEAR,
	PKGD_METHOD_RESOLVE_INTENT,
	PKGD_METHOD_START_SERVICE,
	PKGD_METHOD_BROADCAST,
}pkgd_method;

typedef struct pkgd_app_child{
	pid_t pid;
	uid_t uid;
	struct pkgd_app_child*next;
}pkgd_app_child;

static pkgd_app_child*app_children;
static volatile sig_atomic_t app_child_event;
static bool namespace_reconcile_pending,namespace_reconcile_reported;
static bool namespace_reconcile_startup;
#ifdef PKGD_TEST
static int namespace_reconcile_error;
#endif
static bool tzdata_reconcile_pending,tzdata_reconcile_reported;
static uint64_t reconcile_at,reconcile_mounts;
static unsigned reconcile_delay;
static bool reconcile_confd_event,reconcile_mount_event;
/* The store or the policy over it could not be opened, and why. */
static bool store_unavailable;
static int store_error;
static volatile int service_wake=-1;
static int admitted;
static volatile int*service_stop;
static int service_bus=-1;
static int package_events_channel=-1;
static int relaunched_channel=-1;
static uint64_t package_events_epoch,package_events_revision;
static int grants_method_handle=-1;
static uint64_t active_call;
static bool request_canceled;
static bool index_pruned_system;
static bool prompt_pending;
static bool test_auto_confirm;
static bool test_external_event_bus;
static int grants_revision;
#ifdef PKGD_TEST
static bool test_hold_launch,test_fail_readback;
static int test_clear_writer_wakeup=-1,test_clear_writer_ready=-1;
static bool test_clear_writer_at_root;
#endif

static int policy_bus(int bus){return service_bus>=0?service_bus:bus;}

static bool admit(void){
	if(__atomic_exchange_n(&admitted,1,__ATOMIC_ACQUIRE)){errno=EBUSY;return false;}
	request_canceled=false;
	return true;
}

static void release(void){__atomic_store_n(&admitted,0,__ATOMIC_RELEASE);}

static bool request_alive(void){
	if(service_bus>=0)(void)ipcbus_poll(service_bus,0);
	if(active_call&&(request_canceled||(service_stop&&*service_stop))){errno=ECANCELED;return false;}
	return true;
}

static int format(char*out,size_t size,const char*fmt,...);
static void report_error(const char*step,int error);
static int index_read(cJSON**out);
static bool history_system(const cJSON*item);
static const pkgd_config*record_app(const pkgd_record*record);
static const pkgd_config*record_tzdata(const pkgd_record*record);
static const pkgd_config*manifest_tzdata(const pkgd_manifest*manifest);
static int package_stop(const char*id,bool force);
static bool package_shares_uid(uid_t runtime);
static int republish_grants(int bus);
static int app_data_remove(const char*id,uid_t uid,uint64_t expected_dev,uint64_t expected_ino);
static int transaction_write(const pkgd_transaction*transaction);
static int app_data_rollback(const pkgd_transaction*transaction);
static int transaction_remove_data(pkgd_transaction*transaction,bool recovery);
static int app_uid_quiesce(uid_t uid);
static int app_cgroup_reclaim_stale(void);
static int clear_tree_at(
	int dir,const char*parent_path,const char*name,bool remove_root,uid_t uid,
	uint64_t expected_dev,uint64_t expected_ino
);
static int data_child_present(int parent,const char*name,uid_t uid,bool*present);
static int app_cgroup_create(pid_t pid,const char*id,char*out,size_t size);
static int app_cgroup_stop(const char*path,bool force);

static void app_child_signal(int number){
	(void)number;app_child_event=1;
}

static int app_namespace_name(const char*id,char*name,size_t size){
	return format(name,size,"app/%s",id);
}

/* What an application left behind when another took its ID goes by its runtime ID. */
static int displaced_name(uid_t uid,char*name,size_t size){
	return format(name,size,"displaced-%u",(unsigned)uid);
}

static bool displaced_name_valid(const char*name){
	if(strncmp(name,"displaced-",10)||!name[10])return false;
	for(const char*p=name+10;*p;p++)if(*p<'0'||*p>'9')return false;
	return true;
}

static int app_namespace_owner(int bus,const char*app,uid_t*owner){
	ipcbus_value*info=NULL;int64_t number;int result=-1;
	if(conf_namespace_info(bus,app,&info)<0)return -1;
	if(!ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&number)||number<0||number>UINT32_MAX)
		errno=EINVAL;
	else{*owner=(uid_t)number;result=0;}
	ipcbus_value_free(info);return result;
}

/* Whether an application of the image runs as uid, or one that came with it as a package. */
static bool app_uid_system(uid_t uid){
	cJSON*root=NULL;bool system=false;
	if(!uid||(uid>=PKGD_BUILTIN_UID_BASE&&uid<PKGD_BUILTIN_UID_END))return true;
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END||index_read(&root)<0)return false;
	system=history_system(cJSON_GetArrayItem(cJSON_GetObjectItem(root,"history"),(int)(uid-PKGD_APP_UID_BASE)));
	cJSON_Delete(root);return system;
}

/*
 * The image's own application keeps its settings when it becomes a package, or
 * the other way around. Those of any other are kept for their owner, and are
 * not for whoever has the ID after it.
 */
static int app_namespace_displace(int bus,const char*app,uid_t uid){
	char id[PKGD_ACTIVITY_ID_MAX],name[CONF_PATH_MAX];uid_t owner;
	if(app_namespace_owner(bus,app,&owner)<0)return -1;
	if(owner==uid)return 0;
	if(app_uid_system(owner)&&app_uid_system(uid))return conf_namespace_set_owner(bus,app,uid,uid);
	if(displaced_name(owner,id,sizeof(id))<0||app_namespace_name(id,name,sizeof(name))<0||
	   conf_namespace_rename(bus,app,name)<0)return -1;
	fprintf(stderr,"pkgd: settings of user %u in %s are now in %s\n",(unsigned)owner,app,name);
	if(displaced_name(uid,id,sizeof(id))<0||app_namespace_name(id,name,sizeof(name))<0)return -1;
	return conf_namespace_rename(bus,name,app)<0&&errno!=ENOENT?-1:0;
}

static int app_namespace_create(int bus,const char*id,uid_t uid,gid_t gid){
	const char*system_parents[]={"system"};
	char app[CONF_PATH_MAX];
	if(bus<0)return 0;
	if(app_namespace_name(id,app,sizeof(app))<0){errno=ENAMETOOLONG;return -1;}
	if(app_namespace_displace(bus,app,uid)<0&&errno!=ENOENT)return -1;
	if(conf_namespace_create(bus,app,uid,gid,0700,CONF_NAMESPACE_DEFAULT_QUOTA,
		system_parents,1,false)<0&&errno!=EEXIST)return -1;
	return 0;
}

static int app_namespace_remove_status(int bus,const char*id){
	char app[CONF_PATH_MAX];
	if(bus<0||app_namespace_name(id,app,sizeof(app))<0)return -1;
	if(conf_namespace_delete(bus,app)<0&&errno!=ENOENT)return -1;
	return 0;
}

/* What the application saved of its activities. Removing its namespace drops that as well. */
static int app_state_drop(const char*id){
	int bus=policy_bus(-1),own=-1,result,saved;
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};ipcbus_writer writer;
	if(bus<0&&(bus=own=ipcbus_create())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,id);
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,CONF_SAVED_STATE_PATH,"DropApp",&writer,&reply);
	if(!result&&reply.status<0){errno=-reply.status;result=-1;}
	if(result<0&&errno==ENOENT)result=0;
	saved=errno;
	ipcbus_writer_fini(&writer);ipcbus_result_release(bus,&reply);
	if(own>=0)ipcbus_destroy(own);
	errno=saved;return result<0?-1:0;
}

/* Its settings, as a new installation has none. What an administrator made read-only is kept. */
static int app_settings_clear(const char*id,uid_t runtime,bool*kept){
	int bus=policy_bus(-1),own=-1,result=-1,saved;
	char app[CONF_PATH_MAX];
	*kept=false;
	if(app_namespace_name(id,app,sizeof(app))<0){errno=ENAMETOOLONG;return -1;}
	if(bus<0&&(bus=own=ipcbus_create())<0)return -1;
	if(conf_namespace_delete_writable(bus,app)<0){
		*kept=errno==EROFS;
		if(!*kept&&errno!=ENOENT)goto done;
	}
	if(!*kept&&app_namespace_create(bus,id,runtime,runtime)<0&&errno!=ENOENT)goto done;
	result=0;
done:
	saved=errno;
	if(own>=0)ipcbus_destroy(own);
	errno=saved;return result;
}

static void app_child_track(pid_t pid,uid_t uid){
	pkgd_app_child*child=calloc(1,sizeof(*child));
	if(!child)return;
	child->pid=pid;child->uid=uid;child->next=app_children;app_children=child;
}

static void app_children_reap(int bus){
	pkgd_app_child**at;
	for(at=&app_children;*at;){
		pkgd_app_child*child=*at;pid_t pid=waitpid(child->pid,NULL,WNOHANG);
		if(!pid||(pid<0&&errno!=ECHILD)){at=&child->next;continue;}
		if(conf_namespace_unregister_client(bus,child->pid,child->uid)<0&&
		   errno!=ENOENT&&errno!=ECONNREFUSED)
			report_error("unregister application process",errno);
		*at=child->next;free(child);
	}
	app_child_event=0;
}

static unsigned stage_number;

#ifdef PKGD_TEST
static unsigned faults;
static const char*test_stage="start";
void pkgd_test_fault(unsigned mask){faults=mask;}
const char*pkgd_test_stage(void){return test_stage;}
#define STAGE(name) (test_stage=(name))
#define FAULT(fault) fault_injected(1U<<(fault))
static void test_data_root_state(const char*stage,const char*id){
	char path[PKGD_PATH_MAX];struct stat st;int length;
	if(!id||!id[0])return;
	length=snprintf(path,sizeof(path),"%s/%s",PKGD_DATA,id);
	if(length<0||(size_t)length>=sizeof(path))return;
	if(lstat(path,&st)==0)
		fprintf(stderr,"pkgd: %s data-root exists uid=%u gid=%u mode=%o dev=%llu ino=%llu\n",
			stage,(unsigned)st.st_uid,(unsigned)st.st_gid,(unsigned)(st.st_mode&07777),
			(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);
	else if(errno!=ENOENT)
		fprintf(stderr,"pkgd: %s data-root stat failed: %s\n",stage,strerror(errno));
}
static bool fault_injected(unsigned mask){
	if(!(faults&mask))return false;
	faults&=~mask;errno=EIO;return true;
}
#else
#define STAGE(name) ((void)(name))
#define FAULT(...) false
#endif

static int text(ipcbus_view value,char*out,size_t size,bool required){
	size_t length;const char*str=ipcbus_view_string(value,&length);
	if(!value.at&&!required){out[0]=0;return 0;}
	if(!str||(!length&&required)||length>=size||memchr(str,0,length))return -1;
	memcpy(out,str,length);out[length]=0;return 0;
}

static int format(char*out,size_t size,const char*fmt,...){
	va_list arguments;int length;
	va_start(arguments,fmt);length=vsnprintf(out,size,fmt,arguments);va_end(arguments);
	return length<0||(size_t)length>=size?-1:0;
}

static int write_all(int fd,const void*data,size_t length){
	size_t used=0;
	while(used<length){
		ssize_t written=write(fd,(const char*)data+used,length-used);
		if(written<=0)return -1;
		used+=(size_t)written;
	}
	return 0;
}

static int read_small_file(const char*path,void**data,size_t*length,size_t limit){
	struct stat st;int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);void*buffer;size_t used=0;
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||(uint64_t)st.st_size>limit){
		close(fd);errno=EFBIG;return -1;
	}
	if(!(buffer=malloc((size_t)st.st_size+1U))){close(fd);return -1;}
	while(used<(size_t)st.st_size){
		ssize_t got=read(fd,(char*)buffer+used,(size_t)st.st_size-used);
		if(got<=0){free(buffer);close(fd);errno=EIO;return -1;}
		used+=(size_t)got;
	}
	close(fd);((char*)buffer)[used]=0;*data=buffer;*length=used;return 0;
}

static int snapshot_fd(int fd,void**data,size_t*length){
	return pkgd_snapshot(fd,data,length,15000,request_alive);
}

static bool hash_valid(const char*hash){
	if(!hash||strlen(hash)!=64)return false;
	for(size_t i=0;i<64;i++)if(!((hash[i]>='0'&&hash[i]<='9')||(hash[i]>='a'&&hash[i]<='f')))return false;
	return true;
}

static bool root_valid(const char*root){
	if(!root||strncmp(root,"pkg-",4)||strlen(root)>=PKGD_ROOT_MAX)return false;
	for(const char*p=root+4;*p;p++)if(!((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')))return false;
	return true;
}

static int index_path(char*path,size_t size){
	if(strlen(PKGD_INDEX)>=size){errno=ENAMETOOLONG;return -1;}
	strcpy(path,PKGD_INDEX);return 0;
}

static int ensure_store(void){
	if(mkdir("/var",0755)<0&&errno!=EEXIST)return -1;
	if(mkdir("/var/lib",0755)<0&&errno!=EEXIST)return -1;
	if(mkdir("/var/lib/auxiliaryos",0755)<0&&errno!=EEXIST)return -1;
	if(mkdir(PKGD_STORE,0755)<0&&errno!=EEXIST)return -1;
	int fd=open(PKGD_STORE,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	struct stat st;
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=0||(st.st_mode&022)){
		close(fd);errno=EACCES;return -1;
	}
	return fd;
}

static int ensure_data_root(void){
	int fd;struct stat st;
	if(mkdir(PKGD_DATA,0711)<0&&errno!=EEXIST)return -1;
	if((fd=open(PKGD_DATA,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid||st.st_gid){
		close(fd);errno=EACCES;return -1;
	}
	if((st.st_mode&07777)!=0711&&fchmod(fd,0711)<0){
		int saved=errno;close(fd);errno=saved;return -1;
	}
	if(fstat(fd,&st)<0||st.st_uid||st.st_gid||(st.st_mode&07777)!=0711){
		close(fd);errno=EACCES;return -1;
	}
	return fd;
}

static int data_dir_verify(int fd,uid_t uid){
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=uid||st.st_gid!=uid||
	   (st.st_mode&07777)!=0700){errno=EACCES;return -1;}
	return 0;
}

static int data_dir_verify_device(int fd,uid_t uid,dev_t device,struct stat*out){
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)||st.st_uid!=uid||st.st_gid!=uid||
	   (st.st_mode&07777)!=0700||st.st_dev!=device){errno=EACCES;return -1;}
	if(out)*out=st;
	return 0;
}

static int data_root_identity(int fd,pkgd_transaction*transaction){
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)){errno=EACCES;return -1;}
	transaction->data_root_dev=st.st_dev;
	transaction->data_root_ino=st.st_ino;
	transaction->data_root_identity_valid=true;
	return 0;
}

static int data_child_prepare(int parent,const char*name,uid_t uid,bool*existing,bool*created){
	int fd=-1;bool made=false;int saved;
	*existing=false;*created=false;
	fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd>=0)*existing=true;
	else if(errno==ENOENT){
		if(mkdirat(parent,name,0700)<0){if(errno!=EEXIST)return -1;}
		else made=true;
		fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(fd>=0&&!made)*existing=true;
	}
	if(fd<0){if(errno==ELOOP||errno==ENOTDIR)errno=EEXIST;return -1;}
	if(made&&FAULT(PKGD_FAULT_DATA_CHOWN_CRASH))kill(getpid(),SIGKILL);
	if(made&&fchown(fd,uid,uid)<0){
		saved=errno;close(fd);(void)unlinkat(parent,name,AT_REMOVEDIR);errno=saved;return -1;
	}
	if(made&&fchmod(fd,0700)<0){
		saved=errno;close(fd);(void)unlinkat(parent,name,AT_REMOVEDIR);errno=saved;return -1;
	}
	if(data_dir_verify(fd,uid)<0){close(fd);errno=EEXIST;return -1;}
	close(fd);*created=made;return 0;
}

static int app_data_prepare(pkgd_transaction*transaction){
	int parent=-1,dir=-1,result=-1,saved;bool existing,created;
	if((parent=ensure_data_root())<0)return -1;
	if(!transaction->data_root_existing&&!transaction->data_root_created&&
	   !transaction->data_root_create_started){
		transaction->data_root_create_started=true;
		if(transaction_write(transaction)<0)goto done;
	}
	if(data_child_prepare(parent,transaction->data_id,transaction->data_uid,
		&existing,&created)<0)goto done;
	transaction->data_root_existing=existing;
	transaction->data_root_created=created;
	dir=openat(parent,transaction->data_id,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(dir<0||data_dir_verify(dir,transaction->data_uid)<0||
	   data_root_identity(dir,transaction)<0)goto done;
	if(FAULT(PKGD_FAULT_DATA_IDENTITY_CRASH))kill(getpid(),SIGKILL);
	if(transaction_write(transaction)<0)goto done;
	if(data_child_prepare(dir,"files",transaction->data_uid,&existing,&created)<0)goto done;
	transaction->data_files_existing=existing;
	transaction->data_files_created=created;
	if(created&&transaction_write(transaction)<0)goto done;
	if(data_child_prepare(dir,"cache",transaction->data_uid,&existing,&created)<0)goto done;
	transaction->data_cache_existing=existing;
	transaction->data_cache_created=created;
	if(created&&transaction_write(transaction)<0)goto done;
	if(FAULT(PKGD_FAULT_DATA_PREPARE_CRASH))kill(getpid(),SIGKILL);
	result=0;
done:
	saved=errno;
	if(result<0&&(transaction->data_root_created||transaction->data_files_created||
		transaction->data_cache_created)){
		if(app_data_rollback(transaction)<0)report_error("remove uncommitted application data",errno);
	}
	if(dir>=0)close(dir);
	if(parent>=0)close(parent);
	if(result<0)errno=saved;
	return result;
}

static int app_data_probe(pkgd_transaction*transaction){
	int parent=-1,dir=-1;bool present;
	if((parent=ensure_data_root())<0)return -1;
	if(data_child_present(parent,transaction->data_id,transaction->data_uid,&present)<0){errno=EEXIST;goto fail;}
	transaction->data_root_existing=present;
	if(!present){
		transaction->data_files_existing=false;transaction->data_cache_existing=false;
		close(parent);return 0;
	}
	dir=openat(parent,transaction->data_id,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(dir<0||data_dir_verify(dir,transaction->data_uid)<0||
	   data_root_identity(dir,transaction)<0)goto fail;
	if(data_child_present(dir,"files",transaction->data_uid,&present)<0){errno=EEXIST;goto fail;}
	transaction->data_files_existing=present;
	if(data_child_present(dir,"cache",transaction->data_uid,&present)<0){errno=EEXIST;goto fail;}
	transaction->data_cache_existing=present;
	close(dir);close(parent);return 0;
fail:
	if(dir>=0)close(dir);
	if(parent>=0)close(parent);
	return -1;
}

static int app_data_rollback(const pkgd_transaction*transaction){
	char data_path[PKGD_PATH_MAX];int parent=-1,dir=-1,result=0,saved=0;
	if(!transaction->data_root_created&&!transaction->data_files_created&&
	   !transaction->data_cache_created)return 0;
	STAGE("rollback-data-open-parent");
	if((parent=ensure_data_root())<0)
		return errno==ENOENT?0:-1;
	if(transaction->data_root_created){
		STAGE("rollback-data-remove-root");
		if(!transaction->data_root_identity_valid){errno=EACCES;result=-1;}
		else result=clear_tree_at(parent,PKGD_DATA,transaction->data_id,true,
			transaction->data_uid,transaction->data_root_dev,transaction->data_root_ino);
	}
	else if((dir=openat(parent,transaction->data_id,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)
		result=errno==ENOENT?0:-1;
	else if(data_dir_verify(dir,transaction->data_uid)<0||!transaction->data_root_identity_valid)
		{errno=EACCES;result=-1;}
	else{
		STAGE("rollback-data-check-root");
		struct stat root;
		if(fstat(dir,&root)<0||root.st_dev!=transaction->data_root_dev||root.st_ino!=transaction->data_root_ino)
			{errno=EACCES;result=-1;}
	}
	if(result==0&&dir>=0){
		/* The root fd above is the identity anchor for child cleanup. */
		if(format(data_path,sizeof(data_path),"%s/%s",PKGD_DATA,transaction->data_id)<0)result=-1;
		if(result==0&&transaction->data_files_created&&
		   clear_tree_at(dir,data_path,"files",true,transaction->data_uid,0,0)<0&&errno!=ENOENT)result=-1;
		if(!result&&transaction->data_cache_created&&
		   clear_tree_at(dir,data_path,"cache",true,transaction->data_uid,0,0)<0&&errno!=ENOENT)result=-1;
	}
	saved=errno;
	if(dir>=0)close(dir);
	close(parent);
	if(result<0)errno=saved;
	return result;
}

static int store_ready(void){
	int fd=ensure_store();
	if(fd<0)return -1;
	if(close(fd)<0)return -1;
	fd=ensure_data_root();
	if(fd<0)return -1;
	return close(fd);
}

static const char*json_string(const cJSON*object,const char*key){
	const cJSON*value=cJSON_GetObjectItem(object,key);
	return cJSON_IsString(value)?cJSON_GetStringValue(value):NULL;
}

static int copy_json_string(const cJSON*object,const char*key,char*out,size_t size,bool required){
	const char*value=json_string(object,key);
	if(!value)return required?-1:0;
	if(strlen(value)>=size)return -1;
	strcpy(out,value);return 0;
}

static bool json_int(const cJSON*object,const char*key,int64_t minimum,int64_t maximum,int64_t*out){
	const cJSON*value=cJSON_GetObjectItem(object,key);double number;
	if(!cJSON_IsNumber(value))return false;
	number=cJSON_GetNumberValue(value);
	if(number<(double)minimum||number>(double)maximum||number!=(double)(int64_t)number)return false;
	*out=(int64_t)number;return true;
}

static int json_bool_optional(const cJSON*object,const char*key,bool*out){
	const cJSON*value=cJSON_GetObjectItem(object,key);
	if(!value)return 0;
	if(!cJSON_IsBool(value))return -1;
	*out=cJSON_IsTrue(value);return 0;
}

static int json_uint64_optional(const cJSON*object,const char*key,uint64_t*out){
	const cJSON*value=cJSON_GetObjectItem(object,key);const char*text;uint64_t parsed=0;
	if(!value)return 0;
	if(cJSON_IsString(value)){
		text=cJSON_GetStringValue(value);
		if(!text||!*text)return -1;
		for(;*text;text++){
			unsigned digit;
			if(*text<'0'||*text>'9'||parsed>(UINT64_MAX-(unsigned)(*text-'0'))/10U)return -1;
			digit=(unsigned)(*text-'0');parsed=parsed*10U+digit;
		}
		*out=parsed;return 0;
	}
	int64_t number;
	if(!json_int(object,key,0,INT64_MAX,&number))return -1;
	*out=(uint64_t)number;return 0;
}

static cJSON* string_array_json(const char*base,size_t item_size,size_t count){
	cJSON*array=cJSON_CreateArray();
	if(!array)return NULL;
	for(size_t i=0;i<count;i++){
		cJSON*item=cJSON_CreateString(base+i*item_size);
		if(!item||!cJSON_AddItemToArray(array,item)){cJSON_Delete(item);cJSON_Delete(array);return NULL;}
	}
	return array;
}

static bool add_string_array(cJSON*object,const char*key,const char*base,size_t item_size,size_t count){
	cJSON*array=string_array_json(base,item_size,count);
	if(!array||!cJSON_AddItemToObject(object,key,array)){cJSON_Delete(array);return false;}
	return true;
}

static cJSON* filters_json(const char*text){
	return text&&text[0]?cJSON_Parse(text):NULL;
}

static cJSON* activity_json(const pkgd_activity*activity){
	cJSON*item=cJSON_CreateObject(),*entry=cJSON_CreateObject(),*window=NULL;
	if(!item||!entry||!cJSON_AddStringToObject(item,"id",activity->id)||
	   !cJSON_AddBoolToObject(item,"exported",activity->exported))goto fail;
	if(activity->permission[0]){
		if(!cJSON_AddStringToObject(item,"permission",activity->permission))goto fail;
	}else if(!cJSON_AddNullToObject(item,"permission"))goto fail;
	if(!cJSON_AddStringToObject(entry,"view",activity->view))goto fail;
	if(activity->css[0]&&!cJSON_AddStringToObject(entry,"css",activity->css))goto fail;
	if(activity->script[0]&&!cJSON_AddStringToObject(entry,"script",activity->script))goto fail;
	if(!cJSON_AddItemToObject(item,"entry",entry))goto fail;
	entry=NULL;
	if(!cJSON_AddStringToObject(item,"launchMode",activity->launch_mode)||
	   !cJSON_AddNumberToObject(item,"stateSchema",activity->state_schema))goto fail;
	if(activity->launch_argument_count){
		cJSON*arguments=cJSON_AddObjectToObject(item,"launchArguments");
		if(!arguments)goto fail;
		for(size_t i=0;i<activity->launch_argument_count;i++)
			if(!cJSON_AddStringToObject(arguments,activity->launch_arguments[i].name,
			   activity->launch_arguments[i].type))goto fail;
	}
	if(activity->supported_type_count||activity->minimum_width||activity->minimum_height||
	   activity->preferred_width||activity->preferred_height||activity->has_compatibility||
	   activity->no_keyboard_focus||activity->fullscreen){
		window=cJSON_CreateObject();
		if(!window)goto fail;
		if(activity->no_keyboard_focus&&!cJSON_AddTrueToObject(window,"noKeyboardFocus"))goto fail;
		if(activity->fullscreen&&!cJSON_AddTrueToObject(window,"fullscreen"))goto fail;
		if(activity->minimum_width||activity->minimum_height){
			cJSON*minimum=cJSON_CreateObject();
			if(!minimum||!cJSON_AddNumberToObject(minimum,"width",activity->minimum_width)||
			   !cJSON_AddNumberToObject(minimum,"height",activity->minimum_height)||
			   !cJSON_AddItemToObject(window,"minimumDp",minimum)){cJSON_Delete(minimum);goto fail;}
		}
		if(activity->preferred_width||activity->preferred_height){
			cJSON*preferred=cJSON_CreateObject();
			if(!preferred||!cJSON_AddNumberToObject(preferred,"width",activity->preferred_width)||
			   !cJSON_AddNumberToObject(preferred,"height",activity->preferred_height)||
			   !cJSON_AddItemToObject(window,"preferredDp",preferred)){cJSON_Delete(preferred);goto fail;}
		}
		if(!cJSON_AddBoolToObject(window,"resizable",activity->resizable)||
		   (activity->supported_type_count&&!add_string_array(window,"supportedTypes",
			activity->supported_types[0],sizeof(activity->supported_types[0]),activity->supported_type_count))){
			goto fail;
		}
		if(activity->has_compatibility){
			cJSON*compatibility=cJSON_CreateObject();
			if(!compatibility||!cJSON_AddStringToObject(compatibility,"policy",
			   activity->compatibility_policy)){cJSON_Delete(compatibility);goto fail;}
			if(strcmp(activity->compatibility_policy,"none")){
				cJSON*size=cJSON_CreateObject();
				if(!size||!cJSON_AddNumberToObject(size,"width",activity->compatibility_width)||
				   !cJSON_AddNumberToObject(size,"height",activity->compatibility_height)||
				   !cJSON_AddItemToObject(compatibility,"sizeDp",size)){
					cJSON_Delete(size);cJSON_Delete(compatibility);goto fail;
				}
			}
			if(!cJSON_AddItemToObject(window,"compatibility",compatibility)){
				cJSON_Delete(compatibility);goto fail;
			}
		}
		if(!cJSON_AddItemToObject(item,"window",window))goto fail;
		window=NULL;
	}
	if(activity->filters_json[0]){
		cJSON*filters=filters_json(activity->filters_json);
		if(!filters||!cJSON_AddItemToObject(item,"filters",filters)){cJSON_Delete(filters);goto fail;}
	}
	if(activity->desktop_entry[0]&&!cJSON_AddStringToObject(item,"desktopEntry",activity->desktop_entry))goto fail;
	return item;
fail:
	cJSON_Delete(window);cJSON_Delete(entry);cJSON_Delete(item);return NULL;
}

#ifdef PKGD_TEST
/* What the index keeps of an activity's window. */
int pkgd_test_window_record(const pkgd_activity*activity,char*text,size_t size){
	cJSON*item=activity_json(activity);
	char*json=item?cJSON_PrintUnformatted(cJSON_GetObjectItem(item,"window")):NULL;
	int result=json&&strlen(json)<size?0:-1;
	if(!result)strcpy(text,json);
	free(json);
	cJSON_Delete(item);
	return result;
}

/* The same of the options it may be launched with. */
int pkgd_test_launch_record(const pkgd_activity*activity,char*text,size_t size){
	cJSON*item=activity_json(activity);
	char*json=item?cJSON_PrintUnformatted(cJSON_GetObjectItem(item,"launchArguments")):NULL;
	int result=json&&strlen(json)<size?0:-1;
	if(!result)strcpy(text,json);
	free(json);
	cJSON_Delete(item);
	return result;
}
#endif

static cJSON* service_json(const pkgd_service_entry*service){
	cJSON*item=cJSON_CreateObject();
	if(!item||!cJSON_AddStringToObject(item,"id",service->id)||
	   !cJSON_AddStringToObject(item,"entry",service->entry)||
	   !cJSON_AddBoolToObject(item,"exported",service->exported))goto fail;
	if(service->permission[0]){
		if(!cJSON_AddStringToObject(item,"permission",service->permission))goto fail;
	}else if(!cJSON_AddNullToObject(item,"permission"))goto fail;
	if(!cJSON_AddStringToObject(item,"activation",service->activation)||
	   !cJSON_AddNumberToObject(item,"idleMs",service->idle_ms))goto fail;
	return item;
fail:
	cJSON_Delete(item);return NULL;
}

static cJSON* receiver_json(const pkgd_receiver*receiver){
	cJSON*item=cJSON_CreateObject(),*filters=NULL;
	if(!item||!cJSON_AddStringToObject(item,"name",receiver->name))goto fail;
	if(receiver->script[0]){
		if(!cJSON_AddStringToObject(item,"script",receiver->script))goto fail;
	}else if(!cJSON_AddStringToObject(item,"entry",receiver->entry))goto fail;
	if(!cJSON_AddBoolToObject(item,"exported",receiver->exported))goto fail;
	if(receiver->permission[0]){
		if(!cJSON_AddStringToObject(item,"permission",receiver->permission))goto fail;
	}else if(!cJSON_AddNullToObject(item,"permission"))goto fail;
	if(!cJSON_AddNumberToObject(item,"priority",receiver->priority))goto fail;
	filters=filters_json(receiver->filters_json);
	if(!filters||!cJSON_AddItemToObject(item,"filters",filters)){cJSON_Delete(filters);goto fail;}
	return item;
fail:
	cJSON_Delete(filters);cJSON_Delete(item);return NULL;
}

static cJSON* manifest_json(const pkgd_manifest*manifest){
	cJSON*root=cJSON_CreateObject(),*version,*array,*object;
	if(!root||!cJSON_AddNumberToObject(root,"schema",manifest->version)||
	   !cJSON_AddStringToObject(root,"id",manifest->id))goto fail;
	version=cJSON_CreateObject();
	if(!version||!cJSON_AddNumberToObject(version,"code",manifest->code)||
	   (manifest->version_text[0]&&!cJSON_AddStringToObject(version,"name",manifest->version_text))||
	   !cJSON_AddItemToObject(root,"version",version)){cJSON_Delete(version);goto fail;}
	if(!cJSON_AddNumberToObject(root,"minimumFramework",manifest->minimum_framework))goto fail;
	if(manifest->desktop_entry[0]&&!cJSON_AddStringToObject(root,"desktopEntry",manifest->desktop_entry))goto fail;
	if(manifest->name[0]){
		object=cJSON_CreateObject();
		if(!object||!cJSON_AddStringToObject(object,"default",manifest->name)){cJSON_Delete(object);goto fail;}
		if(manifest->localized_label_count){
			cJSON*localized=cJSON_CreateObject();
			if(!localized){cJSON_Delete(object);goto fail;}
			for(size_t i=0;i<manifest->localized_label_count;i++)
				if(!cJSON_AddStringToObject(localized,manifest->localized_labels[i].locale,
				   manifest->localized_labels[i].name)){cJSON_Delete(localized);cJSON_Delete(object);goto fail;}
			if(!cJSON_AddItemToObject(object,"localized",localized)){cJSON_Delete(localized);cJSON_Delete(object);goto fail;}
		}
		if(!cJSON_AddItemToObject(root,"label",object)){cJSON_Delete(object);goto fail;}
	}
	if(manifest->icon[0]&&!cJSON_AddStringToObject(root,"icon",manifest->icon))goto fail;
	if(manifest->runtime_kind[0]){
		object=cJSON_CreateObject();
		if (!object ||
		    !cJSON_AddStringToObject(object, "kind",
					     manifest->runtime_kind) ||
		    (manifest->runtime_engine[0] &&
		     !cJSON_AddStringToObject(object, "engine",
					      manifest->runtime_engine)) ||
		    (manifest->native_lib_count &&
		     !add_string_array(object, "nativeLibs",
				       manifest->native_libs[0],
				       sizeof(manifest->native_libs[0]),
				       manifest->native_lib_count)) ||
		    !cJSON_AddItemToObject(root, "runtime", object)) {
			cJSON_Delete(object);
			goto fail;
		}
	}
	object=cJSON_CreateObject();
	if(!object||!cJSON_AddBoolToObject(object,"supportsMultiple",manifest->supports_multiple)||
	   !cJSON_AddItemToObject(root,"instances",object)){cJSON_Delete(object);goto fail;}
	if(manifest->car_supported||manifest->kiosk_entry[0]){
		cJSON*policy=cJSON_CreateObject();
		if(!policy)goto fail;
		if(manifest->car_supported){
			cJSON*car=cJSON_CreateObject();
			if(!car||!cJSON_AddBoolToObject(car,"supported",true)||
			   !add_string_array(car,"activities",manifest->car_activities[0],
				sizeof(manifest->car_activities[0]),manifest->car_activity_count)||
			   !cJSON_AddItemToObject(policy,"car",car)){cJSON_Delete(car);cJSON_Delete(policy);goto fail;}
		}
		if(manifest->kiosk_entry[0]){
			cJSON*kiosk=cJSON_CreateObject();
			if(!kiosk||!cJSON_AddStringToObject(kiosk,"entry",manifest->kiosk_entry)||
			   !cJSON_AddStringToObject(kiosk,"recoveryComponent",manifest->kiosk_recovery)||
			   !cJSON_AddItemToObject(policy,"kiosk",kiosk)){cJSON_Delete(kiosk);cJSON_Delete(policy);goto fail;}
		}
		if(!cJSON_AddItemToObject(root,"shellPolicy",policy)){cJSON_Delete(policy);goto fail;}
	}
	if(manifest->permission_use_count||manifest->permission_declare_count||
	   manifest->permission_bus_count||manifest->permission_group_count){
		object=cJSON_CreateObject();
		if(!object||!add_string_array(object,"uses",manifest->permission_uses[0],
		   sizeof(manifest->permission_uses[0]),manifest->permission_use_count)||
		   !add_string_array(object,"declares",manifest->permission_declares[0],
		   sizeof(manifest->permission_declares[0]),manifest->permission_declare_count)||
		   !add_string_array(object,"bus",manifest->permission_bus[0],
		   sizeof(manifest->permission_bus[0]),manifest->permission_bus_count)||
		   !add_string_array(object,"groups",manifest->permission_groups[0],
		   sizeof(manifest->permission_groups[0]),manifest->permission_group_count)||
		   !cJSON_AddItemToObject(root,"permissions",object)){cJSON_Delete(object);goto fail;}
	}
	for(size_t i=0;i<manifest->config_count;i++){
		const pkgd_config*config=manifest->configs+i;
		if(config->type!=PKGD_CONFIG_TZDATA)continue;
		object=cJSON_CreateObject();
		if(!object||!cJSON_AddStringToObject(object,"entry",config->entry)||
		   !cJSON_AddItemToObject(root,"tzdata",object)){cJSON_Delete(object);goto fail;}
		break;
	}
	array=cJSON_CreateArray();
	if(!array)goto fail;
	for(size_t i=0;i<manifest->activity_count;i++){
		cJSON*item=activity_json(manifest->activities+i);
		if(!item||!cJSON_AddItemToArray(array,item)){cJSON_Delete(item);cJSON_Delete(array);goto fail;}
	}
	if(!cJSON_AddItemToObject(root,"activities",array)){cJSON_Delete(array);goto fail;}
	array=cJSON_CreateArray();
	if(!array)goto fail;
	for(size_t i=0;i<manifest->service_count;i++){
		cJSON*item=service_json(manifest->services+i);
		if(!item||!cJSON_AddItemToArray(array,item)){cJSON_Delete(item);cJSON_Delete(array);goto fail;}
	}
	if(!cJSON_AddItemToObject(root,"services",array)){cJSON_Delete(array);goto fail;}
	array=cJSON_CreateArray();
	if(!array)goto fail;
	for(size_t i=0;i<manifest->receiver_count;i++){
		cJSON*item=receiver_json(manifest->receivers+i);
		if(!item||!cJSON_AddItemToArray(array,item)){cJSON_Delete(item);cJSON_Delete(array);goto fail;}
	}
	if(!cJSON_AddItemToObject(root,"receivers",array)){cJSON_Delete(array);goto fail;}
	return root;
fail:
	cJSON_Delete(root);return NULL;
}

static cJSON*record_to_json(const pkgd_record*record){
	cJSON*object=cJSON_CreateObject(),*canonical;
	const pkgd_config_type type=record->manifest.config_count?
		record->manifest.configs[0].type:PKGD_CONFIG_NONE;
	if(!object||!cJSON_AddStringToObject(object,"id",record->manifest.id)||
	   !cJSON_AddStringToObject(object,"name",record->manifest.name)||
	   !cJSON_AddStringToObject(object,"version",record->manifest.version_text)||
	   !cJSON_AddStringToObject(object,"author",record->manifest.author)||
	   !cJSON_AddStringToObject(object,"description",record->manifest.description)||
	   !cJSON_AddStringToObject(object,"url",record->manifest.url)||
	   !cJSON_AddStringToObject(object,"icon",record->manifest.icon)||
	   !cJSON_AddStringToObject(object,"sha256",record->hash)||
	   !cJSON_AddStringToObject(object,"signer",record->signer)||
	   !cJSON_AddStringToObject(object,"root",record->root)||
	   !cJSON_AddNumberToObject(object,"owner",record->owner)||
	   !cJSON_AddNumberToObject(object,"group",record->group)||
	   !cJSON_AddNumberToObject(object,"runtime",record->runtime)||
	   !cJSON_AddNumberToObject(object,"code",record->manifest.code)||
	   !cJSON_AddNumberToObject(object,"minimumFramework",record->manifest.minimum_framework)||
	   !cJSON_AddStringToObject(object,"desktopEntry",record->manifest.desktop_entry)||
	   !cJSON_AddBoolToObject(object,"supportsMultiple",record->manifest.supports_multiple)||
	   !cJSON_AddBoolToObject(object,"systemPackage",record->system_package)||
	   !cJSON_AddStringToObject(object,"type",pkgd_config_type_name(type))||
	   !cJSON_AddBoolToObject(object,"registered",record->registered))goto fail;
	canonical=manifest_json(&record->manifest);
	if(!canonical||!cJSON_AddItemToObject(object,"manifest",canonical)){
		cJSON_Delete(canonical);goto fail;
	}
	return object;
fail:
	cJSON_Delete(object);return NULL;
}

static int record_from_json(const cJSON*object,pkgd_record*record){
	const cJSON*registered,*owner,*group,*canonical;
	const cJSON*system;
	pkgd_manifest*parsed;
	char*text;
	int64_t code,owner_number=0,group_number=0,runtime;
	const char*type;
	int result=-1,listed;
	bool persisted_system=false;
	pkgd_manifest_context context={0};
	if(!cJSON_IsObject(object)||!json_int(object,"code",1,INT32_MAX,&code)||
	   copy_json_string(object,"id",record->manifest.id,sizeof(record->manifest.id),true)<0||
	   copy_json_string(object,"name",record->manifest.name,sizeof(record->manifest.name),false)<0||
	   copy_json_string(object,"version",record->manifest.version_text,sizeof(record->manifest.version_text),false)<0||
	   copy_json_string(object,"author",record->manifest.author,sizeof(record->manifest.author),false)<0||
	   copy_json_string(object,"description",record->manifest.description,sizeof(record->manifest.description),false)<0||
	   copy_json_string(object,"url",record->manifest.url,sizeof(record->manifest.url),false)<0||
	   copy_json_string(object,"icon",record->manifest.icon,sizeof(record->manifest.icon),true)<0||
	   copy_json_string(object,"sha256",record->hash,sizeof(record->hash),true)<0||
	   copy_json_string(object,"signer",record->signer,sizeof(record->signer),false)<0||
	   (record->signer[0]&&!pkgd_identifier_valid(record->signer))||
	   !json_int(object,"runtime",PKGD_APP_UID_BASE,PKGD_APP_UID_END-1,&runtime)||
	   copy_json_string(object,"root",record->root,sizeof(record->root),true)<0||
	   !root_valid(record->root)||!hash_valid(record->hash))return -1;
	registered=cJSON_GetObjectItem(object,"registered");
	if(!cJSON_IsBool(registered))return -1;
	record->registered=cJSON_IsTrue(registered);
	owner=cJSON_GetObjectItem(object,"owner");
	group=cJSON_GetObjectItem(object,"group");
	if(owner&&!json_int(object,"owner",0,UINT32_MAX,&owner_number))return -1;
	if(group&&!json_int(object,"group",0,UINT32_MAX,&group_number))return -1;
	record->owner=(uid_t)owner_number;record->group=(gid_t)group_number;
	record->runtime=(uid_t)runtime;
	system=cJSON_GetObjectItem(object,"systemPackage");
	if(system&&!cJSON_IsBool(system))return -1;
	persisted_system=cJSON_IsTrue(system);
	listed=pkgd_system_image_contains(system_image_inventory,record->hash);
	if(listed<0&&persisted_system)return -1;
	if(listed==1){
		char archive_path[PKGD_PATH_MAX],actual_hash[65];void*archive=NULL;size_t length=0;
		if(format(archive_path,sizeof(archive_path),"%s/%s/archive.zip",PKGD_STORE,record->root)<0||
		   read_small_file(archive_path,&archive,&length,PKGD_ARCHIVE_MAX)<0||
		   pkgd_archive_hash(archive,length,actual_hash)<0||strcmp(actual_hash,record->hash)){
			free(archive);errno=EKEYREJECTED;return -1;
		}
		free(archive);record->system_package=true;
	}else record->system_package=false;
	canonical=cJSON_GetObjectItem(object,"manifest");
	if(!(parsed=calloc(1,sizeof(*parsed))))return -1;
	text=NULL;errno=EINVAL;
	if(!cJSON_IsObject(canonical)||!(text=cJSON_PrintUnformatted(canonical)))goto done;
	context = (pkgd_manifest_context) {
		.signer = record->signer,
		.permission_table = permission_table_path(),
		.privapp_permissions = privapp_permissions_path(),
		.permission_groups = permission_groups_path(),
		.system_package = record->system_package,
	};
	if (pkgd_manifest_parse_context(parsed, text, strlen(text), &context) < 0 ||
	    strcmp(parsed->id, record->manifest.id) ||
	    parsed->code != code || pkgd_manifest_validate_paths(parsed) < 0)
		goto done;
	type=json_string(object,"type");
	if(!parsed->config_count&&type){
		pkgd_config*config=&parsed->configs[0];
		if(!strcmp(type,"icon-theme"))config->type=PKGD_CONFIG_ICON_THEME;
		else if(!strcmp(type,"theme"))config->type=PKGD_CONFIG_THEME;
		else if(strcmp(type,"none"))goto done;
		if(config->type!=PKGD_CONFIG_NONE){
			if(!parsed->icon[0]||strlen(parsed->icon)>=sizeof(config->entry))goto done;
			strcpy(config->entry,parsed->icon);
			parsed->config_count=1;
		}
	}
	record->manifest=*parsed;result=0;
done:
	/* One manifest the parser does not take is set aside, the rest of the store stays usable. */
	if(result<0&&errno!=ENOMEM){
		record->manifest.code=(int)code;record->broken=true;result=0;
	}
	free(text);free(parsed);return result;
}

/* What goes into the index has to be taken again when it is read. */
static int record_readback(const char*json){
	cJSON*object=cJSON_Parse(json);
	pkgd_record*back=calloc(1,sizeof(*back));
	int result=-1,failure=ENOMEM;
	if(object&&back){
		if(!record_from_json(object,back)&&!back->broken)result=0;
		else failure=back->broken?EINVAL:errno?:EINVAL;
	}
#ifdef PKGD_TEST
	if(test_fail_readback)test_fail_readback=false,result=-1,failure=EINVAL;
#endif
	cJSON_Delete(object);free(back);
	if(result<0)errno=failure;
	return result;
}

static int index_read(cJSON**out){
	void*data=NULL;size_t length=0;cJSON*root,*history;int64_t version,code,runtime;
	*out=NULL;
	/* Every use of a package starts here, so nothing installs, starts or changes one. */
	if(store_unavailable){errno=EIO;return -1;}
	/*
	 * index_store publishes with write-to-temp and rename. One open/read here
	 * therefore observes either the old or the new complete index, never a
	 * partial update, so concurrent readers need no lock.
	 */
	if(read_small_file(PKGD_INDEX,&data,&length,PKGD_INDEX_MAX)<0)return errno==ENOENT?0:-1;
	errno=0;root=cJSON_ParseWithLength(data,length);
	bool exhausted=!root&&errno==ENOMEM;
	free(data);
	if(exhausted){errno=ENOMEM;return -1;}
	const cJSON*system;
	history=cJSON_GetObjectItem(root,"history");
	if(!root||!json_int(root,"version",2,2,&version)||!cJSON_IsArray(history)||
	   cJSON_GetArraySize(history)>PKGD_APP_UID_END-PKGD_APP_UID_BASE)goto invalid;
	unsigned count=0;
	for(const cJSON*item=history->child;item;item=item->next){
		const char*id=json_string(item,"id"),*signer=json_string(item,"signer");
		if(!id||!pkgd_identifier_valid(id)||!signer||strlen(signer)>64||
		   (signer[0]&&!pkgd_identifier_valid(signer))||
		   !json_int(item,"code",1,INT32_MAX,&code)||
		   ((system=cJSON_GetObjectItem(item,"system"))&&!cJSON_IsBool(system))||
		   !json_int(item,"runtime",PKGD_APP_UID_BASE,PKGD_APP_UID_END-1,&runtime)||
		   runtime!=PKGD_APP_UID_BASE+count++)goto invalid;
		for(const cJSON*before=history->child;before!=item;before=before->next)
			if(!strcmp(json_string(before,"id"),id))goto invalid;
	}
	*out=root;return 0;
invalid:
	cJSON_Delete(root);errno=EINVAL;return -1;
}

static cJSON*history_find(cJSON*root,const char*id){
	cJSON*history=cJSON_GetObjectItem(root,"history");
	for(cJSON*item=history?history->child:NULL;item;item=item->next)
		if(!strcmp(json_string(item,"id"),id))return item;
	return NULL;
}

/* Whether the ID was the image's. Its runtime ID owns data the other kind may not have. */
static bool history_system(const cJSON*item){
	return cJSON_IsTrue(cJSON_GetObjectItem(item,"system"));
}

static int history_check(pkgd_record*record,bool override){
	cJSON*root=NULL;int result=-1;
	if(index_read(&root)<0)return -1;
	cJSON*item=history_find(root,record->manifest.id);
	if(item){
		if(history_system(item)!=record->system_package){errno=EKEYREJECTED;goto done;}
		if(!override&&(strcmp(json_string(item,"signer"),record->signer)||
		   cJSON_GetObjectItem(item,"code")->valuedouble>record->manifest.code)){
			errno=EKEYREJECTED;goto done;
		}
		record->runtime=(uid_t)cJSON_GetObjectItem(item,"runtime")->valuedouble;
	}else{
		unsigned count=(unsigned)cJSON_GetArraySize(cJSON_GetObjectItem(root,"history"));
		if(count>=PKGD_APP_UID_END-PKGD_APP_UID_BASE){errno=ENOSPC;goto done;}
		record->runtime=PKGD_APP_UID_BASE+count;
	}
	result=0;
done:
	cJSON_Delete(root);return result;
}

struct pkgd_file_stamp {
	bool exists;
	dev_t dev;
	ino_t ino;
	off_t size;
	mode_t mode;
	uid_t uid;
	int64_t mtime_sec;
	int64_t mtime_nsec;
	int64_t ctime_sec;
	int64_t ctime_nsec;
};

struct pkgd_index_cache {
	bool valid;
	pkgd_record *records;
	struct pkgd_file_stamp *archive_stamps;
	size_t count;
	struct pkgd_file_stamp index_stamp;
	struct pkgd_file_stamp inv_stamp;
	struct pkgd_file_stamp perm_table_stamp;
	struct pkgd_file_stamp privapp_stamp;
	struct pkgd_file_stamp groups_stamp;
	char inv_path[PKGD_PATH_MAX];
	char perm_table_path[PKGD_PATH_MAX];
	char privapp_path[PKGD_PATH_MAX];
	char groups_path[PKGD_PATH_MAX];
};

static struct pkgd_index_cache pkgd_index_cache;

static void file_stamp_read(const char *path, struct pkgd_file_stamp *stamp)
{
	struct stat st;

	memset(stamp, 0, sizeof(*stamp));
	if (!path || !path[0] || lstat(path, &st) < 0)
		return;
	stamp->exists = true;
	stamp->dev = st.st_dev;
	stamp->ino = st.st_ino;
	stamp->size = st.st_size;
	stamp->mode = st.st_mode;
	stamp->uid = st.st_uid;
	stamp->mtime_sec = (int64_t)st.st_mtim.tv_sec;
	stamp->mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
	stamp->ctime_sec = (int64_t)st.st_ctim.tv_sec;
	stamp->ctime_nsec = (int64_t)st.st_ctim.tv_nsec;
}

static bool file_stamp_equal(
	const struct pkgd_file_stamp *a, const struct pkgd_file_stamp *b
)
{
	return memcmp(a, b, sizeof(*a)) == 0;
}

static bool file_stamp_matches(
	const char *path, const struct pkgd_file_stamp *saved
)
{
	struct pkgd_file_stamp cur;

	file_stamp_read(path, &cur);
	return file_stamp_equal(&cur, saved);
}

static void index_cache_invalidate(void)
{
	free(pkgd_index_cache.records);
	free(pkgd_index_cache.archive_stamps);
	memset(&pkgd_index_cache, 0, sizeof(pkgd_index_cache));
}

static bool index_cache_valid(void)
{
	const char *inv = system_image_inventory ? system_image_inventory : "";
	const char *pt = permission_table_path();
	const char *pp = privapp_permissions_path();
	const char *pg = permission_groups_path();

	/* index_read() refuses without a store; what was read before must not get past it. */
	if (!pkgd_index_cache.valid || store_unavailable)
		return false;
	if (!pt)
		pt = "";
	if (!pp)
		pp = "";
	if (!pg)
		pg = "";
	if (strcmp(pkgd_index_cache.inv_path, inv) ||
	    strcmp(pkgd_index_cache.perm_table_path, pt) ||
	    strcmp(pkgd_index_cache.privapp_path, pp) ||
	    strcmp(pkgd_index_cache.groups_path, pg))
		return false;
	if (!file_stamp_matches(PKGD_INDEX, &pkgd_index_cache.index_stamp) ||
	    !file_stamp_matches(inv, &pkgd_index_cache.inv_stamp) ||
	    !file_stamp_matches(pt, &pkgd_index_cache.perm_table_stamp) ||
	    !file_stamp_matches(pp, &pkgd_index_cache.privapp_stamp) ||
	    !file_stamp_matches(pg, &pkgd_index_cache.groups_stamp))
		return false;
	for (size_t i = 0; i < pkgd_index_cache.count; i++) {
		char archive_path[PKGD_PATH_MAX];

		if (!pkgd_index_cache.records[i].system_package)
			continue;
		if (format(archive_path, sizeof(archive_path),
			   "%s/%s/archive.zip", PKGD_STORE,
			   pkgd_index_cache.records[i].root) < 0 ||
		    !file_stamp_matches(archive_path,
					&pkgd_index_cache.archive_stamps[i]))
			return false;
	}
	return true;
}

static void index_cache_store(const pkgd_record *records, size_t count)
{
	pkgd_record *copy = NULL;
	struct pkgd_file_stamp *stamps = NULL;
	const char *inv = system_image_inventory ? system_image_inventory : "";
	const char *pt = permission_table_path();
	const char *pp = privapp_permissions_path();
	const char *pg = permission_groups_path();

	index_cache_invalidate();
	if (count) {
		copy = malloc(count * sizeof(*copy));
		stamps = calloc(count, sizeof(*stamps));
		if (!copy || !stamps) {
			free(copy);
			free(stamps);
			return;
		}
		memcpy(copy, records, count * sizeof(*copy));
		for (size_t i = 0; i < count; i++) {
			char archive_path[PKGD_PATH_MAX];

			if (!copy[i].system_package)
				continue;
			if (format(archive_path, sizeof(archive_path),
				   "%s/%s/archive.zip", PKGD_STORE,
				   copy[i].root) == 0)
				file_stamp_read(archive_path, &stamps[i]);
		}
	}
	pkgd_index_cache.records = copy;
	pkgd_index_cache.archive_stamps = stamps;
	pkgd_index_cache.count = count;
	strlcpy(pkgd_index_cache.inv_path, inv,
		sizeof(pkgd_index_cache.inv_path));
	strlcpy(pkgd_index_cache.perm_table_path, pt ? pt : "",
		sizeof(pkgd_index_cache.perm_table_path));
	strlcpy(pkgd_index_cache.privapp_path, pp ? pp : "",
		sizeof(pkgd_index_cache.privapp_path));
	strlcpy(pkgd_index_cache.groups_path, pg ? pg : "",
		sizeof(pkgd_index_cache.groups_path));
	file_stamp_read(PKGD_INDEX, &pkgd_index_cache.index_stamp);
	file_stamp_read(inv, &pkgd_index_cache.inv_stamp);
	file_stamp_read(pt, &pkgd_index_cache.perm_table_stamp);
	file_stamp_read(pp, &pkgd_index_cache.privapp_stamp);
	file_stamp_read(pg, &pkgd_index_cache.groups_stamp);
	pkgd_index_cache.valid = true;
}

#ifdef PKGD_TEST
/* The records to load instead of the stored ones. */
static const pkgd_record*test_index;
static size_t test_index_count;
#endif

static int index_load(pkgd_record**out,size_t*count){
	cJSON*root=NULL,*packages;
	pkgd_record*records=NULL;
	*out=NULL;*count=0;
#ifdef PKGD_TEST
	if(test_index){
		if(!(records=malloc(test_index_count*sizeof(*records))))return -1;
		memcpy(records,test_index,test_index_count*sizeof(*records));
		*out=records;*count=test_index_count;
		return 0;
	}
#endif
	if (index_cache_valid()) {
		if (pkgd_index_cache.count) {
			records = malloc(pkgd_index_cache.count *
					 sizeof(*records));
			if (!records)
				return -1;
			memcpy(records, pkgd_index_cache.records,
			       pkgd_index_cache.count * sizeof(*records));
		}
		*out = records;
		*count = pkgd_index_cache.count;
		return 0;
	}
	if(index_read(&root)<0)return -1;
	if (!root) {
		index_cache_store(NULL, 0);
		return 0;
	}
	packages=cJSON_GetObjectItem(root,"packages");
	if(!cJSON_IsArray(packages)||
	   (size_t)cJSON_GetArraySize(packages)>PKGD_MAX){cJSON_Delete(root);errno=E2BIG;return -1;}
	size_t total=(size_t)cJSON_GetArraySize(packages);
	if(total&&!(records=calloc(total,sizeof(*records)))){cJSON_Delete(root);return -1;}
	index_pruned_system=false;
	for(const cJSON*item=packages->child;item;item=item->next){
		const cJSON*system=cJSON_GetObjectItem(item,"systemPackage");
		const char*hash=json_string(item,"sha256");
		if(cJSON_IsTrue(system)&&hash&&pkgd_system_image_contains(
			system_image_inventory,hash)==0){
			index_pruned_system=true;
			continue;
		}
		memset(records+*count,0,sizeof(*records));
		errno=0;
		if(record_from_json(item,records+*count)<0){
			int saved=errno==ENOMEM?ENOMEM:EINVAL;
			cJSON_Delete(root);free(records);errno=saved;return -1;
		}
		cJSON*history=history_find(root,records[*count].manifest.id);
		if(!history||strcmp(json_string(history,"signer"),records[*count].signer)||
		   cJSON_GetObjectItem(history,"runtime")->valuedouble!=records[*count].runtime||
		   cJSON_GetObjectItem(history,"code")->valuedouble<records[*count].manifest.code){
			cJSON_Delete(root);free(records);errno=EINVAL;return -1;
		}
		for(size_t i=0;i<*count;i++)
			if(!strcmp(records[i].manifest.id,records[*count].manifest.id)||
			   !strcmp(records[i].root,records[*count].root)){cJSON_Delete(root);free(records);errno=EEXIST;return -1;}
		(*count)++;
	}
	cJSON_Delete(root);
	index_cache_store(records, *count);
	*out = records;
	return 0;
}

static int index_restore(int dir,const char*path,const char*temp,const void*data,size_t length){
	int fd=-1,result=-1;
	index_cache_invalidate();
	if(unlink(temp)<0&&errno!=ENOENT)return -1;
	if(!data){
		if(unlink(path)<0&&errno!=ENOENT)return -1;
		return fsync(dir);
	}
	if((fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0444))<0||
	   write_all(fd,data,length)<0||fchmod(fd,0444)<0||fsync(fd)<0)goto done;
	if(close(fd)<0){fd=-1;goto done;}
	fd=-1;
	if(rename(temp,path)<0)goto done;
	result=fsync(dir);
done:
	if(fd>=0)close(fd);
	if(result<0)unlink(temp);
	return result;
}

/* A record that was set aside goes back exactly as it was read. */
static cJSON*record_kept(const cJSON*packages,const char*id){
	for(const cJSON*item=packages?packages->child:NULL;item;item=item->next){
		const char*name=json_string(item,"id");
		if(name&&!strcmp(name,id))return cJSON_Duplicate(item,true);
	}
	errno=ENOENT;return NULL;
}

static int history_upsert(cJSON *root, const pkgd_record *update)
{
	cJSON *item = history_find(root, update->manifest.id);
	int code = update->manifest.code;

	/* The other one's runtime ID stays reserved, as its data stays. */
	if (item && update->system_package && !history_system(item)) {
		char name[PKGD_ACTIVITY_ID_MAX];

		if (displaced_name((uid_t)cJSON_GetObjectItem(item, "runtime")->valuedouble,
				   name, sizeof(name)) < 0 ||
		    !cJSON_ReplaceItemInObject(item, "id", cJSON_CreateString(name)))
			return -1;
		item = NULL;
	}
	if (item) {
		if (cJSON_GetObjectItem(item, "code")->valuedouble > code)
			code = (int)cJSON_GetObjectItem(item, "code")->valuedouble;
		cJSON_DeleteItemFromObject(item, "code");
		cJSON_DeleteItemFromObject(item, "signer");
	} else {
		item = cJSON_CreateObject();
		if (!item)
			return -1;
		if (!cJSON_AddItemToArray(cJSON_GetObjectItem(root, "history"),
					  item)) {
			cJSON_Delete(item);
			return -1;
		}
		if (!cJSON_AddStringToObject(item, "id", update->manifest.id) ||
		    !cJSON_AddNumberToObject(item, "runtime", update->runtime) ||
		    !cJSON_AddBoolToObject(item, "system", update->system_package))
			return -1;
	}
	if (!cJSON_AddNumberToObject(item, "code", code) ||
	    !cJSON_AddStringToObject(item, "signer", update->signer))
		return -1;
	return 0;
}

static int index_store_batch(
	const pkgd_record *records, size_t count,
	const pkgd_record *const *updates, size_t update_count
)
{
	cJSON *root = NULL, *packages = cJSON_CreateArray(), *previous = NULL;
	char *text = NULL;
	char path[PKGD_PATH_MAX], temp[PKGD_PATH_MAX] = {0};
	void *old = NULL;
	size_t old_length = 0;
	bool old_exists = false, temporary = false;
	int dir = -1, fd = -1, result = -1, failure = 0;

	if (count > PKGD_MAX) {
		errno = ENOSPC;
		goto done;
	}
	if (index_read(&root) < 0)
		goto done;
	if (!root) {
		root = cJSON_CreateObject();
		if (!root || !cJSON_AddNumberToObject(root, "version", 2) ||
		    !cJSON_AddArrayToObject(root, "history"))
			goto done;
	}
	if (!root || !packages)
		goto done;
	previous = cJSON_DetachItemFromObject(root, "packages");
	if (!cJSON_AddItemToObject(root, "packages", packages))
		goto done;
	packages = NULL;
	for (size_t u = 0; u < update_count; u++) {
		if (updates[u] && history_upsert(root, updates[u]) < 0)
			goto done;
	}
	for (size_t i = 0; i < count; i++) {
		cJSON *item = records[i].broken ?
			record_kept(previous, records[i].manifest.id) :
			record_to_json(records + i);

		if (!item || !cJSON_AddItemToArray(
				cJSON_GetObjectItem(root, "packages"), item)) {
			cJSON_Delete(item);
			goto done;
		}
	}
	text = cJSON_PrintUnformatted(root);
	if (!text)
		goto done;
	if (strlen(text) > PKGD_INDEX_MAX) {
		errno = EFBIG;
		goto done;
	}
	if (index_path(path, sizeof(path)) < 0)
		goto done;
	if (read_small_file(path, &old, &old_length, PKGD_INDEX_MAX) < 0) {
		if (errno != ENOENT)
			goto done;
	} else {
		old_exists = true;
	}
	dir = ensure_store();
	if (dir < 0 || format(temp, sizeof(temp), PKGD_INDEX_TMP) < 0)
		goto done;
	if (unlink(temp) < 0 && errno != ENOENT)
		goto done;
	fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		  0444);
	if (fd < 0)
		goto done;
	temporary = true;
	if (FAULT(PKGD_FAULT_INDEX_WRITE) ||
	    write_all(fd, text, strlen(text)) < 0)
		goto done;
	if (FAULT(PKGD_FAULT_INDEX_FSYNC_FILE) || fchmod(fd, 0444) < 0 ||
	    fsync(fd) < 0)
		goto done;
	if (close(fd) < 0) {
		fd = -1;
		goto done;
	}
	fd = -1;
	if (FAULT(PKGD_FAULT_INDEX_RENAME) || rename(temp, path) < 0)
		goto done;
	index_cache_invalidate();
	temporary = false;
	if (FAULT(PKGD_FAULT_INDEX_FSYNC_DIR) || fsync(dir) < 0) {
		failure = errno ? errno : EIO;
		(void)index_restore(dir, path, temp, old_exists ? old : NULL,
				    old_length);
		errno = failure;
		goto done;
	}
	result = 0;
done:
	if (result < 0 && !failure)
		failure = errno ? errno : EIO;
	if (fd >= 0)
		close(fd);
	if (dir >= 0)
		close(dir);
	if (temporary)
		unlink(temp);
	free(old);
	free(text);
	cJSON_Delete(packages);
	cJSON_Delete(previous);
	cJSON_Delete(root);
	if (result < 0)
		errno = failure;
	return result;
}

static int index_store(
	const pkgd_record *records, size_t count, const pkgd_record *update
)
{
	return index_store_batch(records, count, update ? &update : NULL,
				 update ? 1U : 0U);
}

/* Installing, removing and stopping take a disabled record too. */
static int record_find_any(pkgd_record*records,size_t count,const char*id,pkgd_record**out){
	/* An older package index cannot shadow an ID now reserved by the image. */
	if (pkgd_builtin_find(id)) {
		errno = EROFS;
		return -1;
	}
	for(size_t i=0;i<count;i++)if(!strcmp(records[i].manifest.id,id)){*out=records+i;return 0;}
	errno=ENOENT;return -1;
}

static int record_find(pkgd_record*records,size_t count,const char*id,pkgd_record**out){
	if(record_find_any(records,count,id,out)<0)return -1;
	if((*out)->broken){errno=EBADMSG;return -1;}
	return 0;
}

static int record_path(const pkgd_record*record,const char*suffix,char*path,size_t size){
	return format(path,size,"%s/%s/%s",PKGD_STORE,record->root,suffix);
}

static int app_namespaces_reconcile(int bus){
	pkgd_record*records=NULL;ipcbus_value*list=NULL;
	size_t count=0;int result=-1,failure=0;
	if(bus<0){errno=EINVAL;return -1;}
	if(index_load(&records,&count)<0){
		if(errno==ENOENT){errno=0;result=0;goto done;}
		goto done;
	}
	for(size_t i=0;i<count;i++){
		pkgd_record*record=records+i;
		if (!record_app(record) || pkgd_builtin_find(record->manifest.id))
			continue;
		if(record->registered){
			if(app_namespace_create(bus,record->manifest.id,record->runtime,
				record->runtime)<0)goto done;
		}else if(app_namespace_remove_status(bus,record->manifest.id)<0)goto done;
	}
	if(conf_namespace_list(bus,&list)<0)goto done;
	for(size_t i=0;i<ipcbus_value_count(list);i++){
		ipcbus_value*entry=ipcbus_value_at(list,i);
		const char*name=ipcbus_value_as_string(ipcbus_value_get(entry,"name"),NULL);
		pkgd_record*record;int64_t owner=0;
		if(!name||strncmp(name,"app/",4))continue;
		if (pkgd_builtin_find(name + 4) || displaced_name_valid(name + 4))
			continue;
		/* Waits for the package that has the ID now, which may not be stored yet. */
		if(ipcbus_value_as_int(ipcbus_value_get(entry,"owner"),&owner)&&
		   owner>=PKGD_BUILTIN_UID_BASE&&owner<PKGD_BUILTIN_UID_END)continue;
		/* A disabled package keeps its settings. */
		if(record_find_any(records,count,name+4,&record)==0&&(record->broken||record_app(record)))continue;
		if(conf_namespace_delete(bus,name)<0&&errno!=ENOENT)goto done;
	}
	result=0;
done:
	failure=result<0?errno:0;
	ipcbus_value_free(list);free(records);
	if(result<0)errno=failure;
	return result;
}

static int app_namespaces_settle(int bus){
	if(!namespace_reconcile_pending)return 0;
	if(app_namespaces_reconcile(bus)<0){
		int saved=errno;
#ifdef PKGD_TEST
		namespace_reconcile_error=saved;
#endif
		if(!namespace_reconcile_reported&&!namespace_reconcile_startup)
			report_error("reconcile application namespaces",saved);
		namespace_reconcile_reported=true;errno=saved;return -1;
	}
	namespace_reconcile_pending=namespace_reconcile_reported=false;
#ifdef PKGD_TEST
	namespace_reconcile_error=0;
#endif
	return 0;
}

static void app_namespaces_kick(int bus){
	if(bus<0)return;
	namespace_reconcile_pending=true;
	(void)app_namespaces_settle(bus);
}

static int write_stage_file_opt(
	int dirfd, const char *name, const void *data, size_t length,
	mode_t mode, bool sync_file
)
{
	int fd = openat(dirfd, name,
			O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
			mode);
	int result = -1;

	if (fd < 0)
		return -1;
	if (write_all(fd, data, length) == 0 && fchmod(fd, mode) == 0 &&
	    (!sync_file || fsync(fd) == 0))
		result = 0;
	if (close(fd) < 0)
		result = -1;
	return result;
}

static int write_stage_file(
	int dirfd, const char *name, const void *data, size_t length,
	mode_t mode
)
{
	return write_stage_file_opt(dirfd, name, data, length, mode, true);
}

static int transient_name(char*name,size_t size,const char*prefix){
	char path[PKGD_PATH_MAX];struct stat st;
	for(unsigned attempt=0;attempt<100;attempt++){
		if(format(name,size,"%s%u-%u",prefix,(unsigned)getpid(),stage_number++)<0||
		   format(path,sizeof(path),"%s/%s",PKGD_STORE,name)<0)return -1;
		if(lstat(path,&st)<0)return errno==ENOENT?0:-1;
	}
	errno=EEXIST;return -1;
}

static int stage_make(const char*name,int*dirfd){
	char path[PKGD_PATH_MAX];
	if(format(path,sizeof(path),"%s/%s",PKGD_STORE,name)<0||mkdir(path,0700)<0)return -1;
	*dirfd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(*dirfd>=0)return 0;
	rmdir(path);return -1;
}

static int remove_tree_at(int dirfd){
	char buffer[4096];ssize_t length;
	while((length=getdents64(dirfd,buffer,sizeof(buffer)))>0){
		for(size_t at=0;at<(size_t)length;){
			pkgd_dir_entry*entry=(pkgd_dir_entry*)(buffer+at);
			if(!entry->record_length||at+entry->record_length>(size_t)length)return -1;
			at+=entry->record_length;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			struct stat st;
			if(fstatat(dirfd,entry->name,&st,AT_SYMLINK_NOFOLLOW)<0)return -1;
			if(S_ISDIR(st.st_mode)){
				int child=openat(dirfd,entry->name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
				if (child < 0)
					return -1;
				(void)fchmod(child, 0700);
				if (remove_tree_at(child) < 0 || close(child) < 0)
					return -1;
				if(unlinkat(dirfd,entry->name,AT_REMOVEDIR)<0)return -1;
			}else if(unlinkat(dirfd,entry->name,0)<0)return -1;
		}
	}
	return length<0?-1:0;
}

static int remove_tree_path(const char*path){
	int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC),result;
	if(fd<0)return errno==ENOENT?0:-1;
	result=remove_tree_at(fd);close(fd);
	if(result<0)return -1;
	return rmdir(path);
}

static int unmount_root_name(const char*root){
	char path[PKGD_PATH_MAX];
	if(format(path,sizeof(path),"%s/%s/zipfs",PKGD_STORE,root)<0)return -1;
	if(umount(path)<0&&errno!=ENOENT&&errno!=EINVAL)return -1;
	return 0;
}

static int unmount_root(const pkgd_record*record){
	return unmount_root_name(record->root);
}

static int mount_root_name(const char*root){
	char archive[PKGD_PATH_MAX],target[PKGD_PATH_MAX],url[PKGD_PATH_MAX+16];
	if(format(archive,sizeof(archive),"%s/%s/archive.zip",PKGD_STORE,root)<0||
	   format(target,sizeof(target),"%s/%s/zipfs",PKGD_STORE,root)<0||
	   format(url,sizeof(url),"pkgzip://[%s]",archive)<0)return -1;
	if(mkdir(target,0555)<0&&errno!=EEXIST)return -1;
	return mount(url,target,"pkgzip",MS_RDONLY|MS_NODEV|MS_NOSUID,NULL);
}

static int mount_root(const pkgd_record*record){
	return mount_root_name(record->root);
}

static int tzdata_parent(void){
	struct stat st;int fd;
	if((fd=ensure_store())<0)return -1;
	if(close(fd)<0)return -1;
	if(mkdir(TZDATA_DIR,0755)<0&&errno!=EEXIST)return -1;
	if((fd=open(TZDATA_DIR,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	if(fstat(fd,&st)<0||st.st_uid||(st.st_mode&022)){close(fd);errno=EACCES;return -1;}
	return fd;
}

static int tzdata_copy_path(const pkgd_record*record,char*path,size_t size){
	return format(path,size,"%s/%s",TZDATA_DIR,record->root);
}

static int tzdata_source_path(const pkgd_record*record,char*path,size_t size){
	return format(path,size,"%s/%s/archive.zip",PKGD_STORE,record->root);
}

static bool tzdata_copy_ready(const char*path){
	struct stat st;int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	bool ready=fd>=0&&fstat(fd,&st)==0&&S_ISDIR(st.st_mode)&&!st.st_uid&&!(st.st_mode&022);
	if(fd>=0)close(fd);
	return ready;
}

static int tzdata_copy_record(const pkgd_record*record,const char*copy,
	const void*data,size_t length)
{
	const pkgd_config*config=record_tzdata(record);
	char temp[PKGD_PATH_MAX];
	int parent=-1,dirfd=-1,result=-1,failure=0;
	if(!config){errno=EINVAL;return -1;}
	if(format(temp,sizeof(temp),"%s/.copy-%u",TZDATA_DIR,(unsigned)getpid())<0)return -1;
	(void)remove_tree_path(temp);
	if(remove_tree_path(copy)<0)return -1;
	if(mkdir(temp,0755)<0)return -1;
	if((dirfd=open(temp,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto done;
	if(pkgd_archive_extract(data,length,config->entry,dirfd)<0)goto done;
	if(fchmod(dirfd,0555)<0||fsync(dirfd)<0)goto done;
	if(close(dirfd)<0){dirfd=-1;goto done;}
	dirfd=-1;
	if(rename(temp,copy)<0)goto done;
	if((parent=tzdata_parent())<0)goto done;
	if(fsync(parent)<0)goto done;
	result=0;
done:
	if(result<0&&!failure)failure=errno?errno:EIO;
	if(parent>=0)close(parent);
	if(dirfd>=0)close(dirfd);
	if(result<0){remove_tree_path(temp);errno=failure;}
	return result;
}

static void tzdata_cleanup(const pkgd_record*record){
	char buffer[4096],path[PKGD_PATH_MAX];ssize_t length;
	int fd=open(TZDATA_DIR,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0)return;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0)
		for(size_t at=0;at<(size_t)length;){
			pkgd_dir_entry*entry=(pkgd_dir_entry*)(buffer+at);
			bool stale;
			if(!entry->record_length||at+entry->record_length>(size_t)length)goto done;
			at+=entry->record_length;
			if(!strncmp(entry->name,"zoneinfo.tmp.",13)){
				if(format(path,sizeof(path),"%s/%s",TZDATA_DIR,entry->name)>=0)unlink(path);
				continue;
			}
			stale=!strncmp(entry->name,".copy-",6)||
				(!strncmp(entry->name,"pkg-",4)&&
				 (!record||strcmp(entry->name,record->root)));
			if(!stale||format(path,sizeof(path),"%s/%s",TZDATA_DIR,entry->name)<0)
				continue;
			(void)remove_tree_path(path);
		}
done:
	close(fd);
}

static int tzdata_publish(const pkgd_record*record){
	char target[PKGD_PATH_MAX],temp[PKGD_PATH_MAX];
	int dir=-1,result=-1,failure=0;
	if((dir=tzdata_parent())<0)return -1;
	if(record){
		if(tzdata_copy_path(record,target,sizeof(target))<0||format(temp,sizeof(temp),
		   "%s.tmp.%u",TZDATA_OVERLAY,(unsigned)getpid())<0)goto done;
		(void)unlink(temp);
		if(symlink(target,temp)<0){failure=errno;goto done;}
		if(rename(temp,TZDATA_OVERLAY)<0){failure=errno;unlink(temp);goto done;}
	}else if(unlink(TZDATA_OVERLAY)<0&&errno!=ENOENT){failure=errno;goto done;}
	result=fsync(dir);
done:
	if(result<0&&!failure)failure=errno?errno:EIO;
	if(dir>=0)close(dir);
	if(result<0)errno=failure;
	return result;
}

static int tzdata_reconcile(int bus){
	pkgd_record*records=NULL;const pkgd_record*record=NULL;
	char archive[PKGD_PATH_MAX],copy[PKGD_PATH_MAX],hash[65],signer[65];
	pkgd_manifest*verified=NULL;void*data=NULL;size_t length=0,count=0;
	int policy=policy_bus(bus),result=-1,failure=0;
	if(index_load(&records,&count)<0){
		if(errno!=ENOENT)goto done;
		count=0;
	}
	for(size_t i=0;i<count;i++)if(record_tzdata(records+i)){record=records+i;break;}
	if(record){
		const pkgd_config*config=record_tzdata(record),*checked;
		if(!config||tzdata_source_path(record,archive,sizeof(archive))<0)goto done;
		if(!pkgd_policy_valid(policy)){errno=EKEYREJECTED;goto done;}
		if(read_small_file(archive,&data,&length,PKGD_ARCHIVE_MAX)<0||
		   pkgd_archive_authenticate(policy,data,length,signer)<0||
		   strcmp(signer,record->signer)||
		   !(verified=calloc(1,sizeof(*verified)))||
		   pkgd_archive_validate(data,length,verified,hash)<0||
		   strcmp(hash,record->hash)||strcmp(verified->id,record->manifest.id)||
		   !(checked=manifest_tzdata(verified))||strcmp(checked->entry,config->entry)){
			errno=EKEYREJECTED;goto done;
		}
		if(tzdata_copy_path(record,copy,sizeof(copy))<0)goto done;
		if(!tzdata_copy_ready(copy)&&tzdata_copy_record(record,copy,data,length)<0)goto done;
	}
	if(tzdata_publish(record)<0)goto done;
	tzdata_cleanup(record);
	result=0;
done:
	failure=result<0?errno:0;
	free(data);free(verified);
	free(records);
	if(result<0)errno=failure;
	return result;
}

static int tzdata_settle(int bus){
	if(!tzdata_reconcile_pending)return 0;
	if(tzdata_reconcile(bus)<0){
		int saved=errno;
		if(!tzdata_reconcile_reported)report_error("reconcile time zone data",saved);
		tzdata_reconcile_reported=true;errno=saved;return -1;
	}
	tzdata_reconcile_pending=tzdata_reconcile_reported=false;
	return 0;
}

static void tzdata_kick(int bus){
	tzdata_reconcile_pending=true;
	(void)tzdata_settle(bus);
}

static void report_error(const char*step,int error){
	if(error)fprintf(stderr,"pkgd: %s: %s\n",step,strerror(error));
}

static bool transient_name_valid(const char*name,const char*prefix){
	size_t length=strlen(prefix);
	if(!name[0])return true;
	if(strncmp(name,prefix,length)||!name[length])return false;
	for(const char*p=name+length;*p;p++)if(!((*p>='0'&&*p<='9')||*p=='-'))return false;
	return true;
}

static int atomic_write(const char*path,const void*data,size_t length){
	char temp[PKGD_PATH_MAX];int dir=-1,fd=-1,result=-1,failure=0;
	if((dir=ensure_store())<0||format(temp,sizeof(temp),"%s.tmp",path)<0)goto done;
	if(unlink(temp)<0&&errno!=ENOENT)goto done;
	fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0444);
	if(fd<0||write_all(fd,data,length)<0||fchmod(fd,0444)<0||fsync(fd)<0)goto done;
	if(close(fd)<0){fd=-1;goto done;}
	fd=-1;
	if(rename(temp,path)<0)goto done;
	result=fsync(dir);
done:
	if(result<0)failure=errno?errno:EIO;
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	if(result<0)unlink(temp);
	if(result<0)errno=failure;
	return result;
}

static int transaction_write(const pkgd_transaction*transaction){
	cJSON*root=NULL;char*text=NULL;char dev[32],ino[32];int result=-1,failure=0;
	if(snprintf(dev,sizeof(dev),"%llu",(unsigned long long)(transaction->data_root_identity_valid?transaction->data_root_dev:0))>=
	   (int)sizeof(dev)||snprintf(ino,sizeof(ino),"%llu",(unsigned long long)(transaction->data_root_identity_valid?transaction->data_root_ino:0))>=
	   (int)sizeof(ino)){errno=EOVERFLOW;return -1;}
	if(!(root=cJSON_CreateObject())||
	   !cJSON_AddNumberToObject(root,"version",1)||
	   !cJSON_AddStringToObject(root,"operation",transaction->kind==PKGD_TRANSACTION_INSTALL?"install":"remove")||
	   !cJSON_AddBoolToObject(root,"committed",transaction->committed)||
	   !cJSON_AddStringToObject(root,"root",transaction->root)||
	   !cJSON_AddStringToObject(root,"old_root",transaction->old_root)||
	   !cJSON_AddStringToObject(root,"stage",transaction->stage)||
	   !cJSON_AddStringToObject(root,"trash",transaction->trash)||
	   !cJSON_AddStringToObject(root,"data_id",transaction->data_id)||
	   !cJSON_AddNumberToObject(root,"data_uid",transaction->data_uid)||
	   !cJSON_AddBoolToObject(root,"data_root_existing",transaction->data_root_existing)||
	   !cJSON_AddBoolToObject(root,"data_files_existing",transaction->data_files_existing)||
	   !cJSON_AddBoolToObject(root,"data_cache_existing",transaction->data_cache_existing)||
	   !cJSON_AddBoolToObject(root,"data_root_created",transaction->data_root_created)||
	   !cJSON_AddBoolToObject(root,"data_root_create_started",transaction->data_root_create_started)||
	   !cJSON_AddBoolToObject(root,"data_files_created",transaction->data_files_created)||
	   !cJSON_AddBoolToObject(root,"data_cache_created",transaction->data_cache_created)||
	   !cJSON_AddBoolToObject(root,"data_remove_done",transaction->data_remove_done)||
	   !cJSON_AddBoolToObject(root,"data_root_identity",transaction->data_root_identity_valid)||
	   !cJSON_AddStringToObject(root,"data_root_dev",dev)||
	   !cJSON_AddStringToObject(root,"data_root_ino",ino)||
	   !cJSON_AddBoolToObject(root,"old_index",transaction->old_index)||
	   !(text=cJSON_PrintUnformatted(root)))goto done;
	result=atomic_write(PKGD_TXN,text,strlen(text));
done:
	if(result<0)failure=errno?errno:EIO;
	free(text);cJSON_Delete(root);
	if(result<0)errno=failure;
	return result;
}

static int transaction_begin(pkgd_transaction*transaction){
	void*old=NULL;size_t length=0;bool exists=false;int result=-1,failure=0;
	if(access(PKGD_TXN,F_OK)==0){errno=EBUSY;return -1;}
	if(read_small_file(PKGD_INDEX,&old,&length,PKGD_INDEX_MAX)<0){
		if(errno!=ENOENT)return -1;
	}else exists=true;
	transaction->committed=false;transaction->old_index=exists;
	if(exists){
		if(atomic_write(PKGD_TXN_INDEX,old,length)<0)goto done;
	}else if(unlink(PKGD_TXN_INDEX)<0&&errno!=ENOENT)goto done;
	result=transaction_write(transaction);
done:
	if(result<0){
		failure=errno?errno:EIO;
		unlink(PKGD_TXN);unlink(PKGD_TXN_INDEX);
		errno=failure;
	}
	free(old);return result;
}

static int transaction_mark_committed(pkgd_transaction*transaction){
	transaction->committed=true;
	if(transaction_write(transaction)<0){
		transaction->committed=false;return -1;
	}
	return 0;
}

static int transaction_finish(void){
	int dir=-1,result=-1,failure=0;
	if(FAULT(PKGD_FAULT_RECOVER_FINISH)){errno=EIO;return -1;}
	if((dir=ensure_store())<0)return -1;
	if(unlink(PKGD_TXN_TMP)<0&&errno!=ENOENT)goto done;
	if(unlink(PKGD_TXN_INDEX_TMP)<0&&errno!=ENOENT)goto done;
	if(unlink(PKGD_INDEX_TMP)<0&&errno!=ENOENT)goto done;
	if(unlink(PKGD_TXN)<0&&errno!=ENOENT)goto done;
	if(fsync(dir)<0)goto done;
	if(unlink(PKGD_TXN_INDEX)<0&&errno!=ENOENT)goto done;
	result=fsync(dir);
done:
	if(result<0)failure=errno?errno:EIO;
	close(dir);if(result<0)errno=failure;return result;
}

static int transaction_load(pkgd_transaction*transaction,void**old,size_t*old_length){
	const cJSON*committed,*old_index,*version;char*data=NULL;size_t length=0;cJSON*root=NULL;
	int64_t data_uid;uint64_t data_root_dev=0,data_root_ino=0;bool identity=false;
	const char*operation;int result=-1,failure=0;
	memset(transaction,0,sizeof(*transaction));*old=NULL;*old_length=0;
	if(read_small_file(PKGD_TXN,(void**)&data,&length,PKGD_TXN_MAX)<0)
		return errno==ENOENT?0:-1;
	errno=0;
	if(!(root=cJSON_ParseWithLength(data,length))){if(errno!=ENOMEM)errno=EINVAL;goto done;}
	version=cJSON_GetObjectItem(root,"version");committed=cJSON_GetObjectItem(root,"committed");
	old_index=cJSON_GetObjectItem(root,"old_index");
	operation=json_string(root,"operation");
	if(!cJSON_IsNumber(version)||cJSON_GetNumberValue(version)!=1||!cJSON_IsBool(committed)||
	   !cJSON_IsBool(old_index)||!operation)goto invalid;
	if(!strcmp(operation,"install"))transaction->kind=PKGD_TRANSACTION_INSTALL;
	else if(!strcmp(operation,"remove"))transaction->kind=PKGD_TRANSACTION_REMOVE;
	else goto invalid;
	transaction->committed=cJSON_IsTrue(committed);transaction->old_index=cJSON_IsTrue(old_index);
	if(copy_json_string(root,"root",transaction->root,sizeof(transaction->root),true)<0||
	   copy_json_string(root,"old_root",transaction->old_root,sizeof(transaction->old_root),false)<0||
	   copy_json_string(root,"stage",transaction->stage,sizeof(transaction->stage),false)<0||
	   copy_json_string(root,"trash",transaction->trash,sizeof(transaction->trash),false)<0||
	   !root_valid(transaction->root)||
	   (transaction->old_root[0]&&!root_valid(transaction->old_root))||
	   !transient_name_valid(transaction->stage,".stage-")||
	   !transient_name_valid(transaction->trash,".trash-"))goto invalid;
	if(copy_json_string(root,"data_id",transaction->data_id,sizeof(transaction->data_id),false)<0||
	   (transaction->data_id[0]&&!pkgd_identifier_valid(transaction->data_id)))goto invalid;
	if(transaction->data_id[0]){
		if(!json_int(root,"data_uid",PKGD_APP_UID_BASE,PKGD_APP_UID_END-1,&data_uid))goto invalid;
		transaction->data_uid=(uid_t)data_uid;
	}
	if(json_bool_optional(root,"data_root_existing",&transaction->data_root_existing)<0||
	   json_bool_optional(root,"data_files_existing",&transaction->data_files_existing)<0||
	   json_bool_optional(root,"data_cache_existing",&transaction->data_cache_existing)<0||
	   json_bool_optional(root,"data_root_created",&transaction->data_root_created)<0||
	   json_bool_optional(root,"data_root_create_started",&transaction->data_root_create_started)<0||
	   json_bool_optional(root,"data_files_created",&transaction->data_files_created)<0||
	   json_bool_optional(root,"data_cache_created",&transaction->data_cache_created)<0||
	   json_bool_optional(root,"data_remove_done",&transaction->data_remove_done)<0||
	   json_bool_optional(root,"data_root_identity",&identity)<0||
	   json_uint64_optional(root,"data_root_dev",&data_root_dev)<0||
	   json_uint64_optional(root,"data_root_ino",&data_root_ino)<0)goto invalid;
	transaction->data_root_dev=data_root_dev;
	transaction->data_root_ino=data_root_ino;
	transaction->data_root_identity_valid=identity||(data_root_dev&&data_root_ino);
	if(transaction->data_root_identity_valid&&(!data_root_dev||!data_root_ino))goto invalid;
	/* A device number only lasts one boot: the inode is what names the directory. */
	struct stat apps;
	if(transaction->data_root_identity_valid&&!stat(PKGD_DATA,&apps))transaction->data_root_dev=apps.st_dev;
	if(transaction->kind==PKGD_TRANSACTION_INSTALL){
		if(!transaction->stage[0]||(transaction->old_root[0]&&!transaction->trash[0]))goto invalid;
	}else if(strcmp(transaction->root,transaction->old_root)||
		 transaction->stage[0]||!transaction->trash[0])goto invalid;
	if(transaction->old_index&&read_small_file(PKGD_TXN_INDEX,old,old_length,PKGD_INDEX_MAX)<0)
		goto done;
	result=1;
	goto done;
invalid:
	errno=EINVAL;
done:
	if(result<0)failure=errno?errno:EIO;
	free(data);cJSON_Delete(root);
	if(result<0)errno=failure;
	return result;
}

static int data_child_present(int parent,const char*name,uid_t uid,bool*present){
	int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0){if(errno==ENOENT){*present=false;return 0;}return -1;}
	if(data_dir_verify(fd,uid)<0){close(fd);return -1;}
	close(fd);*present=true;return 0;
}

static int data_dir_recover(int fd,uid_t uid,dev_t device,bool allow_prechown){
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISDIR(st.st_mode)||st.st_dev!=device){errno=EACCES;return -1;}
	if(st.st_uid==uid&&st.st_gid==uid&&(st.st_mode&07777)==0700)return 0;
	if(!allow_prechown||st.st_uid||st.st_gid||(st.st_mode&07777)!=0700){errno=EACCES;return -1;}
	if(fchown(fd,uid,uid)<0||fchmod(fd,0700)<0||data_dir_verify(fd,uid)<0){errno=EACCES;return -1;}
	return 0;
}

static int data_child_recover(int parent,const char*name,uid_t uid,dev_t device,
	bool allow_prechown,bool*present){
	int fd;
	STAGE("recover-data-child-open");
	fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0){if(errno==ENOENT){*present=false;return 0;}return -1;}
	STAGE("recover-data-child-owner");
	if(data_dir_recover(fd,uid,device,allow_prechown)<0){close(fd);return -1;}
	close(fd);*present=true;return 0;
}

static int transaction_data_refresh(pkgd_transaction*transaction){
	int parent=-1,dir=-1,result=-1;
	bool present,changed=false,root_prechown;
	struct stat root,parent_stat;
	if(!transaction->data_id[0]||transaction->kind!=PKGD_TRANSACTION_INSTALL)return 0;
	STAGE("recover-data-open-parent");
	if((parent=open(PKGD_DATA,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)
		return errno==ENOENT?0:-1;
	STAGE("recover-data-parent-stat");
	if(fstat(parent,&parent_stat)<0||!S_ISDIR(parent_stat.st_mode))goto done;
	STAGE("recover-data-open-root");
	dir=openat(parent,transaction->data_id,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(dir<0){if(errno==ENOENT){result=0;goto done;}goto done;}
	present=true;
	if(present&&!transaction->data_root_existing&&!transaction->data_root_created){
		transaction->data_root_created=true;changed=true;
	}
	if(fstat(dir,&root)<0)goto done;
	root_prechown=!transaction->data_root_identity_valid&&
		transaction->data_root_create_started;
	STAGE("recover-data-root-identity");
	if(transaction->data_root_identity_valid){
		if(transaction->data_root_dev!=root.st_dev||transaction->data_root_ino!=root.st_ino){
			errno=EACCES;goto done;
		}
	}else if(transaction->data_root_create_started){
		transaction->data_root_dev=root.st_dev;
		transaction->data_root_ino=root.st_ino;
		transaction->data_root_identity_valid=true;changed=true;
	}else if(transaction->data_root_created){
		errno=EACCES;goto done;
	}else{
		transaction->data_root_dev=root.st_dev;
		transaction->data_root_ino=root.st_ino;
		transaction->data_root_identity_valid=true;
		changed=true;
	}
	/* Repair only children recorded absent under this verified root identity. */
	STAGE("recover-data-files");
	if(data_child_recover(dir,"files",transaction->data_uid,root.st_dev,
		!transaction->data_files_existing&&!transaction->data_files_created,&present)<0)goto done;
	if(present&&!transaction->data_files_existing&&!transaction->data_files_created){
		transaction->data_files_created=true;changed=true;
	}
	STAGE("recover-data-cache");
	if(data_child_recover(dir,"cache",transaction->data_uid,root.st_dev,
		!transaction->data_cache_existing&&!transaction->data_cache_created,&present)<0)goto done;
	if(present&&!transaction->data_cache_existing&&!transaction->data_cache_created){
		transaction->data_cache_created=true;changed=true;
	}
	STAGE("recover-data-root-owner");
	if(data_dir_recover(dir,transaction->data_uid,parent_stat.st_dev,root_prechown)<0)goto done;
	STAGE("recover-data-write-journal");
	if(changed&&transaction_write(transaction)<0)goto done;
	result=0;
done:
	if(dir>=0)close(dir);
	if(parent>=0)close(parent);
	return result;
}

static int transaction_restore_index(bool exists,const void*data,size_t length){
	char temp[PKGD_PATH_MAX];int dir=-1,result=-1,failure=0;
	if(FAULT(PKGD_FAULT_RECOVER_INDEX)){errno=EIO;return -1;}
	if((dir=ensure_store())<0||format(temp,sizeof(temp),PKGD_INDEX ".tmp")<0)goto done;
	result=index_restore(dir,PKGD_INDEX,temp,exists?data:NULL,length);
done:
	if(result<0)failure=errno?errno:EIO;
	if(dir>=0)close(dir);
	if(result<0)errno=failure;
	return result;
}

static int transaction_remove_data(pkgd_transaction*transaction,bool recovery){
	if(!transaction->data_id[0]||transaction->data_remove_done)return 0;
	if((!recovery&&FAULT(PKGD_FAULT_REMOVE_DATA))||
	   (recovery&&FAULT(PKGD_FAULT_RECOVER_DATA_REMOVE))){errno=EIO;return -1;}
	if(!recovery&&FAULT(PKGD_FAULT_REMOVE_DATA_CRASH))kill(getpid(),SIGKILL);
	if(!transaction->data_root_identity_valid){
		int parent=ensure_data_root();bool present=false;int saved=errno;
		if(parent>=0){
			int probe=data_child_present(parent,transaction->data_id,transaction->data_uid,&present);
			saved=errno;close(parent);
			if(probe<0)return -1;
			if(!present){transaction->data_remove_done=true;return transaction_write(transaction);}
		}
		errno=saved? saved:EACCES;return -1;
	}
	if(app_data_remove(transaction->data_id,transaction->data_uid,
		transaction->data_root_dev,transaction->data_root_ino)<0&&errno!=ENOENT)return -1;
#ifdef PKGD_TEST
	if(recovery)test_data_root_state("recovery-remove-after",transaction->data_id);
#endif
	transaction->data_remove_done=true;
	return transaction_write(transaction);
}

static int transaction_rollback(
	pkgd_transaction*transaction,const void*old,size_t old_length
){
	char path[PKGD_PATH_MAX],old_path[PKGD_PATH_MAX],trash_path[PKGD_PATH_MAX];
	struct stat st;bool old_exists=false,trash_exists=false;int result=-1,failure=0;
	STAGE("recover-data");
	if(!(transaction->data_root_existing&&transaction->data_files_existing&&
		transaction->data_cache_existing)&&transaction_data_refresh(transaction)<0)goto done;
	if(transaction->kind==PKGD_TRANSACTION_INSTALL&&
	   strcmp(transaction->root,transaction->old_root)){
		STAGE("recover-new");
		if(FAULT(PKGD_FAULT_RECOVER_NEW_UNMOUNT)||
		   (unmount_root_name(transaction->root)<0&&errno!=ENOENT&&errno!=EINVAL))goto done;
		if(FAULT(PKGD_FAULT_RECOVER_NEW_REMOVE)){errno=EIO;goto done;}
		if(format(path,sizeof(path),"%s/%s",PKGD_STORE,transaction->root)<0||
		   (remove_tree_path(path)<0&&errno!=ENOENT))goto done;
	}
	if(transaction->old_root[0]){
		if(format(old_path,sizeof(old_path),"%s/%s",PKGD_STORE,transaction->old_root)<0)goto done;
		int exists=lstat(old_path,&st);
		if(exists<0&&errno!=ENOENT)goto done;
		old_exists=!exists;
		if(transaction->trash[0]){
			if(format(trash_path,sizeof(trash_path),"%s/%s",PKGD_STORE,transaction->trash)<0)goto done;
			exists=lstat(trash_path,&st);
			if(exists<0&&errno!=ENOENT)goto done;
			trash_exists=!exists;
		}
		if(trash_exists){
			if(FAULT(PKGD_FAULT_RECOVER_OLD_UNMOUNT)||
			   (unmount_root_name(transaction->old_root)<0&&errno!=ENOENT&&errno!=EINVAL))goto done;
			if(FAULT(PKGD_FAULT_RECOVER_OLD_REMOVE)){errno=EIO;goto done;}
			if(remove_tree_path(old_path)<0&&errno!=ENOENT)goto done;
			if(FAULT(PKGD_FAULT_RECOVER_OLD_RENAME)){errno=EIO;goto done;}
			if(rename(trash_path,old_path)<0)goto done;
			old_exists=true;
		}
		if(!old_exists){errno=ENOENT;goto done;}
		if(FAULT(PKGD_FAULT_RECOVER_OLD_UNMOUNT)||
		   (unmount_root_name(transaction->old_root)<0&&errno!=ENOENT&&errno!=EINVAL))goto done;
		if(FAULT(PKGD_FAULT_RECOVER_OLD_MOUNT)){errno=EIO;goto done;}
		if(mount_root_name(transaction->old_root)<0)goto done;
	}
	if (transaction_restore_index(transaction->old_index, old, old_length) < 0)
		goto done;
	if(transaction->stage[0]){
		STAGE("recover-stage");
		if(FAULT(PKGD_FAULT_RECOVER_STAGE_REMOVE)){errno=EIO;goto done;}
		if(format(path,sizeof(path),"%s/%s",PKGD_STORE,transaction->stage)<0||
		   (remove_tree_path(path)<0&&errno!=ENOENT))goto done;
	}
	STAGE("recover-data-remove");
	if(app_data_rollback(transaction)<0&&errno!=ENOENT)goto done;
#ifdef PKGD_TEST
	test_data_root_state("rollback-after",transaction->data_id);
#endif
	STAGE("recover-index");
	if(transaction_restore_index(transaction->old_index,old,old_length)<0){
		report_error("restore package index",errno);goto done;
	}
	result=0;
done:
	if(result<0)failure=errno?errno:EIO;
	if(result<0)errno=failure;
	return result;
}

static int transaction_forward(pkgd_transaction*transaction){
	char path[PKGD_PATH_MAX];int result=-1,failure=0;
	if(transaction->kind==PKGD_TRANSACTION_INSTALL){
		if(FAULT(PKGD_FAULT_RECOVER_NEW_MOUNT)){errno=EIO;goto done;}
		if(mount_root_name(transaction->root)<0&&errno!=EBUSY)goto done;
	}else{
		if(FAULT(PKGD_FAULT_RECOVER_NEW_UNMOUNT)||
		   (unmount_root_name(transaction->root)<0&&errno!=ENOENT&&errno!=EINVAL))goto done;
		if(FAULT(PKGD_FAULT_RECOVER_NEW_REMOVE)){errno=EIO;goto done;}
		if(format(path,sizeof(path),"%s/%s",PKGD_STORE,transaction->root)<0||
		   (remove_tree_path(path)<0&&errno!=ENOENT))goto done;
	}
	if(transaction->trash[0]){
		if(FAULT(PKGD_FAULT_RECOVER_TRASH_REMOVE)){errno=EIO;goto done;}
		if(format(path,sizeof(path),"%s/%s",PKGD_STORE,transaction->trash)<0||
		   (remove_tree_path(path)<0&&errno!=ENOENT))goto done;
	}
	if(transaction->stage[0]){
		if(FAULT(PKGD_FAULT_RECOVER_STAGE_REMOVE)){errno=EIO;goto done;}
		if(format(path,sizeof(path),"%s/%s",PKGD_STORE,transaction->stage)<0||
		   remove_tree_path(path)<0)goto done;
	}
	if(transaction->kind==PKGD_TRANSACTION_REMOVE&&
	   transaction_remove_data(transaction,true)<0)goto done;
	result=0;
done:
	if(result<0)failure=errno?errno:EIO;
	if(result<0)errno=failure;
	return result;
}

static int transaction_recover(void){
	pkgd_transaction transaction;void*old=NULL;size_t old_length=0;
	int loaded,dir=-1,result=-1,failure=0;
	loaded=transaction_load(&transaction,&old,&old_length);
	if(loaded<0){
		failure=errno?errno:EIO;
		if(failure!=store_error)report_error("load package transaction",failure);
		goto done;
	}
	if(!loaded){
		pkgd_record*records=NULL;size_t count=0;
		/* A copy of the index left here may be the only good one. */
		if(index_load(&records,&count)<0)goto done;
		free(records);
		if((dir=open(PKGD_STORE,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0){
			result=errno==ENOENT?0:-1;
			goto done;
		}
		if(unlink(PKGD_TXN_TMP)<0&&errno!=ENOENT)goto done;
		if(unlink(PKGD_TXN_INDEX_TMP)<0&&errno!=ENOENT)goto done;
		if(unlink(PKGD_INDEX_TMP)<0&&errno!=ENOENT)goto done;
		if(unlink(PKGD_TXN_INDEX)<0&&errno!=ENOENT)goto done;
		result=fsync(dir);
		goto done;
	}
	result=transaction.committed?transaction_forward(&transaction):
		transaction_rollback(&transaction,old,old_length);
	if(result<0){
		failure=errno?errno:EIO;
		if(failure!=store_error)report_error(transaction.committed?"complete package transaction":
			"roll back package transaction",failure);
		goto done;
	}
	result=transaction_finish();
done:
	if(result<0&&!failure)failure=errno?errno:EIO;
	if(dir>=0)close(dir);
	free(old);
	if(result<0)errno=failure;
	return result;
}

static int desktop_escape(char*out,size_t size,const char*value){
	size_t used=0;
	if(!value)return -1;
	for(;*value;value++){
		const char*escape=NULL;
		switch(*value){
		case '\\':escape="\\\\";break;
		case '\n':escape="\\n";break;
		case '\r':escape="\\r";break;
		case '\t':escape="\\t";break;
		}
		if(escape){
			if(used+2U>=size)return -1;
			out[used++]=escape[0];out[used++]=escape[1];
		}else{
			if(used+1U>=size)return -1;
			out[used++]=*value;
		}
	}
	out[used]=0;return 0;
}

static int descriptor_append(char*buffer,size_t size,size_t*used,const char*format,...){
	va_list args;int length;
	if(*used>=size)return -1;
	va_start(args,format);length=vsnprintf(buffer+*used,size-*used,format,args);va_end(args);
	if(length<0||(size_t)length>=size-*used)return -1;
	*used+=(size_t)length;return 0;
}

static int descriptor_text(const pkgd_record*record,const pkgd_config*config,char**text){
	char buffer[8192],name[PKGD_LABEL_MAX*2],icon[PKGD_PATH_MAX*2];
	size_t used=0;const char*title=record->manifest.desktop.name[0]?
		record->manifest.desktop.name:record->manifest.name;
	const char *icon_src = record->manifest.desktop.icon[0] ?
		record->manifest.desktop.icon : record->manifest.icon;
	if(!title[0]||desktop_escape(name,sizeof(name),title)<0||
	   desktop_escape(icon, sizeof(icon), icon_src) < 0 ||
	   descriptor_append(buffer,sizeof(buffer),&used,"[Desktop Entry]\nType=Application\nName=%s\n",name)<0)
		return -1;
	for(size_t i=0;i<record->manifest.desktop.localized_count;i++){
		char localized[GUI_DESKTOP_ENTRY_NAME_MAX*2];
		if(desktop_escape(localized,sizeof(localized),record->manifest.desktop.localized[i].name)<0||
		   descriptor_append(buffer,sizeof(buffer),&used,"Name[%s]=%s\n",
			record->manifest.desktop.localized[i].locale,localized)<0)return -1;
	}
	if(descriptor_append(buffer,sizeof(buffer),&used,
	   "Exec=/bin/pkgd pkg launch %s %s\n",record->manifest.id,config->launcher)<0)return -1;
	if (icon[0] && descriptor_append(buffer, sizeof(buffer), &used,
					 "Icon=%s\n", icon) < 0)
		return -1;
	if (descriptor_append(buffer, sizeof(buffer), &used,
			      "MimeType=application/x-auxiliaryos-package;") < 0)
		return -1;
	for (size_t i = 0; i < record->manifest.desktop.mime_type_count; i++) {
		char mime[128];

		if (desktop_escape(mime, sizeof(mime),
				   record->manifest.desktop.mime_types[i]) < 0 ||
		    descriptor_append(buffer, sizeof(buffer), &used,
				      "%s;", mime) < 0)
			return -1;
	}
	if (descriptor_append(buffer, sizeof(buffer), &used, "\n") < 0)
		return -1;
	if(!(*text=strdup(buffer)))return -1;
	return 0;
}

static const pkgd_config*record_app(const pkgd_record*record){
	for(size_t i=0;i<record->manifest.config_count;i++)
		if(record->manifest.configs[i].type==PKGD_CONFIG_APP)return record->manifest.configs+i;
	return NULL;
}

static const pkgd_config*record_tzdata(const pkgd_record*record){
	return manifest_tzdata(&record->manifest);
}

static const pkgd_config*manifest_tzdata(const pkgd_manifest*manifest){
	for(size_t i=0;i<manifest->config_count;i++)
		if(manifest->configs[i].type==PKGD_CONFIG_TZDATA)return manifest->configs+i;
	return NULL;
}

typedef struct prompt_result{bool done;int error;int64_t choice;}prompt_result;

static void prompt_done(int bus,int handle,const ipcbus_message*msg,void*opaque){
	prompt_result*result=opaque;(void)bus;(void)handle;
	result->done=true;result->error=msg->error?msg->error:msg->status<0?-msg->status:0;
	(void)ipcbus_view_int(ipcbus_view_get(msg->value,"choice"),&result->choice);
}

static int confirm_at(int bus,const char*path,const char*action,const char*subject,unsigned timeout){
	ipcbus_writer writer;prompt_result reply={.choice=-1};int prompt;
	if(bus<0){errno=EINVAL;return -1;}
	if((prompt=ipcbus_create())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"kind");ipcbus_write_string(&writer,"confirmation");
	ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,action);
	ipcbus_write_key(&writer,"body");ipcbus_write_string(&writer,subject);
	ipcbus_write_key(&writer,"choices");ipcbus_write_array_begin(&writer);
	ipcbus_write_string(&writer,"Cancel");ipcbus_write_string(&writer,"Allow");ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,"timeout");ipcbus_write_int(&writer,timeout);
	ipcbus_write_key(&writer,"remember");ipcbus_write_bool(&writer,false);ipcbus_write_map_end(&writer);
	int result=ipcbus_call_method_async_writer(prompt,path,"Request",&writer,(int)timeout+1000,prompt_done,&reply);
	ipcbus_writer_fini(&writer);
	if(result<0){int saved=errno;ipcbus_destroy(prompt);errno=saved;return -1;}
	while(!reply.done&&!request_canceled&&!(service_stop&&*service_stop)){
		if(service_bus>=0)(void)ipcbus_poll(service_bus,0);
		if(ipcbus_poll(prompt,50)<0&&errno!=EINTR){reply.error=errno;break;}
	}
	int saved=reply.error?reply.error:request_canceled||(service_stop&&*service_stop)?ECANCELED:
		!reply.done||reply.choice!=1?EPERM:0;
	ipcbus_destroy(prompt);
	if(saved){errno=saved;return -1;}
	return 0;
}

static int confirm(int bus,const char*action,const char*subject){
	prompt_pending=true;
	int result=confirm_at(bus,"/system/portal",action,subject,PKGD_PROMPT_TIMEOUT);
	prompt_pending=false;return result;
}

static int stage_native_libs(
	int dirfd, const void *data, size_t length,
	const pkgd_manifest *manifest, bool sync_dir
)
{
	int libsfd;

	if (!manifest || !manifest->native_lib_count)
		return 0;
	if (mkdirat(dirfd, "libs", 0755) < 0)
		return -1;
	libsfd = openat(dirfd, "libs",
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (libsfd < 0)
		return -1;
	for (size_t i = 0; i < manifest->native_lib_count; i++) {
		const char *path = manifest->native_libs[i];
		const char *base = strrchr(path, '/');

		if (!base || !base[1] ||
		    pkgd_archive_extract_file(data, length, path, libsfd,
					      base + 1, 0555, true) < 0) {
			int saved = errno;

			close(libsfd);
			errno = saved;
			return -1;
		}
	}
	if (fchmod(libsfd, 0555) < 0 || (sync_dir && fsync(libsfd) < 0)) {
		int saved = errno;

		close(libsfd);
		errno = saved;
		return -1;
	}
	return close(libsfd);
}

static int install_fd(int bus,uid_t uid,gid_t gid,int fd,bool override){
	pkgd_record*records=NULL,*record=calloc(1,sizeof(*record)),*existing=NULL;
	size_t count=0,next_count,replace=0;
	void*data=NULL;size_t length=0;int dirfd=-1,result=-1,failure=0;
	bool begun=false,replacing=false,publisher_changed=false,was_tzdata=false;
	char stage_path[PKGD_PATH_MAX],root_path[PKGD_PATH_MAX],old_path[PKGD_PATH_MAX],trash[PKGD_PATH_MAX];
	char old_root[PKGD_ROOT_MAX]={0};
	char*json=NULL;char*descriptor=NULL;
	pkgd_transaction transaction={0};
	pkgd_manifest_context context={0};
	int policy=policy_bus(bus);
	if(!pkgd_installer(policy,uid)){errno=EACCES;goto done;}
	if(override&&uid){errno=EPERM;goto done;}
	if(!record){errno=ENOMEM;goto done;}
	STAGE("snapshot");
	if(snapshot_fd(fd,&data,&length)<0)goto done;
	STAGE("authenticate");
	if(pkgd_archive_authenticate(policy,data,length,record->signer)<0)goto done;
	if(pkgd_archive_hash(data,length,record->hash)<0)goto done;
	record->system_package=pkgd_system_image_contains(system_image_inventory,record->hash)==1;
	STAGE("validate");
	context=(pkgd_manifest_context){
		.signer=record->signer,.permission_table=permission_table_path(),
		.privapp_permissions=privapp_permissions_path(),
		.permission_groups=permission_groups_path(),.system_package=record->system_package,
	};
	if(pkgd_archive_validate_context(data,length,&record->manifest,record->hash,&context)<0)goto done;
	if((!strcmp(record->manifest.runtime_kind,"native")||
		record->manifest.native_lib_count)&&!record->system_package&&
		!record->signer[0]){
		errno=EKEYREJECTED;
		goto done;
	}
	if(package_desktop_policy(record)){
		errno=EPERM;
		goto done;
	}
	if(pkgd_builtin_find(record->manifest.id)||displaced_name_valid(record->manifest.id)){
		errno = EEXIST;
		goto done;
	}
	record->owner=uid;record->group=gid;
	STAGE("index-load");
	if(index_load(&records,&count)<0)goto done;
	if(record_tzdata(record))for(size_t i=0;i<count;i++)
		if(strcmp(records[i].manifest.id,record->manifest.id)&&record_tzdata(records+i)){
			errno=EBUSY;goto done;
		}
	if(record_find_any(records,count,record->manifest.id,&existing)==0){
		was_tzdata=record_tzdata(existing)!=NULL;
		if(uid&&existing->owner!=uid){errno=EACCES;goto done;}
		if(!strcmp(existing->hash,record->hash)){errno=EEXIST;goto done;}
		if(existing->owner!=uid){record->owner=existing->owner;record->group=existing->group;}
		if(!override&&existing->manifest.code==record->manifest.code){errno=EEXIST;goto done;}
		publisher_changed=strcmp(existing->signer,record->signer)!=0;
		replacing=true;replace=(size_t)(existing-records);
		strcpy(old_root,existing->root);
	}
	if(history_check(record,override)<0)goto done;
	if(format(record->root,sizeof(record->root),"pkg-%.16s",record->hash)<0){errno=EINVAL;goto done;}
	record->registered=record_app(record)!=NULL;
	next_count=replacing?count:count+1U;
	pkgd_record*grown=replacing?records:realloc(records,next_count*sizeof(*records));
	if(!grown){errno=ENOMEM;goto done;}
	records=grown;if(replacing)records[replace]=*record;else records[count]=*record;
	STAGE("prompt");
	if(uid){
		char subject[512];
		if(format(subject,sizeof(subject),"%s\nsha256 %s\ncode %d\nsigner %s",record->manifest.id,
		   record->hash,record->manifest.code,record->signer[0]?record->signer:"unsigned")<0){errno=EINVAL;goto done;}
		if(!test_auto_confirm&&confirm(bus,"Install package",subject)<0)goto done;
	}
	STAGE("stage");
	if(!request_alive())goto done;
	if(!pkgd_installer(policy,uid)){errno=EACCES;goto done;}
	if(pkgd_archive_authenticate(policy,data,length,NULL)<0)goto done;
	if(((override&&publisher_changed)||(replacing&&package_shares_uid(record->runtime)))&&
		package_stop(record->manifest.id,true)<0)goto done;
	if(store_ready()<0||transient_name(transaction.stage,sizeof(transaction.stage),".stage-")<0)
		goto done;
	transaction.kind=PKGD_TRANSACTION_INSTALL;
	strcpy(transaction.root,record->root);
	strcpy(transaction.old_root,old_root);
	strcpy(transaction.data_id,record->manifest.id);
	transaction.data_uid=record->runtime;
	if(app_uid_quiesce(record->runtime)<0)goto done;
	if(app_data_probe(&transaction)<0)goto done;
	if(old_root[0]&&transient_name(transaction.trash,sizeof(transaction.trash),".trash-")<0)
		goto done;
	if(transaction_begin(&transaction)<0)goto done;
	begun=true;
	if(FAULT(PKGD_FAULT_DATA_BEGIN_CRASH))kill(getpid(),SIGKILL);
	if(app_data_prepare(&transaction)<0)goto done;
	if(stage_make(transaction.stage,&dirfd)<0)goto done;
	STAGE("stage-write");
	if(FAULT(PKGD_FAULT_STAGE_WRITE)||write_stage_file(dirfd,"archive.zip",data,length,0444)<0||
	   mkdirat(dirfd, "zipfs", 0555) < 0 ||
	   stage_native_libs(dirfd, data, length, &record->manifest, true) < 0)
		goto done;
	cJSON*object=record_to_json(record);if(!object){errno=ENOMEM;goto done;}
	json=cJSON_PrintUnformatted(object);cJSON_Delete(object);if(!json){errno=ENOMEM;goto done;}
	if(write_stage_file(dirfd,"record.json",json,strlen(json),0444)<0)goto done;
	const pkgd_config*app=record_app(record);
	if(app){
		if(descriptor_text(record,app,&descriptor)<0||
		   write_stage_file(dirfd,"application.desktop",descriptor,strlen(descriptor),0444)<0)goto done;
	}
	STAGE("stage-sync");
	if(fchmod(dirfd,0555)<0||FAULT(PKGD_FAULT_STAGE_FSYNC)||fsync(dirfd)<0)goto done;
	close(dirfd);dirfd=-1;
	STAGE("stage-rename");
	if(format(stage_path,sizeof(stage_path),"%s/%s",PKGD_STORE,transaction.stage)<0||
	   format(root_path,sizeof(root_path),"%s/%s",PKGD_STORE,transaction.root)<0)goto done;
	if(old_root[0]&&format(old_path,sizeof(old_path),"%s/%s",PKGD_STORE,old_root)<0)goto done;
	if((!old_root[0]||strcmp(root_path,old_path))&&remove_tree_path(root_path)<0)goto done;
	if(FAULT(PKGD_FAULT_STAGE_RENAME)||rename(stage_path,root_path)<0)goto done;
	STAGE("stage-mount");
	if(FAULT(PKGD_FAULT_STAGE_MOUNT)||mount_root(record)<0)goto done;
	STAGE("read-back");
	if(record_readback(json)<0)goto done;
	STAGE("old-root");
	if(old_root[0]){
		if(unmount_root_name(old_root)<0)goto done;
		if(format(trash,sizeof(trash),"%s/%s",PKGD_STORE,transaction.trash)<0||
		   FAULT(PKGD_FAULT_OLD_RENAME)||rename(old_path,trash)<0)goto done;
	}
	STAGE("index-store");
	if(index_store(records,next_count,record)<0)goto done;
	if(transaction_mark_committed(&transaction)<0)goto done;
	STAGE("old-cleanup");
	if(old_root[0]&&(FAULT(PKGD_FAULT_OLD_REMOVE)||remove_tree_path(trash)<0))goto done;
	result=transaction_finish();
	if(!result&&service_bus>=0&&republish_grants(service_bus)<0)result=-1;
	if(!result&&record_app(record))app_namespaces_kick(bus);
	if(!result&&(record_tzdata(record)||was_tzdata))tzdata_kick(bus);
done:
	if(result<0){
		failure=errno?errno:EIO;
		if(begun){
			if(transaction_recover()<0)report_error("recover package install",errno);
			if(service_bus>=0&&republish_grants(service_bus)<0)report_error("refresh grants",errno);
		}
	}
	if(dirfd>=0)close(dirfd);
	free(descriptor);free(json);free(data);free(record);free(records);
	if(result<0)errno=failure;
	return result;
}

static void publish_removal(const char*id,int64_t generation){
	if(package_events_channel<0)return;
	ipcbus_writer event;
	ipcbus_writer_init(&event,NULL,0);
	ipcbus_write_map_begin(&event);
	ipcbus_write_key(&event,"epoch");ipcbus_write_int(&event,package_events_epoch);
	ipcbus_write_key(&event,"revision");ipcbus_write_int(&event,++package_events_revision);
	ipcbus_write_key(&event,"kind");ipcbus_write_string(&event,"package-removed");
	ipcbus_write_key(&event,"package");ipcbus_write_string(&event,id);
	ipcbus_write_key(&event,"generation");ipcbus_write_int(&event,generation);
	ipcbus_write_map_end(&event);
	(void)ipcbus_send_channel_writer(package_events_channel,&event);
	ipcbus_writer_fini(&event);
}

static int remove_id(int bus,uid_t uid,const char*id){
	pkgd_record*records=NULL,*record=NULL;size_t count=0,index=0;
	char root_path[PKGD_PATH_MAX],trash[PKGD_PATH_MAX];int result=-1,failure=0;
	int64_t generation=0;
	bool begun=false,was_tzdata=false;
	pkgd_transaction transaction={0};
	int policy=policy_bus(bus);
	if(!pkgd_installer(policy,uid)){errno=EACCES;goto done;}
	if(index_load(&records,&count)<0||record_find_any(records,count,id,&record)<0)goto done;
	was_tzdata=record_tzdata(record)!=NULL;
	if(uid&&record->owner!=uid){errno=EACCES;goto done;}
	if(uid){
		char subject[512];
		if(format(subject,sizeof(subject),"%s\nsha256 %s\nsigner %s",id,record->hash,
		   record->signer[0]?record->signer:"unsigned")<0||
		   confirm(bus,"Remove package",subject)<0)goto done;
	}
	if(store_ready()<0||transient_name(transaction.trash,sizeof(transaction.trash),".trash-")<0)
		goto done;
	if(!request_alive())goto done;
	if(!pkgd_installer(policy,uid)){errno=EACCES;goto done;}
	if(package_stop(id,true)<0)goto done;
	transaction.kind=PKGD_TRANSACTION_REMOVE;
	strcpy(transaction.root,record->root);
	strcpy(transaction.old_root,record->root);
	strcpy(transaction.data_id,record->manifest.id);
	transaction.data_uid=record->runtime;
	if(app_uid_quiesce(record->runtime)<0)goto done;
	if(app_data_probe(&transaction)<0)goto done;
	if(format(root_path,sizeof(root_path),"%s/%s",PKGD_STORE,transaction.root)<0||
	   format(trash,sizeof(trash),"%s/%s",PKGD_STORE,transaction.trash)<0)goto done;
	if(transaction_begin(&transaction)<0)goto done;
	begun=true;
	if(FAULT(PKGD_FAULT_REMOVE_UNMOUNT)||unmount_root(record)<0)goto done;
	if(FAULT(PKGD_FAULT_REMOVE_RENAME)||rename(root_path,trash)<0)goto done;
	index=(size_t)(record-records);
	generation=record->manifest.code;
	memmove(records+index,records+index+1,(count-index-1U)*sizeof(*records));
	if(index_store(records,count-1U,NULL)<0)goto done;
	if(transaction_mark_committed(&transaction)<0)goto done;
	publish_removal(id,generation);
	if(FAULT(PKGD_FAULT_REMOVE_TRASH)||remove_tree_path(trash)<0)goto done;
	if(transaction_remove_data(&transaction,false)<0)goto done;
	result=transaction_finish();
	if(!result&&service_bus>=0&&republish_grants(service_bus)<0)result=-1;
	if(!result){
		app_namespaces_kick(bus);
		if(was_tzdata)tzdata_kick(bus);
	}
done:
	if(result<0){
		failure=errno?errno:EIO;
		if(begun){
			if(transaction_recover()<0)report_error("recover package removal",errno);
			if(service_bus>=0&&republish_grants(service_bus)<0)report_error("refresh grants",errno);
		}
	}
	free(records);if(result<0)errno=failure;return result;
}

typedef struct launch_child{
	pid_t pid;
	uid_t owner;
	uid_t caller;
	/* The package's own uid, and the one the process has. */
	uid_t runtime,uid;
	uint64_t package_generation;
	char id[PKGD_ACTIVITY_ID_MAX];
	char activity[PKGD_ACTIVITY_ID_MAX];
	char mode[32];
	uint64_t instance;
	char cgroup[PKGD_PATH_MAX];
	/* Names the launch record of a delegated application, or 0. */
	uint64_t scope;
	/* Carries launch arguments to the application, or -1. */
	int args;
	/* Watches one an earlier pkgd launched, which is no child of this one. */
	int pidfd;
	bool adopted;
	/* The session of the package that launched it, which has it in a group of its own. */
	char session[24];
	/* The display it was opened on, where it stays. */
	uint32_t display;
}launch_child;

/* What a restarted pkgd needs to find an application in its launcher's group. */
typedef struct launch_record{
	uint32_t size;
	int32_t pid;
	uint64_t scope,start_ns,package_generation;
	uint32_t owner,runtime,uid,display;
	char boot[40];
	char id[PKGD_ACTIVITY_ID_MAX];
	char activity[PKGD_ACTIVITY_ID_MAX];
	char mode[32];
	char cgroup[PKGD_PATH_MAX];
}launch_record;

typedef struct app_snapshot{
	uint64_t instance,revision,package_generation,sequence;
	uid_t audience;
	int identity,process,events;
	char id[PKGD_ACTIVITY_ID_MAX];
	char activity[PKGD_ACTIVITY_ID_MAX];
	char mode[32];
	char state[16];
	bool used;
}app_snapshot;

static launch_child children[PKGD_MAX];
static size_t child_count;
static uint64_t next_instance;
static uint64_t app_epoch,app_revision;
static app_snapshot app_snapshots[PKGD_MAX];
static int app_bus = -1;

#define PKGD_HEADLESS_PER_CALLER 4U

static unsigned headless_count(uid_t caller){
	unsigned count=0;
	for(size_t i=0;i<child_count;i++)
		if(children[i].caller==caller&&children[i].mode[0]&&
			children[i].mode[0]=='-'&&children[i].mode[1]=='-')count++;
	return count;
}

static bool headless_admit(uid_t caller){
	return headless_count(caller)<(caller?PKGD_HEADLESS_PER_CALLER:PKGD_MAX);
}

static uint64_t now_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return 0;
	return (uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
}

static uint64_t now_ns(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return 0;
	return (uint64_t)time.tv_sec*1000000000U+(uint64_t)time.tv_nsec;
}

static app_snapshot *app_snapshot_for(const launch_child *child){
	app_snapshot *free_slot=NULL,*oldest=NULL;
	for(size_t i=0;i<PKGD_MAX;i++){
		if(app_snapshots[i].used&&app_snapshots[i].instance==child->instance)
			return &app_snapshots[i];
		if(!app_snapshots[i].used&&!free_slot)free_slot=&app_snapshots[i];
		if(app_snapshots[i].used&&!strcmp(app_snapshots[i].state,"exited")&&
			(!oldest||app_snapshots[i].revision<oldest->revision))oldest=&app_snapshots[i];
	}
	if(free_slot)return free_slot;
	if(oldest){
		if(oldest->identity>=0)ipcbus_close(oldest->identity);
		if(oldest->process>=0)ipcbus_close(oldest->process);
		if(oldest->events>=0)ipcbus_close(oldest->events);
		memset(oldest,0,sizeof(*oldest));
		oldest->identity=oldest->process=oldest->events=-1;
	}
	return oldest;
}

static ipcbus_value *app_identity_value(const app_snapshot *snapshot){
	ipcbus_value *value=ipcbus_value_map();
	if(!value||ipcbus_value_set(value,"package",ipcbus_value_string(snapshot->id))<0||
	   ipcbus_value_set(value,"packageGeneration",ipcbus_value_int(snapshot->package_generation))<0||
	   ipcbus_value_set(value,"instance",ipcbus_value_int(snapshot->instance))<0||
	   ipcbus_value_set(value,"uid",ipcbus_value_int(snapshot->audience))<0||
	   ipcbus_value_set(value,"mode",ipcbus_value_string(snapshot->mode))<0){
		ipcbus_value_free(value);return NULL;
	}
	return value;
}

static ipcbus_value *app_process_value(const app_snapshot *snapshot){
	ipcbus_value *value=ipcbus_value_map();
	if(!value||ipcbus_value_set(value,"state",ipcbus_value_string(snapshot->state))<0||
	   ipcbus_value_set(value,"importance",ipcbus_value_int(0))<0||
	   ipcbus_value_set(value,"exitCode",ipcbus_value_int(0))<0||
	   ipcbus_value_set(value,"lastError",ipcbus_value_null())<0||
	   ipcbus_value_set(value,"grantRevision",ipcbus_value_int(snapshot->revision))<0){
		ipcbus_value_free(value);return NULL;
	}
	return value;
}

static int app_private_acl(int handle,uid_t audience){
	struct {
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[6];
	} acl={
		.header={POSIX_ACL_XATTR_VERSION},
		.entries={
			{ACL_USER_OBJ,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_USER,ACL_READ,audience},
			{ACL_USER,ACL_READ,ACL_USER_SERVICE_CAPABILITY},
			{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
			{ACL_MASK,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_OTHER,0,ACL_UNDEFINED_ID},
		},
	};
	if(!audience)return ipcbus_chmod(handle,0400);
	return ipcbus_set_acl(handle,&acl,sizeof(acl));
}

static int app_instance_create(app_snapshot *snapshot){
	char path[PKGD_PATH_MAX];
	ipcbus_value *identity=NULL,*process=NULL;
	int saved,mode_set=0,result=-1;
	if(snprintf(path,sizeof(path),"%s/instances/i%llu",PKGD_APPS_PATH,
		(unsigned long long)snapshot->instance)>=(int)sizeof(path)){errno=ENAMETOOLONG;return -1;}
	identity=app_identity_value(snapshot);process=app_process_value(snapshot);
	if(!identity||!process){errno=ENOMEM;goto done;}
	if(ipcbus_set_mode(app_bus,0)<0)goto done;
	mode_set=1;
	snapshot->identity=ipcbus_create_property(app_bus,path,"Identity",IPCBUS_PROP_READONLY,
		NULL,NULL,NULL);
	snapshot->process=ipcbus_create_property(app_bus,path,"Process",IPCBUS_PROP_READONLY,
		NULL,NULL,NULL);
	snapshot->events=ipcbus_create_channel(app_bus,path,"Events");
	if(snapshot->identity<0||snapshot->process<0||snapshot->events<0)goto done;
	if(app_private_acl(snapshot->identity,snapshot->audience)<0||
	   app_private_acl(snapshot->process,snapshot->audience)<0||
	   app_private_acl(snapshot->events,snapshot->audience)<0)goto done;
	if(ipcbus_property_set(snapshot->identity,identity)<0||
	   ipcbus_property_set(snapshot->process,process)<0){
		goto done;
	}
	result=0;
done:
	saved=errno;
	if(mode_set)ipcbus_set_mode(app_bus,0555);
	ipcbus_value_free(identity);ipcbus_value_free(process);
	if(result<0){
		if(snapshot->identity>=0)ipcbus_close(snapshot->identity);
		if(snapshot->process>=0)ipcbus_close(snapshot->process);
		if(snapshot->events>=0)ipcbus_close(snapshot->events);
		snapshot->identity=snapshot->process=snapshot->events=-1;
	}
	errno=saved;return result;
}

static int app_event(const launch_child *child, const char *state)
{
	ipcbus_value *event=NULL,*detail=NULL;
	app_snapshot *snapshot;

	if (app_bus < 0 || !child || !state)
		return ENODEV;
	snapshot=app_snapshot_for(child);
	if(!snapshot)return ENOSPC;
	snapshot->used=true;
	snapshot->instance=child->instance;
	snapshot->audience=child->owner;
	snapshot->package_generation=child->package_generation;
	snapshot->revision=++app_revision;
	strlcpy(snapshot->id,child->id,sizeof(snapshot->id));
	strlcpy(snapshot->activity,child->activity,sizeof(snapshot->activity));
	strlcpy(snapshot->mode,child->mode,sizeof(snapshot->mode));
	strlcpy(snapshot->state,state,sizeof(snapshot->state));
	if(snapshot->identity<0&&app_instance_create(snapshot)<0)return errno?:EIO;
	{
		ipcbus_value *process=app_process_value(snapshot);
		if(!process||ipcbus_property_set(snapshot->process,process)<0){
			ipcbus_value_free(process);return errno?:EIO;
		}
		ipcbus_value_free(process);
	}
	if(strcmp(state,"exited"))return 0;
	if(snapshot->events<0)return ENODEV;
	event=ipcbus_value_map();detail=ipcbus_value_map();
	if(!event||!detail||
	   ipcbus_value_set(detail,"reason",ipcbus_value_string("process-exit"))<0||
	   ipcbus_value_set(event,"epoch",ipcbus_value_int(app_epoch))<0||
	   ipcbus_value_set(event,"instance",ipcbus_value_int(snapshot->instance))<0||
	   ipcbus_value_set(event,"revision",ipcbus_value_int(snapshot->revision))<0||
	   ipcbus_value_set(event,"sequence",ipcbus_value_int(++snapshot->sequence))<0||
	   ipcbus_value_set(event,"monotonic_ns",ipcbus_value_int(now_ns()))<0||
	   ipcbus_value_set(event,"kind",ipcbus_value_string("exited"))<0||
	   ipcbus_value_set(event,"detail",detail)<0){
		ipcbus_value_free(event);ipcbus_value_free(detail);return ENOMEM;
	}
	int result=ipcbus_send_channel(snapshot->events,event)<0?errno:0;
	ipcbus_value_free(event);return result;
}

static int app_channels_create(int bus){
	(void)bus;
	app_bus=bus;
	for(size_t i=0;i<PKGD_MAX;i++){
		memset(&app_snapshots[i],0,sizeof(app_snapshots[i]));
		app_snapshots[i].identity=app_snapshots[i].process=app_snapshots[i].events=-1;
	}
	return 0;
}

#define PKGD_APP_CGROUP_ROOT "/sys/fs/cgroup"
#define PKGD_APP_CGROUP_PREFIX "pkgd-app-"
#define PKGD_APP_CGROUP PKGD_APP_CGROUP_ROOT "/" PKGD_APP_CGROUP_PREFIX

static int process_status_uid(const char*path,uid_t*uid,bool*zombie){
	char data[8192],*line,*end;size_t length=0;int result=-1,fd;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	for(;;){
		ssize_t got=read(fd,data+length,sizeof(data)-1U-length);
		if(got<0){int saved=errno;close(fd);errno=saved;return -1;}
		if(!got)break;
		length+=(size_t)got;
		if(length>=sizeof(data)-1U){close(fd);errno=EFBIG;return -1;}
	}
	close(fd);data[length]=0;
	if(zombie)*zombie=false;
	line=strstr(data,"\nUid:");
	if(line)line+=5;
	else if(strncmp(data,"Uid:",4)==0)line=data+4;
	else {errno=EPROTO;goto done;}
	while(*line==' '||*line=='\t')line++;
	for(unsigned i=0;i<2;i++){
		unsigned long value=strtoul(line,&end,10);
		if(end==line||value>UINT_MAX){errno=EPROTO;goto done;}
		if(i==1)*uid=(uid_t)value;
		line=end;while(*line==' '||*line=='\t')line++;
	}
	line=strstr(data,"\nState:");
	if(line&&zombie){line+=7;while(*line==' '||*line=='\t')line++;*zombie=*line=='Z';}
	result=0;
done:
	return result;
}

static int process_uid(pid_t pid,uid_t*uid,bool*zombie){
	char path[64];
	if(snprintf(path,sizeof(path),"/proc/%d/status",(int)pid)>=(int)sizeof(path)){
		errno=EOVERFLOW;return -1;
	}
	return process_status_uid(path,uid,zombie);
}

static int process_has_live_thread(pid_t pid,uid_t uid,bool*live){
	struct pkgd_dir_entry entry;char names[8192],path[96];ssize_t length;
	int directory,result=-1;
	if(!live){errno=EINVAL;return -1;}
	*live=false;
	if(snprintf(path,sizeof(path),"/proc/%d/task",(int)pid)>=(int)sizeof(path)){
		errno=EOVERFLOW;return -1;
	}
	if((directory=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	while((length=getdents64(directory,names,sizeof(names)))>0){
		size_t offset=0;
		while(offset<(size_t)length){
			char*name;uid_t thread_uid;bool zombie;
			memcpy(&entry,names+offset,offsetof(struct pkgd_dir_entry,name));
			if(entry.record_length<offsetof(struct pkgd_dir_entry,name)+1U||
			   entry.record_length>(size_t)length-offset){errno=EIO;goto done;}
			name=names+offset+offsetof(struct pkgd_dir_entry,name);
			offset+=entry.record_length;
			if(!*name||strspn(name,"0123456789")!=strlen(name))continue;
			if(snprintf(path,sizeof(path),"/proc/%d/task/%s/status",(int)pid,name)>=
				(int)sizeof(path)){errno=EOVERFLOW;goto done;}
			if(process_status_uid(path,&thread_uid,&zombie)<0){
				if(errno==ENOENT||errno==ESRCH)continue;
				goto done;
			}
			if(!zombie&&thread_uid==uid){*live=true;result=0;goto done;}
		}
	}
	if(length<0)goto done;
	result=0;
done:
	{int saved=errno;close(directory);errno=saved;}
	return result;
}

#ifdef PKGD_TEST
static void(*app_uid_kill_test_hook)(pid_t*pid,uid_t uid);

void pkgd_test_set_uid_kill_hook(void(*hook)(pid_t*pid,uid_t uid)){
	app_uid_kill_test_hook=hook;
}
#endif

/* Kills what runs as a user from first up to, not including, end. */
static int app_uids_kill_once(uid_t first,uid_t end,unsigned*found){
	struct pkgd_dir_entry entry;char names[8192];ssize_t length;int directory=-1,result=-1;
	if(!found){errno=EINVAL;return -1;}
	*found=0;
	if((directory=open("/proc",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	while((length=getdents64(directory,names,sizeof(names)))>0){
		size_t offset=0;
		while(offset<(size_t)length){
			pid_t pid;uid_t current=0;bool zombie=false;char*name;int pidfd;
			memcpy(&entry,names+offset,offsetof(struct pkgd_dir_entry,name));
			if(entry.record_length<offsetof(struct pkgd_dir_entry,name)+1U||
			   entry.record_length>(size_t)length-offset){errno=EIO;goto done;}
			name=names+offset+offsetof(struct pkgd_dir_entry,name);
			offset+=entry.record_length;
			if(!*name||strspn(name,"0123456789")!=strlen(name))continue;
			pid=(pid_t)strtoul(name,NULL,10);
			if(pid<=0||pid==getpid())continue;
			pidfd=pidfd_open(pid,0);
			if(pidfd<0){if(errno==ENOENT||errno==ESRCH)continue;goto done;}
			if(process_uid(pid,&current,&zombie)<0){
				int saved=errno;close(pidfd);
				if(saved==ENOENT||saved==ESRCH)continue;
				errno=saved;
				goto done;
			}
			if(zombie){
				bool live;
				if(process_has_live_thread(pid,current,&live)<0){
					int saved=errno;close(pidfd);
					if(saved==ENOENT||saved==ESRCH)continue;
					errno=saved;goto done;
				}
				if(!live){close(pidfd);continue;}
			}
			if(current<first||current>=end){close(pidfd);continue;}
#ifdef PKGD_TEST
			if(app_uid_kill_test_hook)app_uid_kill_test_hook(&pid,current);
#endif
			if(pidfd_send_signal(pidfd,SIGKILL,NULL,0)<0){
				int saved=errno;close(pidfd);
				if(saved!=ESRCH){errno=saved;goto done;}
				continue;
			}
			close(pidfd);
			(*found)++;
		}
	}
	if(length<0)goto done;
	result=0;
done:
	{int saved=errno;close(directory);errno=saved;}
	return result;
}

#ifdef PKGD_TEST
int pkgd_test_uid_kill_once(uid_t uid,unsigned*found){
	return app_uids_kill_once(uid,uid+1U,found);
}
#endif

static int app_uids_quiesce(uid_t first,uid_t end){
	for(unsigned attempt=0;attempt<200;attempt++){
		unsigned found;
		if(app_uids_kill_once(first,end,&found)<0)return -1;
		if(!found)return 0;
		(void)poll(NULL,0,10);
	}
	errno=ETIMEDOUT;return -1;
}

static int app_uid_quiesce(uid_t uid){
	if(uid<PKGD_APP_UID_BASE||uid>=PKGD_APP_UID_END){errno=EINVAL;return -1;}
	return app_uids_quiesce(uid,uid+1U);
}

static int app_cgroup_write(const char*path,const char*value){
	int fd,result=-1;size_t length=strlen(value),used=0;
	if((fd=open(path,O_WRONLY|O_CLOEXEC))<0)return -1;
	while(used<length){ssize_t written=write(fd,value+used,length-used);
		if(written<=0)goto done;
		used+=(size_t)written;
	}
	result=0;
done:
	{int saved=errno;close(fd);errno=saved;}
	return result;
}

static bool app_cgroup_populated(const char*path){
	char events[PKGD_PATH_MAX],text[128];int fd;ssize_t length;
	if(format(events,sizeof(events),"%s/cgroup.events",path)<0)return true;
	/* The group's owner may have removed it, which it can only do once empty. */
	if((fd=open(events,O_RDONLY|O_CLOEXEC))<0)return errno!=ENOENT;
	if(lseek(fd,0,SEEK_SET)<0||(length=read(fd,text,sizeof(text)-1))<0){close(fd);return true;}
	close(fd);text[length]=0;return strstr(text,"populated 1")!=NULL;
}

static int app_cgroup_create(pid_t pid,const char*id,char*out,size_t size){
	char procs[PKGD_PATH_MAX],value[24];
	if(!id||!pkgd_identifier_valid(id)||
	   format(out,size,PKGD_APP_CGROUP_ROOT "/" PKGD_APP_CGROUP_PREFIX "%s-%u",id,(unsigned)pid)<0)return -1;
	if(mkdir(out,0755)<0)return -1;
	if(format(procs,sizeof(procs),"%s/cgroup.procs",out)<0||
	   format(value,sizeof(value),"%u",(unsigned)pid)<0||app_cgroup_write(procs,value)<0){
		int saved=errno;(void)rmdir(out);errno=saved;return -1;
	}
	return 0;
}

/* A delegated application stays in the group its launcher chose: that is its identity. */
static int app_cgroup_find(pid_t pid,char*out,size_t size){
	char path[64],text[PKGD_PATH_MAX];
	int fd,saved;
	ssize_t length;
	if(format(path,sizeof(path),"/proc/%u/cgroup",(unsigned)pid)<0)return -1;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,text,sizeof(text)-1);
	saved=errno;
	close(fd);
	if(length<0){
		errno=saved;
		return -1;
	}
	text[length]=0;
	text[strcspn(text,"\n")]=0;
	if(strncmp(text,"0::/",4)||!text[4]){
		errno=EPROTO;
		return -1;
	}
	return format(out,size,"/sys/fs/cgroup%s",text+3);
}

static int app_cgroup_stop(const char*path,bool force){
	char control[PKGD_PATH_MAX];int saved;
	if(!path||!path[0])return 0;
	if(format(control,sizeof(control),"%s/cgroup.%s",path,force?"kill":"signal")<0)return -1;
	if(app_cgroup_write(control,force?"1":"15")<0&&errno!=ENOENT)return -1;
	for(unsigned attempt=0;attempt<200;attempt++){
		if(!app_cgroup_populated(path))break;
		usleep(10000);
	}
	if(app_cgroup_populated(path)){
		if(!force){
			if(format(control,sizeof(control),"%s/cgroup.kill",path)<0||app_cgroup_write(control,"1")<0)return -1;
			for(unsigned attempt=0;attempt<200&&app_cgroup_populated(path);attempt++)usleep(10000);
		}
		if(app_cgroup_populated(path)){errno=ETIMEDOUT;return -1;}
	}
	/* Only a group made here is removed here; its launcher watches a delegated one. */
	if(strncmp(path,PKGD_APP_CGROUP,strlen(PKGD_APP_CGROUP)))return 0;
	if(rmdir(path)<0&&errno!=ENOENT){saved=errno;return errno=saved,-1;}
	return 0;
}

static int app_cgroup_reclaim_stale(void){
	char entries[8192];ssize_t length;int directory=-1,result=-1;
	if((directory=open(PKGD_APP_CGROUP_ROOT,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	while((length=getdents64(directory,entries,sizeof(entries)))>0){
		size_t offset=0;
		while(offset<(size_t)length){
			struct pkgd_dir_entry entry;char*name,path[PKGD_PATH_MAX];
			memcpy(&entry,entries+offset,offsetof(struct pkgd_dir_entry,name));
			if(entry.record_length<offsetof(struct pkgd_dir_entry,name)+1U||
			   entry.record_length>(size_t)length-offset){errno=EIO;goto done;}
			name=entries+offset+offsetof(struct pkgd_dir_entry,name);
			offset+=entry.record_length;
			if(strncmp(name,PKGD_APP_CGROUP_PREFIX,strlen(PKGD_APP_CGROUP_PREFIX)))continue;
			if(format(path,sizeof(path),PKGD_APP_CGROUP_ROOT "/%s",name)<0)goto done;
			if(app_cgroup_stop(path,true)<0&&errno!=ENOENT)goto done;
		}
	}
	if(length<0)goto done;
	result=0;
done:
	{int saved=errno;close(directory);errno=saved;}
	return result;
}

static int child_stop(pid_t pid,bool force){
	uint64_t deadline=now_ms()+(force?1000:2000);bool killed=force;
	if(kill(pid,force?SIGKILL:SIGTERM)<0&&errno!=ESRCH)return -1;
	for(;;){
		pid_t result=waitpid(pid,NULL,WNOHANG);
		if(result==pid||(result<0&&errno==ECHILD))return 0;
		if(result<0&&errno!=EINTR)return -1;
		if(now_ms()>=deadline){
			if(killed){errno=ETIMEDOUT;return -1;}
			(void)kill(pid,SIGKILL);killed=true;deadline=now_ms()+1000;
		}
		(void)poll(NULL,0,10);
	}
}

#define PKGD_LAUNCHES "/run/pkgd"

static int launch_record_path(uint64_t scope,const char*suffix,char*path,size_t size){
	return format(path,size,PKGD_LAUNCHES "/%llu%s",(unsigned long long)scope,suffix);
}

static void launch_record_remove(uint64_t scope){
	char path[PKGD_PATH_MAX];
	if(!scope||launch_record_path(scope,"",path,sizeof(path))<0)return;
	if(unlink(path)<0&&errno!=ENOENT)report_error("remove launch record",errno);
}

static int boot_id_read(int bus,char*out,size_t size){
	ipcbus_result reply={0};
	const char*value;
	int error=0;
	if(ipcbus_read_property(bus,"/kernel/boot","BootId",&reply)<0)return -1;
	if(reply.status<0)error=(int)-reply.status;
	else if(!(value=ipcbus_view_string(reply.value,NULL))||!*value||strlcpy(out,value,size)>=size)
		error=EPROTO;
	ipcbus_result_release(bus,&reply);
	if(error){errno=error;return -1;}
	return 0;
}

/* The inode of a group is never used again in the same boot. */
static int launch_scope(const char*cgroup,uint64_t*scope){
	struct stat st;
	if(stat(cgroup,&st)<0)return -1;
	if(!S_ISDIR(st.st_mode)||!st.st_ino){errno=ENOTDIR;return -1;}
	*scope=st.st_ino;
	return 0;
}

/* Written before the application runs, so that no crash loses track of it. */
static int launch_record_write(int bus,const launch_child*child){
	launch_record record={
		.size=sizeof(record),.pid=child->pid,.scope=child->scope,
		.package_generation=child->package_generation,
		.owner=child->owner,.runtime=child->runtime,.uid=child->uid,.display=child->display,
	};
	char path[PKGD_PATH_MAX],temporary[PKGD_PATH_MAX];
	int fd,saved;
	if(boot_id_read(bus,record.boot,sizeof(record.boot))<0||
	   task_lookup_start_bus(bus,child->pid,&record.start_ns)<0||
	   launch_record_path(child->scope,"",path,sizeof(path))<0||
	   launch_record_path(child->scope,".tmp",temporary,sizeof(temporary))<0)return -1;
	strlcpy(record.id,child->id,sizeof(record.id));
	strlcpy(record.activity,child->activity,sizeof(record.activity));
	strlcpy(record.mode,child->mode,sizeof(record.mode));
	strlcpy(record.cgroup,child->cgroup,sizeof(record.cgroup));
	if((mkdir("/run",0755)<0&&errno!=EEXIST)||(mkdir(PKGD_LAUNCHES,0700)<0&&errno!=EEXIST))return -1;
	if((fd=open(temporary,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC,0600))<0)return -1;
	if(write_all(fd,&record,sizeof(record))<0||rename(temporary,path)<0){
		saved=errno;close(fd);(void)unlink(temporary);errno=saved;return -1;
	}
	close(fd);
	return 0;
}

/* Groups that may hold an application whose launch could not be read. */
static uint64_t unknown_scopes[PKGD_MAX];
static size_t unknown_count;
static bool unknown_any;

static int session_of_cgroup(const char*cgroup,char*session,size_t size);

static void launch_unknown(uint64_t scope){
	if(!scope||unknown_count==ARRAY_SIZE(unknown_scopes))unknown_any=true;
	else unknown_scopes[unknown_count++]=scope;
}

/* The leader, or -1 when it is gone and its pid may name another process. */
static pid_t launch_record_leader(int bus,const launch_record*record,int*pidfd){
	uint64_t start;
	*pidfd=record->pid>0?pidfd_open(record->pid,0):-1;
	if(*pidfd<0)return -1;
	if(task_lookup_start_bus(bus,record->pid,&start)<0)launch_unknown(record->scope);
	else if(start==record->start_ns)return record->pid;
	close(*pidfd);*pidfd=-1;
	return -1;
}

static bool launch_record_valid(const launch_record*record,size_t length,const char*boot){
	return length==sizeof(*record)&&record->size==sizeof(*record)&&
		!record->boot[sizeof(record->boot)-1]&&!strcmp(record->boot,boot)&&
		!record->id[sizeof(record->id)-1]&&!record->activity[sizeof(record->activity)-1]&&
		!record->mode[sizeof(record->mode)-1]&&!record->cgroup[sizeof(record->cgroup)-1]&&
		record->scope&&pkgd_identifier_valid(record->id);
}

/* Written in another boot, so the application is gone. */
static bool launch_record_old(const launch_record*record,size_t length,const char*boot){
	return length==sizeof(*record)&&record->size==sizeof(*record)&&
		record->boot[0]&&!record->boot[sizeof(record->boot)-1]&&strcmp(record->boot,boot);
}

/* Whether pid is in such a group: it is some package, and nobody knows which. */
static bool launch_unknown_process(pid_t pid){
	char path[PKGD_PATH_MAX],session[24];
	uint64_t scope;
	if(!unknown_any&&!unknown_count)return false;
	if(app_cgroup_find(pid,path,sizeof(path))<0)return true;
	if(unknown_any&&!session_of_cgroup(path,session,sizeof(session)))return true;
	while(strlen(path)>strlen(PKGD_APP_CGROUP_ROOT)){
		if(launch_scope(path,&scope)<0)return true;
		for(size_t i=0;i<unknown_count;i++)if(unknown_scopes[i]==scope)return true;
		*strrchr(path,'/')=0;
	}
	return false;
}

/* False when the application is gone, and its record of no more use. */
static bool launch_adopt(int bus,const launch_record*record){
	launch_child*child;
	uint64_t scope;
	int pidfd;
	/* A group made since has another inode and is not this application's. */
	if(launch_scope(record->cgroup,&scope)<0){
		if(errno==ENOENT)return false;
		launch_unknown(record->scope);
		return true;
	}
	if(scope!=record->scope||!app_cgroup_populated(record->cgroup))return false;
	if(child_count>=PKGD_MAX){
		if(!app_cgroup_stop(record->cgroup,true))return false;
		launch_unknown(scope);
		return true;
	}
	child=&children[child_count++];
	*child=(launch_child){
		.pid=launch_record_leader(bus,record,&pidfd),.args=-1,.adopted=true,
		.scope=scope,.package_generation=record->package_generation,
		.owner=record->owner,.runtime=record->runtime,.uid=record->uid,.display=record->display,
		.instance=++next_instance,
	};
	child->pidfd=pidfd;
	strlcpy(child->id,record->id,sizeof(child->id));
	strlcpy(child->activity,record->activity,sizeof(child->activity));
	strlcpy(child->mode,record->mode,sizeof(child->mode));
	strlcpy(child->cgroup,record->cgroup,sizeof(child->cgroup));
	if(child->pid>0)(void)app_event(child,"running");
	return true;
}

/*
 * An application in its launcher's group outlives pkgd; its launch record finds
 * it. What cannot be read is left out: packages work without it, but whoever runs
 * in its group is refused, as it could be a package that passes for the user.
 */
static void launch_adopt_all(int bus){
	static uint64_t scopes[PKGD_MAX];
	char entries[4096],boot[40],path[PKGD_PATH_MAX];
	size_t count=0,skipped=0;
	ssize_t length;
	int directory=open(PKGD_LAUNCHES,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	unknown_count=0;unknown_any=false;
	if(directory<0){
		if(errno==ENOENT)return;
		(void)aux_log(AUX_LOG_WARN,"pkgd","launch records: %s",strerror(errno));
		unknown_any=true;
		return;
	}
	if(boot_id_read(bus,boot,sizeof(boot))<0){
		(void)aux_log(AUX_LOG_WARN,"pkgd","launch records: no boot id: %s",strerror(errno));
		unknown_any=true;
		close(directory);
		return;
	}
	while((length=getdents64(directory,entries,sizeof(entries)))>0){
		for(size_t offset=0;offset<(size_t)length;){
			struct pkgd_dir_entry entry;
			char*name=entries+offset+offsetof(struct pkgd_dir_entry,name);
			memcpy(&entry,entries+offset,offsetof(struct pkgd_dir_entry,name));
			if(entry.record_length<offsetof(struct pkgd_dir_entry,name)+1U||
			   entry.record_length>(size_t)length-offset){skipped++;break;}
			offset+=entry.record_length;
			if(!*name||name[strspn(name,"0123456789")])continue;
			if(count==ARRAY_SIZE(scopes)){skipped++;continue;}
			scopes[count++]=strtoull(name,NULL,10);
		}
	}
	if(length<0)(void)aux_log(AUX_LOG_WARN,"pkgd","list launch records: %s",strerror(errno));
	if(skipped)(void)aux_log(AUX_LOG_WARN,"pkgd","%zu launch records left out",skipped);
	if(length<0||skipped)unknown_any=true;
	close(directory);
	for(size_t i=0;i<count;i++){
		void*data=NULL;
		size_t used=0;
		if(launch_record_path(scopes[i],"",path,sizeof(path))<0||
		   read_small_file(path,&data,&used,sizeof(launch_record))<0){
			(void)aux_log(AUX_LOG_WARN,"pkgd","launch record %llu: %s",
				(unsigned long long)scopes[i],strerror(errno));
			launch_unknown(scopes[i]);
		}else if(launch_record_old(data,used,boot))launch_record_remove(scopes[i]);
		else if(!launch_record_valid(data,used,boot)){
			/* Kept, so that the next pkgd refuses its group as well. */
			(void)aux_log(AUX_LOG_WARN,"pkgd","launch record %llu is not valid",
				(unsigned long long)scopes[i]);
			launch_unknown(scopes[i]);
		}else if(!launch_adopt(bus,data))launch_record_remove(scopes[i]);
		free(data);
	}
}

/* As waitpid: the pid once the process has ended, 0 while it runs. */
static pid_t child_ended(const launch_child*child){
	struct pollfd item={.fd=child->pidfd,.events=POLLIN};
	int status;
	if(!child->adopted)return waitpid(child->pid,&status,WNOHANG);
	return poll(&item,1,0)>0?child->pid:0;
}

static void child_forget(size_t index){
	if(children[index].args>=0)close(children[index].args);
	if(children[index].adopted&&children[index].pidfd>=0)close(children[index].pidfd);
	launch_record_remove(children[index].scope);
	children[index]=children[--child_count];
}

static void launch_reap(void){
	for(size_t i=0;i<child_count;){
		if(children[i].pid<=0){
			if(children[i].cgroup[0]&&app_cgroup_populated(children[i].cgroup)){i++;continue;}
			if(children[i].cgroup[0])(void)app_cgroup_stop(children[i].cgroup,false);
			child_forget(i);continue;
		}
		pid_t result=child_ended(&children[i]);
		if(result==0||(result<0&&errno==EINTR)){i++;continue;}
		/* The registration cleanup may have collected it already. */
		if(result==children[i].pid||(result<0&&errno==ECHILD))
			(void)app_event(&children[i],"exited");
		if(children[i].cgroup[0]&&app_cgroup_populated(children[i].cgroup)){
			children[i].pid=-1;i++;continue;
		}
		if(children[i].cgroup[0])(void)app_cgroup_stop(children[i].cgroup,false);
		child_forget(i);
	}
}

// what the service does about children which have exited
static void service_reap(int bus){
	app_children_reap(bus);
	launch_reap();
}

/*
 * Who a caller is to the package rules. One that runs as the session's user is a
 * package only if it is the process launched for it; the rest of that user's
 * processes are the user. The pid of a child not reaped names no other process.
 * One of a package nobody can name is PKGD_CALLER_UNKNOWN, to be refused.
 */
#define PKGD_CALLER_UNKNOWN ((uid_t)-1)

static uid_t package_caller(const ipcbus_message*msg){
	if(!gui_session_app_uid(msg->uid))return msg->uid;
	launch_reap();
	for(size_t i=0;i<child_count;i++)
		if(children[i].pid>0&&children[i].pid==msg->tgid&&children[i].uid==msg->uid)
			return children[i].runtime;
	return launch_unknown_process(msg->tgid)?PKGD_CALLER_UNKNOWN:msg->uid;
}

/* The uid the processes of a package have while they run. */
static uid_t package_uid(const pkgd_record*record){
	for(size_t i=0;i<child_count;i++)
		if(children[i].pid>0&&children[i].runtime==record->runtime)return children[i].uid;
	return record->runtime;
}

/* Its uid also finds processes that are not the package's; its groups do not. */
static bool package_shares_uid(uid_t runtime){
	for(size_t i=0;i<child_count;i++)
		if(children[i].runtime==runtime&&children[i].uid!=runtime)return true;
	return false;
}

#ifdef PKGD_TEST
/* Who a caller of the session's user is now. */
uid_t pkgd_test_session_caller(pid_t caller){
	ipcbus_message msg={.tgid=caller};
	gid_t gid;
	gui_session_app_ids(&msg.uid,&gid);
	return package_caller(&msg);
}

/* Who a caller is while child runs a package as the session's user. */
uid_t pkgd_test_caller(pid_t child,uid_t runtime,pid_t caller,uid_t uid){
	launch_child saved=children[0];
	size_t count=child_count;
	ipcbus_message msg={.uid=uid,.tgid=caller};
	gid_t gid;
	int pidfd=pidfd_open(child,0);
	/* Adopted, as the caller may be no child of this process. */
	children[0]=(launch_child){.pid=child,.args=-1,.runtime=runtime,.pidfd=pidfd,.adopted=true};
	gui_session_app_ids(&children[0].uid,&gid);
	child_count=1;
	uid=package_caller(&msg);
	if(pidfd>=0)close(pidfd);
	children[0]=saved;
	child_count=count;
	return uid;
}
#endif

/* Those of one package, or all. One that does not end does not keep the others. */
static int children_stop(const char*id,bool force){
	int failure=0;
	launch_reap();
	for(size_t i=0;i<child_count;){
		int error=0;
		if(id&&strcmp(children[i].id,id)){i++;continue;}
		/* The group goes first, so no descendant outlives the application. */
		if(app_cgroup_stop(children[i].cgroup,force)<0)error=errno;
		/* An adopted one ended with the group; its pid may name another by now. */
		if(children[i].pid>0&&!children[i].adopted&&child_stop(children[i].pid,force)<0&&!error)error=errno;
		if(error){failure=failure?:error;i++;continue;}
		(void)app_event(&children[i],"exited");
		child_forget(i);
	}
	if(failure){errno=failure;return -1;}
	return 0;
}

static int package_stop(const char*id,bool force){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;
	if(index_load(&records,&count)<0||record_find_any(records,count,id,&record)<0){
		free(records);return -1;
	}
	free(records);
	return children_stop(id,force);
}

typedef struct clear_dirent{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}clear_dirent;

typedef struct clear_frame{
	struct clear_frame*parent;
	int fd;
	bool changed,preserve;
	unsigned preserved,depth;
	uint64_t expected_dev,expected_ino;
	uint64_t preserve_dev[2],preserve_ino[2];
	size_t offset,length;
	char name[256],*path,entries[16384];
}clear_frame;

#define CLEAR_PRESERVE_FILES 1U
#define CLEAR_PRESERVE_CACHE 2U

static unsigned clear_preserved(const char*name){
	if(!strcmp(name,"files"))return CLEAR_PRESERVE_FILES;
	return strcmp(name,"cache")?0:CLEAR_PRESERVE_CACHE;
}

#ifdef PKGD_TEST
/* Let the test add an entry before files is verified, or before the data root is. */
static int test_clear_writer_run(bool at_root){
	char byte='x',ack;
	int wakeup=test_clear_writer_wakeup,ready=test_clear_writer_ready;
	if(wakeup<0||at_root!=test_clear_writer_at_root)return 0;
	test_clear_writer_wakeup=test_clear_writer_ready=-1;
	bool done=write(wakeup,&byte,1)==1&&read(ready,&ack,1)==1;
	close(wakeup);
	close(ready);
	if(done)return 0;
	errno=EIO;
	return -1;
}
#endif

/* Nothing may be left but the directories Clear itself retained. */
static int clear_verify_empty(int fd,unsigned retained){
	char entries[4096];ssize_t length;int scan;
	scan=openat(fd,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(scan<0)return -1;
	while((length=getdents64(scan,entries,sizeof(entries)))>0){
		size_t offset=0;
		while(offset<(size_t)length){
			clear_dirent*entry=(void*)(entries+offset);
			if(entry->record_length<offsetof(clear_dirent,name)+1U||
			   entry->record_length>(size_t)length-offset||
			   !memchr(entry->name,0,entry->record_length-offsetof(clear_dirent,name))){
				 errno=EIO;close(scan);return -1;
			}
			offset+=entry->record_length;
			if(strcmp(entry->name,".")&&strcmp(entry->name,"..")&&
			   !(clear_preserved(entry->name)&retained)){errno=ENOTEMPTY;close(scan);return -1;}
		}
	}
	{int saved=errno;close(scan);errno=saved;}
	return length<0?-1:0;
}

/* The application may have written to a retained directory since it was cleared. */
static int clear_verify_retained(const clear_frame*root,uid_t uid,dev_t device){
	static const char*const names[]={"files","cache"};
	for(size_t slot=0;slot<sizeof(names)/sizeof(names[0]);slot++){
		struct stat st;
		int fd,result=-1,saved;
		if(!(root->preserved&clear_preserved(names[slot])))continue;
		if((fd=openat(root->fd,names[slot],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
		if(data_dir_verify_device(fd,uid,device,&st)==0){
			if(st.st_dev!=root->preserve_dev[slot]||st.st_ino!=root->preserve_ino[slot])errno=EACCES;
			else result=clear_verify_empty(fd,0);
		}
		saved=errno;
		close(fd);
		errno=saved;
		if(result<0)return -1;
	}
	return 0;
}

static int mountpoint_present(const char*path){
	FILE*file;char*line=NULL;size_t capacity=0;int result=0;
	if(!path||!path[0])return 0;
	if(!(file=fopen("/proc/self/mountinfo","r")))return -1;
	while(getline(&line,&capacity,file)>=0){
		char*cursor=line,*mountpoint=NULL,*token;
		for(unsigned i=0;i<5;i++){
			token=strsep(&cursor," \t\n");
			if(!token)break;
			if(i==4)mountpoint=token;
		}
		if(!mountpoint)continue;
		char*read=mountpoint,*out=mountpoint;
		while(*read){
			if(read[0]=='\\'&&read[1]>='0'&&read[1]<='7'&&read[2]>='0'&&read[2]<='7'&&
			   read[3]>='0'&&read[3]<='7'){
				*out++=(char)(((read[1]-'0')<<6)|((read[2]-'0')<<3)|(read[3]-'0'));read+=4;
			}else *out++=*read++;
		}
		*out=0;
		if(!strcmp(mountpoint,path)){result=1;break;}
	}
	if(ferror(file))result=-1;
	free(line);fclose(file);
	return result;
}

static char*clear_path_join(const char*parent,const char*name){
	size_t parent_length=strlen(parent),name_length=strlen(name);
	char*path;
	if(name_length>SIZE_MAX-2U||parent_length>SIZE_MAX-name_length-2U){
		errno=EOVERFLOW;
		return NULL;
	}
	if(!(path=malloc(parent_length+name_length+2U)))return NULL;
	memcpy(path,parent,parent_length);
	path[parent_length]='/';
	memcpy(path+parent_length+1U,name,name_length+1U);
	return path;
}

static int clear_tree_at(
	int dir,const char*parent_path,const char*name,bool remove_root,uid_t uid,
	uint64_t expected_dev,uint64_t expected_ino
){
	clear_frame*top=calloc(1,sizeof(*top));struct stat parent_stat,root_stat;int result=-1;
	if(!top)return -1;
	top->fd=-1;
	strlcpy(top->name,name,sizeof(top->name));
	if(fstat(dir,&parent_stat)<0||!S_ISDIR(parent_stat.st_mode))goto done;
	top->depth=1;
	top->fd=openat(dir,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(top->fd<0){
		int saved=errno;
		free(top);errno=saved;return saved==ENOENT?0:-1;
	}
	if(!(top->path=clear_path_join(parent_path,name)))goto done;
	if(data_dir_verify_device(top->fd,uid,parent_stat.st_dev,&root_stat)<0||
	   (expected_ino&&(root_stat.st_dev!=expected_dev||root_stat.st_ino!=expected_ino))){
		errno=EACCES;goto done;
	}
	while(top){
		if(top->offset==top->length){
			if(top->changed){
				int fd=openat(top->fd,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
				if(fd<0)goto done;
				close(top->fd);top->fd=fd;top->changed=false;
			}
			if(data_dir_verify_device(top->fd,uid,root_stat.st_dev,NULL)<0||
			   mountpoint_present(top->path)!=0)goto done;
			ssize_t length=getdents64(top->fd,top->entries,sizeof(top->entries));
			if(length<0){if(errno==EINTR)continue;goto done;}
			top->offset=0;top->length=(size_t)length;
			if(!length){
				clear_frame*parent=top->parent;int parentfd=parent?parent->fd:dir;
				if(top->preserve){
					struct stat now,entry;
					if(data_dir_verify_device(top->fd,uid,root_stat.st_dev,&now)<0||
					   fstatat(parentfd,top->name,&entry,AT_SYMLINK_NOFOLLOW)<0||
					   now.st_dev!=top->expected_dev||now.st_ino!=top->expected_ino||
					   entry.st_dev!=now.st_dev||entry.st_ino!=now.st_ino||
					   entry.st_mode!=now.st_mode||entry.st_uid!=now.st_uid||
					   entry.st_gid!=now.st_gid||mountpoint_present(top->path)!=0)goto done;
#ifdef PKGD_TEST
					if(!strcmp(top->name,"files")&&test_clear_writer_run(false)<0)goto done;
#endif
					if(clear_verify_empty(top->fd,0)<0)goto done;
					close(top->fd);free(top->path);free(top);top=parent;
					continue;
				}
				if(!parent&&!remove_root){
#ifdef PKGD_TEST
					if(test_clear_writer_run(true)<0)goto done;
#endif
					if(data_dir_verify_device(top->fd,uid,root_stat.st_dev,NULL)<0||
					   clear_verify_empty(top->fd,top->preserved)<0||
					   clear_verify_retained(top,uid,root_stat.st_dev)<0)goto done;
					close(top->fd);free(top->path);free(top);top=NULL;result=0;break;
				}
				struct stat self;
				struct stat entry;
				if(data_dir_verify_device(top->fd,uid,root_stat.st_dev,&self)<0){
					errno=EACCES;goto done;
				}
				if(fstatat(parentfd,top->name,&entry,AT_SYMLINK_NOFOLLOW)<0){
					errno=EACCES;goto done;
				}
				if(entry.st_dev!=self.st_dev||entry.st_ino!=self.st_ino||
				   entry.st_mode!=self.st_mode||entry.st_uid!=self.st_uid||
				   entry.st_gid!=self.st_gid||!S_ISDIR(entry.st_mode)){
					errno=EACCES;goto done;
				}
				if(unlinkat(parentfd,top->name,AT_REMOVEDIR)<0)goto done;
				close(top->fd);free(top->path);free(top);top=parent;
				if(!top){result=0;break;}
				continue;
			}
		}
		clear_dirent*entry=(void*)(top->entries+top->offset);
		size_t minimum=offsetof(clear_dirent,name)+1U;
		if(entry->record_length<minimum||entry->record_length>top->length-top->offset||
		   !memchr(entry->name,0,entry->record_length-minimum+1U)){errno=EIO;goto done;}
		top->offset+=entry->record_length;
		if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
		unsigned preserve=!remove_root&&!top->parent?clear_preserved(entry->name):0;
		int objectfd=openat(top->fd,entry->name,O_PATH|O_NOFOLLOW|O_CLOEXEC);
		struct stat object;
		if(objectfd<0){if(errno==ENOENT)continue;goto done;}
		if(fstat(objectfd,&object)<0||object.st_uid!=uid||object.st_gid!=uid||
		   object.st_dev!=root_stat.st_dev){
			close(objectfd);errno=EACCES;goto done;
		}
		if(preserve&&(top->preserved&preserve)){
			unsigned slot=preserve==CLEAR_PRESERVE_FILES?0U:1U;
			if(object.st_dev!=top->preserve_dev[slot]||object.st_ino!=top->preserve_ino[slot]||
			   !S_ISDIR(object.st_mode)||(object.st_mode&07777)!=0700){
				close(objectfd);errno=EACCES;goto done;
			}
			close(objectfd);continue;
		}
		if(S_ISDIR(object.st_mode)){
			if((object.st_mode&07777)!=0700){
				close(objectfd);errno=EACCES;goto done;
			}
			int childfd=openat(top->fd,entry->name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
			struct stat child;
			if(childfd<0||fstat(childfd,&child)<0||child.st_dev!=object.st_dev||
			   child.st_ino!=object.st_ino||child.st_uid!=uid||child.st_gid!=uid||
			   (child.st_mode&07777)!=0700){
				if(childfd>=0)close(childfd);
				close(objectfd);errno=EACCES;goto done;
			}
			if(top->depth>=PKGD_CLEAR_DEPTH_MAX){
				close(childfd);close(objectfd);errno=E2BIG;goto done;
			}
			clear_frame*next=calloc(1,sizeof(*next));
			if(!next){close(childfd);close(objectfd);goto done;}
			close(objectfd);next->fd=childfd;next->depth=top->depth+1U;
			if(strlen(entry->name)>=sizeof(next->name)){close(childfd);free(next);errno=EOVERFLOW;goto done;}
			strcpy(next->name,entry->name);
			next->preserve=preserve!=0;
			if(next->preserve){
				unsigned slot=preserve==CLEAR_PRESERVE_FILES?0U:1U;
				top->preserved|=preserve;top->changed=true;top->preserve_dev[slot]=child.st_dev;
				top->preserve_ino[slot]=child.st_ino;next->expected_dev=child.st_dev;
				next->expected_ino=child.st_ino;
			}
			else top->changed=true;
			next->path=clear_path_join(top->path,next->name);
			if(!next->path){close(next->fd);free(next);goto done;}
			next->parent=top;top=next;
			continue;
		}
		if(preserve||object.st_nlink!=1){close(objectfd);errno=EACCES;goto done;}
			close(objectfd);
		struct stat after;
		if(fstatat(top->fd,entry->name,&after,AT_SYMLINK_NOFOLLOW)<0){
			if(errno==ENOENT)continue;
			goto done;
		}
		if(after.st_dev!=object.st_dev||after.st_ino!=object.st_ino||
		   after.st_mode!=object.st_mode||after.st_uid!=object.st_uid||
		   after.st_gid!=object.st_gid){errno=EACCES;goto done;}
		if(unlinkat(top->fd,entry->name,0)<0&&errno!=ENOENT)goto done;
		top->changed=true;
	}
done:
	while(top){clear_frame*parent=top->parent;if(top->fd>=0)close(top->fd);free(top->path);free(top);top=parent;}
	return result;
}

static int app_data_remove(const char*id,uid_t uid,uint64_t expected_dev,uint64_t expected_ino){
	int dir,result,saved;
	dir=ensure_data_root();
	if(dir<0)return errno==ENOENT?0:-1;
	result=clear_tree_at(dir,PKGD_DATA,id,true,uid,expected_dev,expected_ino);
	saved=errno;close(dir);errno=saved;return result;
}

static int package_clear(const char*id,bool*settings_kept){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;
	if(index_load(&records,&count)<0||record_find(records,count,id,&record)<0){
		free(records);return -1;
	}
	uid_t runtime=record->runtime;free(records);
	if(package_stop(id,true)<0)return -1;
	if(app_uid_quiesce(runtime)<0)return -1;
	if(app_state_drop(id)<0||app_settings_clear(id,runtime,settings_kept)<0)return -1;
	int dir=ensure_data_root();
	if(dir<0)return errno==ENOENT?0:-1;
	int result=clear_tree_at(dir,PKGD_DATA,id,false,runtime,0,0);
	close(dir);
	return result;
}

static pkgd_manifest*verified_manifest(int bus,const pkgd_record*record){
	char path[PKGD_PATH_MAX],signer[65],hash[65];
	void*data=NULL;size_t length=0;
	pkgd_manifest*verified=calloc(1,sizeof(*verified));
	bool auth_ok = false;
	if(!verified)return NULL;
	memset(signer, 0, sizeof(signer));
	pkgd_manifest_context context={.signer=signer,
		.permission_table=permission_table_path(),.privapp_permissions=privapp_permissions_path(),
		.permission_groups=permission_groups_path(),.system_package=record->system_package};
	bus=policy_bus(bus);
	bool valid = false;

	if (record_path(record, "archive.zip", path, sizeof(path)) == 0 &&
	    read_small_file(path, &data, &length, PKGD_ARCHIVE_MAX) == 0) {
		if (record->system_package && !record->signer[0]) {
			valid = pkgd_archive_validate_context(
					data, length, verified, hash,
					&context) == 0 &&
				!strcmp(hash, record->hash) &&
				!strcmp(verified->id, record->manifest.id) &&
				pkgd_system_image_contains(
					system_image_inventory, hash) == 1;
		} else {
			auth_ok = pkgd_archive_authenticate(bus, data, length,
							    signer) == 0 &&
				!strcmp(signer, record->signer);
			valid = auth_ok &&
				pkgd_archive_validate_context(
					data, length, verified, hash,
					&context) == 0 &&
				!strcmp(hash, record->hash) &&
				!strcmp(verified->id, record->manifest.id);
		}
	}
	free(data);
	if(!valid){free(verified);errno=EKEYREJECTED;return NULL;}
	return verified;
}

typedef enum pkgd_car_state{
	PKGD_CAR_PARKED,
	PKGD_CAR_CANDIDATE,
	PKGD_CAR_DENIED,
}pkgd_car_state;

static int state_flag(ipcbus_view state,const char*key,bool expected){
	bool flag;
	if(!ipcbus_view_bool(ipcbus_view_get(state,key),&flag))return -1;
	return flag==expected?0:1;
}

static pkgd_car_state car_state(ipcbus_view state,int64_t seat,int64_t output){
	int64_t owner,index;size_t length;bool assigned=false;
	const char*driving=ipcbus_view_string(ipcbus_view_get(state,"driving"),&length);
	ipcbus_view outputs=ipcbus_view_get(state,"outputs");
	if(ipcbus_view_type(state)!=IPCBUS_TYPE_MAP||!driving||length!=6||memcmp(driving,"parked",6))
		return PKGD_CAR_CANDIDATE;
	int active=state_flag(state,"active",true),revoked=state_flag(state,"revoked",false);
	int connected=state_flag(state,"connected",true),restricted=state_flag(state,"restricted",false);
	if(active>0||revoked>0||connected>0||restricted>0)return PKGD_CAR_DENIED;
	if(active<0||revoked<0||connected<0||restricted<0)return PKGD_CAR_CANDIDATE;
	if(!ipcbus_view_int(ipcbus_view_get(state,"seat"),&owner))return PKGD_CAR_CANDIDATE;
	if(owner!=seat)return PKGD_CAR_DENIED;
	if(ipcbus_view_type(outputs)!=IPCBUS_TYPE_ARRAY)return PKGD_CAR_CANDIDATE;
	for(size_t i=0;i<ipcbus_view_count(outputs);i++){
		if(!ipcbus_view_int(ipcbus_view_at(outputs,i),&index)||index<0||index>WINDOW_OUTPUT_INDEX_MAX)
			return PKGD_CAR_CANDIDATE;
		if(index==output)assigned=true;
	}
	return assigned?PKGD_CAR_PARKED:PKGD_CAR_DENIED;
}

static int check_driving(int bus,const pkgd_record*record,const char*activity,const char*hash,pkgd_car_state state){
	if(!record->registered)return -ENOENT;
	if(strcmp(hash,record->hash))return -ESTALE;
	if(state==PKGD_CAR_DENIED)return -EACCES;
	if(state==PKGD_CAR_CANDIDATE&&(!record->signer[0]||!pkgd_driving_approved(bus,hash,activity)))return -EACCES;
	pkgd_manifest*verified=verified_manifest(bus,record);
	if(!verified)return -errno;
	int result=-EACCES;
	if(state==PKGD_CAR_PARKED){
		for(size_t i=0;i<verified->activity_count;i++)
			if(verified->activities[i].exported&&!strcmp(activity,verified->activities[i].id)){result=0;break;}
	}else{
		for(size_t i=0;i<verified->car_activity_count;i++)
			if(!strcmp(activity,verified->car_activities[i])){result=0;break;}
	}
	free(verified);return result;
}

static int admit_desktop_task(int bus,pid_t pid,uid_t uid,const char*package){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=500};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,package);
	ipcbus_write_map_end(&writer);
	int error;
	if(ipcbus_call_method_writer(bus,GUI_TASK_PATH,"Admit",&writer,&reply)<0)
		error=errno;
	else error=reply.status<0?-reply.status:reply.status?EPROTO:0;
	ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
	if(!error)return 0;
	errno=error;
	return -1;
}

static void launch_fail(int fd){
	int error=errno?errno:EIO;
	(void)write(fd,&error,sizeof(error));
	_exit(127);
}

static int native_extract_memfd(int rootfd, const char *entry_path)
{
	int afd = -1, mfd = -1, saved;
	struct stat st;
	void *buf = NULL;
	size_t used = 0, len;
	zip_source_t *src;
	zip_t *archive = NULL;
	zip_stat_t zst;
	zip_file_t *zf = NULL;
	uint8_t *elf = NULL;
	size_t elf_done = 0;

	if (!entry_path || entry_path[0] != '/') {
		errno = EINVAL;
		return -1;
	}
	afd = openat(rootfd, "archive.zip",
		     O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (afd < 0)
		return -1;
	if (fstat(afd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
	    st.st_size <= 0 || (uint64_t)st.st_size > PKGD_ARCHIVE_MAX) {
		errno = EACCES;
		goto fail;
	}
	len = (size_t)st.st_size;
	buf = malloc(len);
	if (!buf)
		goto fail;
	while (used < len) {
		ssize_t n = read(afd, (char *)buf + used, len - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			errno = EIO;
			goto fail;
		}
		used += (size_t)n;
	}
	src = zip_source_buffer_create(buf, len, 1, NULL);
	if (!src) {
		errno = ENOMEM;
		goto fail;
	}
	buf = NULL;
	archive = zip_open_from_source(src, ZIP_RDONLY, NULL);
	if (!archive) {
		zip_source_free(src);
		errno = EINVAL;
		goto fail;
	}
	if (zip_stat(archive, entry_path + 1, ZIP_FL_ENC_RAW, &zst) < 0 ||
	    !(zst.valid & ZIP_STAT_SIZE) || zst.size < 4 ||
	    zst.size > PKGD_ENTRY_MAX) {
		errno = ENOENT;
		goto fail;
	}
	zf = zip_fopen_index(archive, zst.index, 0);
	if (!zf) {
		errno = EIO;
		goto fail;
	}
	elf = malloc((size_t)zst.size);
	if (!elf)
		goto fail;
	while (elf_done < (size_t)zst.size) {
		zip_int64_t n = zip_fread(zf, elf + elf_done,
					  (zip_uint64_t)(zst.size - elf_done));

		if (n <= 0)
			break;
		elf_done += (size_t)n;
	}
	if (zip_fclose(zf) != 0) {
		zf = NULL;
		errno = EIO;
		goto fail;
	}
	zf = NULL;
	if (elf_done != (size_t)zst.size ||
	    memcmp(elf, "\x7f" "ELF", 4) != 0) {
		errno = ENOEXEC;
		goto fail;
	}
	mfd = memfd_create("pkg-native", MFD_CLOEXEC);
	if (mfd < 0)
		goto fail;
	used = 0;
	while (used < elf_done) {
		ssize_t n = write(mfd, elf + used, elf_done - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			errno = EIO;
			goto fail;
		}
		used += (size_t)n;
	}
	(void)lseek(mfd, 0, SEEK_SET);
	free(elf);
	zip_discard(archive);
	close(afd);
	return mfd;
fail:
	saved = errno;
	free(elf);
	if (zf)
		(void)zip_fclose(zf);
	if (archive)
		zip_discard(archive);
	free(buf);
	if (mfd >= 0)
		close(mfd);
	if (afd >= 0)
		close(afd);
	errno = saved;
	return -1;
}

static bool mime_matches(const char *pattern, const char *mime)
{
	const char *pslash, *mslash;

	if (!pattern || !mime)
		return false;
	if (!strcmp(pattern, "*/*") || !strcmp(pattern, mime))
		return true;
	pslash = strchr(pattern, '/');
	mslash = strchr(mime, '/');
	if (!pslash || !mslash)
		return false;
	if (!strcmp(pslash + 1, "*")) {
		size_t plen = (size_t)(pslash - pattern);

		return plen == (size_t)(mslash - mime) &&
		       !memcmp(pattern, mime, plen);
	}
	return false;
}

static bool json_array_has(const cJSON *arr, const char *needle)
{
	if (!arr || !cJSON_IsArray(arr) || !needle || !needle[0])
		return false;
	for (const cJSON *it = arr->child; it; it = it->next) {
		if (cJSON_IsString(it) && it->valuestring &&
		    !strcmp(it->valuestring, needle))
			return true;
	}
	return false;
}

static bool filter_data_matches(
	const cJSON *data_arr, const char *mime, const char *scheme,
	const char *host, const char *path
)
{
	bool need_data = (mime && mime[0]) || (scheme && scheme[0]) ||
		(host && host[0]) || (path && path[0]);

	if (!data_arr || !cJSON_IsArray(data_arr) || !data_arr->child)
		return !need_data;
	if (!need_data)
		return true;
	for (const cJSON *d = data_arr->child; d; d = d->next) {
		const cJSON *v;
		bool ok = true;

		v = cJSON_GetObjectItem(d, "mime");
		if (mime && mime[0]) {
			if (!v || !cJSON_IsString(v) ||
			    !mime_matches(v->valuestring, mime))
				ok = false;
		}
		v = cJSON_GetObjectItem(d, "scheme");
		if (ok && scheme && scheme[0]) {
			if (!v || !cJSON_IsString(v) ||
			    strcmp(v->valuestring, scheme) != 0)
				ok = false;
		}
		v = cJSON_GetObjectItem(d, "host");
		if (ok && host && host[0]) {
			if (!v || !cJSON_IsString(v) ||
			    strcmp(v->valuestring, host) != 0)
				ok = false;
		}
		v = cJSON_GetObjectItem(d, "pathPrefix");
		if (ok && path && path[0]) {
			if (!v || !cJSON_IsString(v) ||
			    strncmp(path, v->valuestring,
				    strlen(v->valuestring)) != 0)
				ok = false;
		}
		if (ok)
			return true;
	}
	return false;
}

static bool intent_matches_filters(
	const char *filters_text, const char *action, const char *category,
	const char *mime, const char *scheme, const char *host,
	const char *path
)
{
	cJSON *arr;
	bool matched = false;

	if (!filters_text || !filters_text[0] || !action || !action[0])
		return false;
	arr = cJSON_Parse(filters_text);
	if (!arr || !cJSON_IsArray(arr)) {
		cJSON_Delete(arr);
		return false;
	}
	for (const cJSON *f = arr->child; f; f = f->next) {
		const cJSON *actions = cJSON_GetObjectItem(f, "actions");
		const cJSON *cats = cJSON_GetObjectItem(f, "categories");
		const cJSON *data = cJSON_GetObjectItem(f, "data");

		if (!json_array_has(actions, action))
			continue;
		if (category && category[0] && !json_array_has(cats, category))
			continue;
		if (!filter_data_matches(data, mime, scheme, host, path))
			continue;
		matched = true;
		break;
	}
	cJSON_Delete(arr);
	return matched;
}

static bool component_allowed(
	int bus,const pkgd_record*records,size_t count,uid_t caller,
	const pkgd_record*record,bool exported,const char*permission
)
{
	bool granted=!permission||!permission[0];
	if(!caller||caller==record->owner||caller==record->runtime)return true;
	if(!exported)return false;
	if(granted)return true;
	for(size_t i=0;i<count;i++)
		if(records[i].runtime==caller)
			granted=pkgd_permission_granted(bus,records[i].manifest.id,permission);
	return granted;
}

#ifdef PKGD_TEST
int pkgd_test_component_policy(uid_t caller,uid_t owner,uid_t runtime,
	bool exported,bool granted){
	pkgd_record records[1]={0};
	pkgd_record record={0};
	record.owner=owner;
	record.runtime=runtime;
	records[0].runtime=caller;
	return component_allowed(-1,records,ARRAY_SIZE(records),caller,&record,
		exported,granted?NULL:PKGD_PERMISSION_NETWORK);
}
#endif

static int package_spawn_headless(
	int bus, const pkgd_record *record, const char *mode_flag,
	const char *entry_path, const char *extra_arg, uid_t caller
)
{
	uid_t uid;
	gid_t gid;
	char root_path[PKGD_PATH_MAX], fd_text[24], uid_text[24], gid_text[24];
	char cgroup[PKGD_PATH_MAX];
	char appns[CONF_PATH_MAX], allowed[1024];
	char *args[11];
	int rootfd = -1, result = -1, ready[2] = {-1, -1};
	int dropped[2] = {-1, -1}, executed[2] = {-1, -1};
	pid_t child;
	struct stat st;
	pkgd_manifest *verified;
	gui_desktop_entry desktop={0};

	launch_reap();
	if (child_count >= PKGD_MAX) {
		errno = EAGAIN;
		return -1;
	}
	if(!headless_admit(caller)){
		char step[96];
		snprintf(step,sizeof(step),"headless limit caller=%u active=%u",
			(unsigned)caller,headless_count(caller));
		report_error(step,EAGAIN);
		errno=EAGAIN;
		return -1;
	}
	if (!entry_path || entry_path[0] != '/') {
		errno = EINVAL;
		return -1;
	}
	if (format(root_path, sizeof(root_path), "%s/%s",
		   PKGD_STORE, record->root) < 0)
		return -1;
	rootfd = open(root_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (rootfd < 0)
		return -1;
	if (fstat(rootfd, &st) < 0 || st.st_uid != 0) {
		errno = EACCES;
		goto done;
	}
	verified = verified_manifest(bus, record);
	if (!verified)
		goto done;
	desktop=verified->desktop;
	free(verified);
	if (package_principal(record, &desktop, &uid, &gid) < 0)
		goto done;
	if (format(fd_text, sizeof(fd_text), "%d", 3) < 0 ||
	    format(uid_text, sizeof(uid_text), "%u", (unsigned int)uid) < 0 ||
	    format(gid_text, sizeof(gid_text), "%u", (unsigned int)gid) < 0 ||
	    app_namespace_name(record->manifest.id, appns, sizeof(appns)) < 0) {
		errno = EINVAL;
		goto done;
	}
	if (pkgd_network_allowlist(bus, allowed, sizeof(allowed)) < 0)
		allowed[0] = '\0';
	args[0] = "/bin/apphost";
	args[1] = (char *)mode_flag;
	args[2] = fd_text;
	args[3] = (char *)entry_path;
	args[4] = (char *)record->manifest.id;
	args[5] = (char *)record->manifest.id;
	args[6] = uid_text;
	args[7] = gid_text;
	args[8] = allowed;
	args[9] = (char *)(extra_arg ? extra_arg : "5000");
	args[10] = NULL;
	if (pipe2(ready, O_CLOEXEC) < 0 || pipe2(dropped, O_CLOEXEC) < 0 ||
	    pipe2(executed, O_CLOEXEC) < 0)
		goto done;
	child = fork();
	if (child < 0)
		goto done;
	if (!child) {
		char byte;
		int error;
		char *const empty_env[] = {NULL};

		close(ready[1]);
		close(dropped[0]);
		close(executed[0]);
		int drop_error=package_drop_privileges(uid,gid,
			package_effective_desktop(record,&desktop));
		if(drop_error){errno=drop_error;launch_fail(executed[1]);}
		if(signal(SIGPIPE,SIG_DFL)==SIG_ERR)launch_fail(executed[1]);
		if (write(dropped[1], "x", 1) != 1)
			_exit(127);
		close(dropped[1]);
		struct pollfd waiting = {.fd = ready[0], .events = POLLIN};

		if (poll(&waiting, 1, 15000) <= 0 ||
		    read(ready[0], &byte, 1) != 1)
			launch_fail(executed[1]);
		if (dup2(rootfd, 3) < 0 || fcntl(3, F_SETFD, 0) < 0 ||
		    dup2(executed[1], 4) < 0 || fcntl(4, F_SETFD, 0) < 0)
			launch_fail(executed[1]);
		if (close_range(5, ~0U, 0) < 0)
			launch_fail(4);
		execve(args[0], args, empty_env);
		error = errno ? errno : EIO;
		(void)write(4, &error, sizeof(error));
		_exit(127);
	}
	close(ready[0]);
	ready[0] = -1;
	close(dropped[1]);
	dropped[1] = -1;
	close(executed[1]);
	executed[1] = -1;
	{
		struct pollfd idp = {.fd = dropped[0], .events = POLLIN};
		char byte;

		if (poll(&idp, 1, 15000) <= 0 ||
		    read(dropped[0], &byte, 1) != 1) {
			(void)child_stop(child, true);
			errno = EACCES;
			goto done;
		}
	}
	close(dropped[0]);
	dropped[0] = -1;
	if (app_cgroup_create(child,record->manifest.id,cgroup,sizeof(cgroup))<0){
		int saved=errno;
		(void)child_stop(child,true);
		errno=saved;
		goto done;
	}
	if (conf_namespace_register_client_for(bus, child, uid,
					       record->runtime, appns) < 0) {
		int saved = errno;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		errno = saved;
		goto done;
	}
	if (write(ready[1], "x", 1) != 1) {
		int saved = errno;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		(void)conf_namespace_unregister_client(bus, child, uid);
		errno = saved;
		goto done;
	}
	close(ready[1]);
	ready[1] = -1;
	{
		struct pollfd ep = {.fd = executed[0], .events = POLLIN};
		int exec_error = 0;
		ssize_t er;

		if (poll(&ep, 1, 15000) <= 0) {
			(void)app_cgroup_stop(cgroup,true);
			(void)child_stop(child, true);
			(void)conf_namespace_unregister_client(bus, child, uid);
			errno = EIO;
			goto done;
		}
		er = read(executed[0], &exec_error, sizeof(exec_error));
		if (er != sizeof(exec_error) || exec_error) {
			int saved = er == sizeof(exec_error) && exec_error ?
				exec_error : EIO;

			(void)app_cgroup_stop(cgroup,true);
			(void)child_stop(child, true);
			(void)conf_namespace_unregister_client(bus, child, uid);
			errno = saved;
			goto done;
		}
	}
	if (child_count >= PKGD_MAX) {
		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child,true);
		errno=EAGAIN;
		goto done;
	}
	children[child_count]=(launch_child){.pid=child,.args=-1};
	children[child_count].owner=record->owner;
	children[child_count].caller=caller;
	children[child_count].runtime=record->runtime;
	children[child_count].uid=uid;
	children[child_count].package_generation=record->manifest.code;
	children[child_count].instance=++next_instance;
	snprintf(children[child_count].id,sizeof(children[child_count].id),"%s",
		record->manifest.id);
	snprintf(children[child_count].activity,sizeof(children[child_count].activity),"%s",
		entry_path);
	snprintf(children[child_count].mode,sizeof(children[child_count].mode),"%s",
		mode_flag);
	snprintf(children[child_count].cgroup,sizeof(children[child_count].cgroup),"%s",
		cgroup);
	app_child_track(child,uid);
	(void)app_event(&children[child_count],"starting");
	(void)app_event(&children[child_count],"running");
	child_count++;
	result = 0;
done:
	if (rootfd >= 0)
		close(rootfd);
	if (ready[0] >= 0)
		close(ready[0]);
	if (ready[1] >= 0)
		close(ready[1]);
	if (dropped[0] >= 0)
		close(dropped[0]);
	if (dropped[1] >= 0)
		close(dropped[1]);
	if (executed[0] >= 0)
		close(executed[0]);
	if (executed[1] >= 0)
		close(executed[1]);
	return result;
}

/* Launch arguments come from any caller: plain data only, no descriptors. */
static bool launch_args_plain(ipcbus_view value){
	switch(ipcbus_view_type(value)){
	case IPCBUS_TYPE_NULL:case IPCBUS_TYPE_BOOL:case IPCBUS_TYPE_INTEGER:
	case IPCBUS_TYPE_NUMBER:case IPCBUS_TYPE_STRING:return true;
	case IPCBUS_TYPE_ARRAY:case IPCBUS_TYPE_MAP:
		for(size_t i=0;i<ipcbus_view_count(value);i++)
			if(!launch_args_plain(ipcbus_view_at(value,i)))return false;
		return true;
	default:return false;
	}
}

static int launch_args_check(ipcbus_view args){
	ipcbus_type type=ipcbus_view_type(args);
	if(!args.at||ipcbus_view_is_null(args))return 0;
	if(type!=IPCBUS_TYPE_ARRAY&&type!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(ipcbus_view_size(args)>PKGD_LAUNCH_ARGS_MAX||
	   ipcbus_view_depth(args)>PKGD_LAUNCH_ARGS_DEPTH){errno=E2BIG;return -1;}
	if(!launch_args_plain(args)){errno=EINVAL;return -1;}
	return 0;
}

static const char*launch_args_string(ipcbus_view args,size_t index){
	size_t length=0;
	const char*value=ipcbus_view_string(ipcbus_view_at(args,index),&length);
	if(!value||strlen(value)!=length)return NULL;
	for(size_t i=0;i<length;i++)if((unsigned char)value[i]<' '||value[i]==0x7f)return NULL;
	return value;
}

/* A session is named after its display. */
static int64_t launch_session_display(const char*session){
	char*end;
	unsigned long long value;
	if(!session[0]||session[strspn(session,"0123456789")])return -1;
	errno=0;value=strtoull(session,&end,10);
	return errno||*end||value>WINDOW_OUTPUT_INDEX_MAX?-1:(int64_t)value;
}

/* Only the one way a number is written, as esysmgr names its groups after it. */
static int64_t launch_display_number(const char*display,size_t length){
	if(strlen(display)!=length||(length>1&&display[0]=='0'))return -1;
	return launch_session_display(display);
}

static const char*launch_option_type(const pkgd_activity*activity,const char*name,size_t length){
	for(size_t i=0;i<activity->launch_argument_count;i++){
		const pkgd_launch_argument*argument=activity->launch_arguments+i;
		if(strlen(argument->name)==length&&!memcmp(argument->name,name,length))return argument->type;
	}
	return "none";
}

/* Whether name is only the start of an option for the display, which getopt_long() would take for it. */
static bool launch_display_abbreviated(const pkgd_activity*activity,const char*name,size_t length){
	bool display=false;
	for(size_t i=0;i<activity->launch_argument_count;i++){
		const pkgd_launch_argument*argument=activity->launch_arguments+i;
		size_t full=strlen(argument->name);
		if(full<length||memcmp(argument->name,name,length))continue;
		if(full==length)return false;
		if(!strcmp(argument->type,"display"))display=true;
	}
	return display;
}

/*
 * The display that args ask for with an option declared as one, else -1. They
 * are read as getopt_long() reads them, so options may follow other arguments,
 * up to "--". What is not declared counts as an option without a value, but an
 * abbreviated option for the display is an error.
 */
static int launch_args_display(const pkgd_activity*activity,ipcbus_view args,int64_t*display){
	size_t declared=0,count;
	*display=-1;
	while(declared<activity->launch_argument_count&&
		strcmp(activity->launch_arguments[declared].type,"display"))declared++;
	if(declared==activity->launch_argument_count||!args.at||ipcbus_view_type(args)!=IPCBUS_TYPE_ARRAY)return 0;
	count=ipcbus_view_count(args);
	for(size_t at=0;at<count;at++){
		const char*text=ipcbus_view_string(ipcbus_view_at(args,at),NULL),*type="none",*value=NULL;
		int64_t number;
		if(!text||text[0]!='-'||!text[1])continue;
		if(!strcmp(text,"--"))break;
		if(text[1]=='-'){
			size_t length=strcspn(text,"=");
			if(launch_display_abbreviated(activity,text,length)){errno=EINVAL;return -1;}
			type=launch_option_type(activity,text,length);
			if(text[length])value=text+length+1U;
		}else for(const char*flag=text+1;*flag;flag++){
			const char name[]={'-',*flag};
			type=launch_option_type(activity,name,sizeof(name));
			if(!strcmp(type,"none"))continue;
			if(flag[1])value=flag+1;
			break;
		}
		if(!strcmp(type,"none"))continue;
		if(!value&&++at<count)value=launch_args_string(args,at);
		if(strcmp(type,"display"))continue;
		number=value?launch_display_number(value,strlen(value)):-1;
		if(number<0||(*display>=0&&*display!=number)){errno=EINVAL;return -1;}
		*display=number;
	}
	return 0;
}

/* Another package may only use the options in the manifest, each of them once. */
static int launch_args_declared(const pkgd_activity*activity,ipcbus_view args){
	bool seen[PKGD_LAUNCH_ARGUMENT_MAX]={0};
	size_t count=args.at&&!ipcbus_view_is_null(args)?ipcbus_view_count(args):0;
	if(count&&ipcbus_view_type(args)!=IPCBUS_TYPE_ARRAY)goto refuse;
	for(size_t at=0;at<count;at++){
		const char*option=launch_args_string(args,at),*value;
		size_t i=0;
		if(!option)goto refuse;
		while(i<activity->launch_argument_count&&strcmp(activity->launch_arguments[i].name,option))i++;
		if(i==activity->launch_argument_count||seen[i])goto refuse;
		seen[i]=true;
		if(!strcmp(activity->launch_arguments[i].type,"none"))continue;
		if(++at>=count||!(value=launch_args_string(args,at))||!value[0]||value[0]=='-')goto refuse;
		if(!strcmp(activity->launch_arguments[i].type,"display")&&
		   launch_display_number(value,strlen(value))<0)goto refuse;
		if(strcmp(activity->launch_arguments[i].type,"path"))continue;
		if(value[0]!='/'||strlen(value)>=PATH_MAX||strstr(value,"/../"))goto refuse;
		if(strlen(value)>=3U&&!strcmp(value+strlen(value)-3U,"/.."))goto refuse;
	}
	return 0;
refuse:
	errno=EINVAL;
	return -1;
}

/* Whether caller is a system package that asks for permission and was granted it. */
static bool system_package_granted(int bus,const pkgd_record*records,size_t count,uid_t caller,
	const char*permission){
	for(size_t i=0;i<count;i++){
		const pkgd_record*record=records+i;
		if(record->runtime!=caller)continue;
		if(!record->registered||!record->system_package)return false;
		for(size_t j=0;j<record->manifest.permission_use_count;j++)
			if(!strcmp(record->manifest.permission_uses[j],permission))
				return pkgd_permission_granted(bus,record->manifest.id,permission);
		return false;
	}
	return false;
}

static int launch_target_check(const pkgd_record*record,const pkgd_activity*activity,ipcbus_view args){
	if(!record->system_package||!activity->exported||!activity->launcher||activity->permission[0]){
		errno=EACCES;
		return -1;
	}
	return launch_args_declared(activity,args);
}

#ifdef PKGD_TEST
bool pkgd_test_system_granted(uid_t caller,bool system,const char*uses,const char*permission){
	pkgd_record*record=calloc(1,sizeof(*record));
	int bus=ipcbus_create();
	bool allowed=false;
	if(record&&bus>=0){
		record->registered=true;
		record->system_package=system;
		record->runtime=PKGD_APP_UID_BASE;
		strcpy(record->manifest.id,"hello-world");
		strcpy(record->manifest.permission_uses[0],uses);
		record->manifest.permission_use_count=1;
		allowed=system_package_granted(bus,record,1,caller,permission);
	}
	if(bus>=0)ipcbus_destroy(bus);
	free(record);
	return allowed;
}

int pkgd_test_launch_target(const pkgd_activity*activity,bool system,const char*const*args,size_t count){
	pkgd_record record={.system_package=system};
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int error=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<count;i++)ipcbus_write_string(&writer,args[i]);
	ipcbus_write_array_end(&writer);
	if(ipcbus_writer_finish(&writer,&data,&length)<0||
	   launch_target_check(&record,activity,ipcbus_view_root(data,length,NULL))<0)error=errno;
	ipcbus_writer_fini(&writer);
	return error;
}
#endif

/* Without arguments the application gets an empty array. */
static int launch_args_send(int fd,ipcbus_view args){
	ipcbus_writer writer;const void*data;size_t length;int result=-1;
	ipcbus_writer_init(&writer,NULL,0);
	if(args.at&&!ipcbus_view_is_null(args))ipcbus_write_view(&writer,args);
	else{ipcbus_write_array_begin(&writer);ipcbus_write_array_end(&writer);}
	if(ipcbus_writer_finish(&writer,&data,&length)<0)goto done;
	if(length>PKGD_LAUNCH_ARGS_MESSAGE_MAX){errno=E2BIG;goto done;}
	if(send(fd,data,length,MSG_DONTWAIT|MSG_NOSIGNAL)==(ssize_t)length)result=0;
done:
	{int saved=errno;ipcbus_writer_fini(&writer);errno=saved;}
	return result;
}

/* The desktop shell brings the window of pid, a child not reaped yet, to the front. */
static void launch_relaunched(int bus,pid_t pid,const char*id){
	ipcbus_writer event;
	uint64_t start;
	if(relaunched_channel<0)return;
	if(task_lookup_start_bus(bus,pid,&start)<0){report_error("relaunched process",errno);return;}
	ipcbus_writer_init(&event,NULL,0);
	ipcbus_write_map_begin(&event);
	ipcbus_write_key(&event,"pid");ipcbus_write_int(&event,pid);
	ipcbus_write_key(&event,"start_ns");ipcbus_write_int(&event,(int64_t)start);
	ipcbus_write_key(&event,"package");ipcbus_write_string(&event,id);
	ipcbus_write_map_end(&event);
	(void)ipcbus_send_channel_writer(relaunched_channel,&event);
	ipcbus_writer_fini(&event);
}

/*
 * A running activity that is not launched twice takes the arguments itself. A window
 * stays on its display, so on another one a singleTop activity starts once more, and
 * a singleTask one is EBUSY.
 */
static int launch_reuse(
	int bus,const pkgd_record*record,const pkgd_activity*activity,uint32_t display,ipcbus_view args,pid_t*pid
){
	const bool task=!strcmp(activity->launch_mode,"singleTask");
	bool elsewhere=false;
	if(!task&&strcmp(activity->launch_mode,"singleTop"))return 0;
	for(size_t i=0;i<child_count;i++){
		launch_child*child=&children[i];
		if(child->pid<=0||(child->args<0&&!child->adopted)||child->owner!=record->runtime||
		   child->package_generation!=(uint64_t)record->manifest.code||
		   strcmp(child->id,record->manifest.id)||strcmp(child->activity,activity->id))continue;
		if(child->display!=display){elsewhere=true;continue;}
		if(child->args<0){
			/* The way to its arguments ended with the pkgd that launched it. */
			launch_relaunched(bus,child->pid,child->id);
			if(args.at&&!ipcbus_view_is_null(args)&&ipcbus_view_count(args)){errno=EBUSY;return -1;}
			if(pid)*pid=child->pid;
			return 1;
		}
		if(launch_args_send(child->args,args)<0){
			/* It is closing; a new one starts instead. */
			if(errno==EPIPE||errno==ECONNRESET||errno==ENOTCONN)continue;
			return -1;
		}
		if(pid)*pid=child->pid;
		launch_relaunched(bus,child->pid,child->id);
		return 1;
	}
	if(!task||!elsewhere)return 0;
	errno=EBUSY;
	return -1;
}

#ifdef PKGD_TEST
/* A launch on display of an activity that runs on another or the same one: 1 when it is reused, or the error. */
int pkgd_test_launch_reuse(const char*mode,uint32_t running,uint32_t display){
	launch_child saved=children[0];
	size_t count=child_count;
	pkgd_record*record=calloc(1,sizeof(*record));
	pkgd_activity*activity=calloc(1,sizeof(*activity));
	int result=-ENOMEM;
	if(record&&activity){
		strcpy(record->manifest.id,"hello-world");
		strcpy(activity->id,"main");
		strlcpy(activity->launch_mode,mode,sizeof(activity->launch_mode));
		children[0]=(launch_child){.pid=getpid(),.args=-1,.adopted=true,.display=running};
		strcpy(children[0].id,record->manifest.id);
		strcpy(children[0].activity,activity->id);
		child_count=1;
		result=launch_reuse(-1,record,activity,display,(ipcbus_view){0},NULL);
		if(result<0)result=-errno;
		children[0]=saved;
		child_count=count;
	}
	free(record);
	free(activity);
	return result;
}
#endif

/* The session that the package with process pid is in, or "". */
static void launch_session(pid_t pid,char*session,size_t size){
	session[0]=0;
	for(size_t i=0;pid>0&&i<child_count;i++)
		if(children[i].pid==pid&&session_of_cgroup(children[i].cgroup,session,size)<0)
			strlcpy(session,children[i].session,size);
}

typedef struct launch_origin{
	/* The process that asks, or 0. */
	pid_t from;
	/* The display it asked for, or -1 for the one it is on. */
	int64_t display;
	/* The application ends with its first frame. */
	bool once;
}launch_origin;

/*
 * The window manager of each display serves whoever has a window there, so only
 * root may open one on a display that the caller is not on.
 */
static int launch_display(const launch_origin*origin,uid_t caller,const char*launched,int64_t*display){
	char cgroup[PKGD_PATH_MAX],session[24];
	int64_t own;
	strlcpy(session,launched,sizeof(session));
	if(!session[0]&&(origin->from<=0||app_cgroup_find(origin->from,cgroup,sizeof(cgroup))<0||
		session_of_cgroup(cgroup,session,sizeof(session))<0))session[0]=0;
	if((own=launch_session_display(session))<0)own=0;
	*display=origin->display<0?own:origin->display;
	if(!caller||*display==own)return 0;
	errno=EACCES;
	return -1;
}

/* The launch as args change it. They and the caller must not name two displays. */
static int launch_origin_args(launch_origin*origin,const pkgd_activity*activity,ipcbus_view args){
	int64_t display;
	if(launch_args_display(activity,args,&display)<0)return -1;
	if(display<0)return 0;
	if(origin->display>=0&&origin->display!=display){errno=EINVAL;return -1;}
	origin->display=display;
	return 0;
}

static int launch_display_present(int bus,int64_t display){
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	char path[40];
	int error;
	snprintf(path,sizeof(path),"/kernel/window/%lld",(long long)display);
	error=ipcbus_call_method(bus,path,"Caps",NULL,&reply)<0?errno:reply.status<0?-reply.status:0;
	ipcbus_result_release(bus,&reply);
	if(!error)return 0;
	errno=error==ENOENT?ENODEV:error;
	return -1;
}

static int package_launch(int bus,const char*id,const char*requested,uid_t uid,gid_t gid,const launch_origin*origin,
	ipcbus_view launch_args,int attach_fd,pid_t*out_pid,bool*out_reused){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;
	const pkgd_config*app=NULL;const char*activity=requested;
	const pkgd_activity*selected=NULL;
	uid_t owner;
	char activity_path[PKGD_PATH_MAX],root_path[PKGD_PATH_MAX];
	char fd_text[24],uid_text[24],gid_text[24],appns[CONF_PATH_MAX],cgroup[PKGD_PATH_MAX];
	char allowed[1024],display_text[24];char *args[13];
	size_t arg_count=0;
	int64_t display;
	int rootfd=-1,result=-1,ready[2]={-1,-1},dropped[2]={-1,-1};
	int executed[2]={-1,-1}, native_fd=-1, args_pair[2]={-1,-1};
	const bool delegated=attach_fd>=0;
	launch_origin asked=*origin;
	bool is_native=false;
	char app_env[PKGD_ACTIVITY_ID_MAX+32];
	gui_desktop_entry desktop={0};
	launch_child launch={.args=-1};
	pid_t child;
	uid_t caller=uid;
	launch_reap();
	if(out_pid)*out_pid=-1;
	if(out_reused)*out_reused=false;
	if(launch_args_check(launch_args)<0)goto done;
	if(index_load(&records,&count)<0||record_find(records,count,id,&record)<0)goto done;
	const bool other=uid&&record->owner!=uid;
	/* The user could open it in the launcher as well, and it runs as itself in any case. */
	if(other&&!system_package_granted(bus,records,count,uid,PKGD_PERMISSION_LAUNCH)){errno=EACCES;goto done;}
	owner=record->runtime;
	if(!record->registered||!(app=record_app(record))){errno=ENOENT;goto done;}
	if(!activity[0])activity=app->launcher;
	for(size_t i=0;i<record->manifest.activity_count;i++)
		if(!strcmp(record->manifest.activities[i].id,activity)){selected=&record->manifest.activities[i];break;}
	if(!selected||selected->view[0]!='/'){errno=EINVAL;goto done;}
	if(package_window_policy(record,selected)){errno=EPERM;goto done;}
	if(other&&launch_target_check(record,selected,launch_args)<0)goto done;
	launch_session(origin->from,launch.session,sizeof(launch.session));
	if(launch_origin_args(&asked,selected,launch_args)<0||
	   launch_display(&asked,caller,launch.session,&display)<0)goto done;
	if(caller&&caller!=record->owner&&caller!=record->runtime&&
		(!selected->exported||selected->permission[0])){
		if(!component_allowed(bus,records,count,caller,record,
			selected->exported,selected->permission)){
			errno=EACCES;
			goto done;
		}
	}
	if(asked.display>=0&&!delegated&&launch_display_present(bus,display)<0)goto done;
	if(!origin->once){
		int reused=launch_reuse(bus,record,selected,(uint32_t)display,launch_args,out_pid);
		if(reused){
			result=reused<0?-1:0;
			if(out_reused)*out_reused=!result;
			goto done;
		}
	}
	if(child_count>=PKGD_MAX){errno=EAGAIN;goto done;}
	if(format(activity_path,sizeof(activity_path),"%s",selected->view+1)<0||
	   format(root_path,sizeof(root_path),"%s/%s",PKGD_STORE,record->root)<0)goto done;
	rootfd=open(root_path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(rootfd<0)goto done;
	struct stat st;
	if(fstat(rootfd,&st)<0||st.st_uid!=0){errno=EACCES;goto done;}
	pkgd_manifest*verified=verified_manifest(bus,record);
	if(!verified)goto done;
	is_native = !strcmp(verified->runtime_kind, "native");
	desktop=verified->desktop;
	free(verified);
	if(package_principal(record,&desktop,&uid,&gid)<0)goto done;
	if (!is_native) {
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, args_pair) < 0 ||
		    launch_args_send(args_pair[0], launch_args) < 0)
			goto done;
	}
	if (is_native) {
		if (!record->system_package&&!record->signer[0]) {
			errno = EACCES;
			goto done;
		}
		native_fd = native_extract_memfd(rootfd, selected->view);
		if (native_fd < 0)
			goto done;
	}
	if(format(fd_text,sizeof(fd_text),"%d",3)<0||
	   format(uid_text,sizeof(uid_text),"%u",(unsigned)uid)<0||
	   format(gid_text,sizeof(gid_text),"%u",(unsigned)gid)<0||
	   format(display_text,sizeof(display_text),"%u",(unsigned)display)<0){errno=EINVAL;goto done;}
	if(pkgd_network_allowlist(bus,allowed,sizeof(allowed))<0)allowed[0]=0;
	args[arg_count++] = is_native ? (char *)record->manifest.id : "/bin/apphost";
	/* A native program of a package may know no options, so it gets them only when needed. */
	if (!is_native || display) {
		args[arg_count++] = "--display";
		args[arg_count++] = display_text;
	}
	if (origin->once)
		args[arg_count++] = "--once";
	if (is_native) {
		snprintf(app_env, sizeof(app_env),
			 "AUXILIARYOS_APPLICATION_ID=%s", record->manifest.id);
	} else {
		args[arg_count++] = fd_text;
		args[arg_count++] = activity_path;
		args[arg_count++] = (char *)record->manifest.id;
		args[arg_count++] = (char *)selected->id;
		args[arg_count++] = uid_text;
		args[arg_count++] = gid_text;
		args[arg_count++] = allowed;
	}
	args[arg_count] = NULL;
	if(app_namespace_name(id,appns,sizeof(appns))<0){errno=ENAMETOOLONG;goto done;}
	if(pipe2(ready,O_CLOEXEC)<0||pipe2(dropped,O_CLOEXEC)<0||
	   pipe2(executed,O_CLOEXEC)<0)goto done;
	child=fork();
	if(child<0)goto done;
	if(!child){
		char byte;int error;
		char*const empty_env[]={NULL};
		sigset_t inherited;
		close(ready[1]);close(dropped[0]);close(executed[0]);
		sigemptyset(&inherited);
		sigaddset(&inherited,SIGCHLD);
		if(sigprocmask(SIG_UNBLOCK,&inherited,NULL)<0)launch_fail(executed[1]);
		if(attach_fd>=0){
			if(write(attach_fd,"0",1)!=1)launch_fail(executed[1]);
			close(attach_fd);
		}
		if((error=package_drop_privileges(uid,gid,
			package_effective_desktop(record,&desktop)))){
			errno=error;launch_fail(executed[1]);
		}
		if(signal(SIGPIPE,SIG_DFL)==SIG_ERR)
			launch_fail(executed[1]);
		if(write(dropped[1],"x",1)!=1)_exit(127);
		close(dropped[1]);
		struct pollfd waiting={.fd=ready[0],.events=POLLIN};
		if(poll(&waiting,1,15000)<=0)launch_fail(executed[1]);
		if(read(ready[0],&byte,1)!=1)launch_fail(executed[1]);
		if(dup2(rootfd,3)<0||fcntl(3,F_SETFD,0)<0||
		   dup2(executed[1],4)<0||fcntl(4,F_SETFD,0)<0)
			launch_fail(executed[1]);
		if (is_native) {
			char *const native_env[] = {app_env, NULL};

			if (dup2(native_fd, 5) < 0 || fcntl(5, F_SETFD, 0) < 0)
				launch_fail(4);
			/* A successful exec closes this end; failures write errno below. */
			if (fcntl(4, F_SETFD, FD_CLOEXEC) < 0)
				launch_fail(4);
			if (close_range(6, ~0U, 0) < 0)
				launch_fail(4);
			(void)syscall(SYS_execveat, 5, "", args,
				      native_env, AT_EMPTY_PATH);
			error = errno ? errno : EIO;
			(void)write(4, &error, sizeof(error));
			_exit(127);
		}
		if(dup2(args_pair[1],5)<0||fcntl(5,F_SETFD,0)<0||
		   close_range(6,~0U,0)<0)launch_fail(4);
#ifdef PKGD_TEST
		if(test_hold_launch){
			error=0;
			if(write(4,&error,sizeof(error))!=sizeof(error))_exit(127);
			if(raise(SIGSTOP)<0)launch_fail(4);
		}
#endif
		execve(args[0],args,empty_env);
		error=errno?errno:EIO;
		(void)write(4,&error,sizeof(error));_exit(127);
	}
	if(attach_fd>=0){close(attach_fd);attach_fd=-1;}
	close(ready[0]);ready[0]=-1;close(dropped[1]);dropped[1]=-1;
	close(executed[1]);executed[1]=-1;
	struct pollfd identity={.fd=dropped[0],.events=POLLIN};char byte;
	if(poll(&identity,1,15000)<=0||read(dropped[0],&byte,1)!=1){
		(void)child_stop(child,true);errno=EACCES;goto done;
	}
	close(dropped[0]);dropped[0]=-1;
	if((delegated?app_cgroup_find(child,cgroup,sizeof(cgroup)):
		app_cgroup_create(child,id,cgroup,sizeof(cgroup)))<0){
		int saved=errno;(void)child_stop(child,true);errno=saved;goto done;
	}
	if(admit_desktop_task(bus,child,uid,id)<0){
		int saved=errno;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child,true);
		errno=saved;
		goto done;
	}
	launch.pid=child;
	launch.owner=launch.runtime=owner;
	launch.uid=uid;
	launch.display=(uint32_t)display;
	launch.package_generation=record->manifest.code;
	strlcpy(launch.id,id,sizeof(launch.id));
	strlcpy(launch.cgroup,cgroup,sizeof(launch.cgroup));
	strlcpy(launch.activity,selected->id,sizeof(launch.activity));
	strlcpy(launch.mode,selected->launch_mode,sizeof(launch.mode));
	if(delegated&&(launch_scope(cgroup,&launch.scope)<0||launch_record_write(bus,&launch)<0)){
		int saved=errno;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child,true);
		errno=saved;
		goto done;
	}
	if (conf_namespace_register_client_for(bus, child, uid, owner, appns) < 0) {
		int saved = errno;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		errno = saved;
		goto done;
	}
	if (write(ready[1], "x", 1) != 1) {
		int saved = errno;

		(void)child_stop(child, true);
		(void)app_cgroup_stop(cgroup,true);
		(void)conf_namespace_unregister_client(bus, child, uid);
		errno = saved;
		goto done;
	}
	close(ready[1]);
	ready[1] = -1;
	struct pollfd execution = {.fd = executed[0], .events = POLLIN};
	int exec_error = 0;
	ssize_t exec_read;
	if (poll(&execution, 1, 15000) <= 0) {
		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		(void)conf_namespace_unregister_client(bus, child, uid);
		errno = EACCES;
		goto done;
	}
	exec_read = read(executed[0], &exec_error, sizeof(exec_error));
	if (exec_read < 0) {
		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		(void)conf_namespace_unregister_client(bus, child, uid);
		errno = EACCES;
		goto done;
	}
	/* Native success is EOF: FD_CLOEXEC closed the pipe after execveat. */
	if (!(is_native && exec_read == 0) &&
		(exec_read != sizeof(exec_error) || exec_error)) {
		int saved = exec_read == sizeof(exec_error) ? exec_error : EIO;

		(void)app_cgroup_stop(cgroup,true);
		(void)child_stop(child, true);
		(void)conf_namespace_unregister_client(bus, child, uid);
		errno = saved;
		goto done;
	}
	close(executed[0]);executed[0]=-1;
	app_child_track(child,uid);
	launch_child *launched=&children[child_count];
	*launched=launch;
	launch.scope=0;
	launched->args=args_pair[0];
	args_pair[0]=-1;
	launched->instance=++next_instance;
	child_count++;
	(void)app_event(launched,"starting");
	(void)app_event(launched,"running");
	app_child_event=0;
	if(out_pid)*out_pid=child;
	result=0;
done:
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(dropped[0]>=0)close(dropped[0]);
	if(dropped[1]>=0)close(dropped[1]);
	if(executed[0]>=0)close(executed[0]);
	if(executed[1]>=0)close(executed[1]);
	if(attach_fd>=0)close(attach_fd);
	launch_record_remove(launch.scope);
	if(rootfd>=0)close(rootfd);
	if (native_fd >= 0)
		close(native_fd);
	if (args_pair[0] >= 0)
		close(args_pair[0]);
	if (args_pair[1] >= 0)
		close(args_pair[1]);
	free(records);return result;
}

static int32_t reply_records(ipcbus_call*call,const pkgd_record*records,size_t count,bool apps,uid_t uid){
	ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);ipcbus_write_array_begin(&writer);
	if (apps) {
		USER_INITDATA_FOREACH(USER_INITDATA_PKGD_APP, item) {
			const struct pkgd_builtin *app = item->value;
			char entry[PKGD_PATH_MAX];

			/* An image with a package in its place has no entry for it. */
			if (format(entry, sizeof(entry), "/kifs/share/auxiliaryos/apps/%s.desktop", app->id) < 0 ||
			    access(entry, F_OK) < 0)
				continue;
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer, "id");
			ipcbus_write_string(&writer, app->id);
			ipcbus_write_key(&writer, "builtin");
			ipcbus_write_bool(&writer, true);
			ipcbus_write_map_end(&writer);
		}
	}
	for(size_t i=0;i<count;i++){
		const pkgd_record*record=records+i;
		if (pkgd_builtin_find(record->manifest.id))
			continue;
		if(uid&&record->owner!=uid)continue;
		const pkgd_config*app=record_app(record);
		if(apps&&(!app||!record->registered))continue;
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,record->manifest.id);
		if(record->broken){ipcbus_write_key(&writer,"disabled");ipcbus_write_bool(&writer,true);}
		ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,record->manifest.name);
		ipcbus_write_key(&writer,"version");ipcbus_write_string(&writer,record->manifest.version_text);
		ipcbus_write_key(&writer,"code");ipcbus_write_int(&writer,record->manifest.code);
		ipcbus_write_key(&writer,"sha256");ipcbus_write_string(&writer,record->hash);
		ipcbus_write_key(&writer,"type");
		ipcbus_write_string(&writer,pkgd_config_type_name(app?PKGD_CONFIG_APP:
			record->manifest.config_count?record->manifest.configs[0].type:PKGD_CONFIG_NONE));
		ipcbus_write_key(&writer,"icon");ipcbus_write_string(&writer,record->manifest.icon);
		char package_path[PKGD_PATH_MAX];
		if(format(package_path,sizeof(package_path),"%s/%s",PKGD_STORE,record->root)<0){
			ipcbus_writer_fini(&writer);return -EINVAL;
		}
		ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,package_path);
		if(app){
			char command[PKGD_PATH_MAX],descriptor[PKGD_PATH_MAX];
			if(format(command,sizeof(command),"/bin/pkgd pkg launch %s %s",record->manifest.id,app->launcher)<0||
			   record_path(record,"application.desktop",descriptor,sizeof(descriptor))<0){
				ipcbus_writer_fini(&writer);return -EINVAL;
			}
			ipcbus_write_key(&writer,"exec");ipcbus_write_string(&writer,command);
			ipcbus_write_key(&writer,"activity");ipcbus_write_string(&writer,app->launcher);
			ipcbus_write_key(&writer,"descriptor");ipcbus_write_string(&writer,descriptor);
		}
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	int result=ipcbus_reply_writer(call,0,&writer);ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t method_locked(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL;char id[PKGD_ACTIVITY_ID_MAX],activity[PKGD_ACTIVITY_ID_MAX];
	size_t count=0;int32_t result=-ENOSYS;enum pkgd_method operation=(enum pkgd_method)(uintptr_t)opaque;
	ipcbus_message caller;
	if(!call||!msg)return -EINVAL;
	caller=*msg;
	caller.uid=package_caller(msg);
	if(caller.uid==PKGD_CALLER_UNKNOWN)return -EACCES;
	msg=&caller;
	if(operation==PKGD_METHOD_LIST){
		result=index_load(&records,&count)<0?-errno:reply_records(call,records,count,false,msg->uid);
		goto done;
	}
	if(operation==PKGD_METHOD_INSTALL){
		if(!pkgd_installer(policy_bus(bus),msg->uid))return -EACCES;
		bool override=false;ipcbus_view value=ipcbus_view_get(msg->value,"override");
		if(value.at&&!ipcbus_view_bool(value,&override))return -EINVAL;
		if(override&&msg->uid)return -EPERM;
		int fd=ipcbus_view_take_fd(ipcbus_view_get(msg->value,"fd"));
		if(fd<0)return -EINVAL;
		result=install_fd(bus,msg->uid,msg->gid,fd,override)<0?-errno:0;close(fd);
		return result;
	}
	if(operation==PKGD_METHOD_REMOVE){
		if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||!pkgd_identifier_valid(id))return -EINVAL;
		return remove_id(bus,msg->uid,id)<0?-errno:0;
	}
	if(operation==PKGD_METHOD_CHECK_DRIVING){
		pkgd_record*record;char hash[65];int64_t seat,output;
		if(msg->uid)return -EACCES;
		if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||!pkgd_identifier_valid(id)||
		   text(ipcbus_view_get(msg->value,"activity"),activity,sizeof(activity),true)<0||!pkgd_identifier_valid(activity)||
		   text(ipcbus_view_get(msg->value,"sha256"),hash,sizeof(hash),true)<0||!hash_valid(hash)||
		   !ipcbus_view_int(ipcbus_view_get(msg->value,"seat"),&seat)||seat<0||seat>UINT32_MAX||
		   !ipcbus_view_int(ipcbus_view_get(msg->value,"output"),&output)||output<0||output>WINDOW_OUTPUT_INDEX_MAX)return -EINVAL;
		result=index_load(&records,&count)<0||record_find(records,count,id,&record)<0?
			   -errno:check_driving(bus,record,activity,hash,car_state(ipcbus_view_get(msg->value,"state"),seat,output));
		goto done;
	}
	if(operation==PKGD_METHOD_LAUNCH){
		if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||
		   text(ipcbus_view_get(msg->value,"activity"),activity,sizeof(activity),false)<0||
		   !pkgd_identifier_valid(id)||(activity[0]&&!pkgd_identifier_valid(activity)))return -EINVAL;
		launch_origin origin={.from=msg->tgid,.display=-1};
		ipcbus_view display=ipcbus_view_get(msg->value,"display"),once=ipcbus_view_get(msg->value,"once");
		if((display.at&&(!ipcbus_view_int(display,&origin.display)||origin.display<0||
			origin.display>WINDOW_OUTPUT_INDEX_MAX))||(once.at&&!ipcbus_view_bool(once,&origin.once)))return -EINVAL;
		return package_launch(bus,id,activity,msg->uid,msg->gid,&origin,
			ipcbus_view_get(msg->value,"args"),-1,NULL,NULL)<0?-errno:0;
	}
	if(operation==PKGD_METHOD_STOP){
		bool force=false;
		(void)ipcbus_view_bool(ipcbus_view_get(msg->value,"force"),&force);
		if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||
		   !pkgd_identifier_valid(id))return -EINVAL;
		/* Nobody can tell whose package it is then, but none may run either. */
		if(store_unavailable){
			result=msg->uid?-EACCES:app_uids_quiesce(PKGD_APP_UID_BASE,PKGD_APP_UID_END)<0?-errno:0;
			goto done;
		}
		pkgd_record*record=NULL;
		if(index_load(&records,&count)<0||record_find(records,count,id,&record)<0){result=-errno;goto done;}
		result=msg->uid&&record->owner!=msg->uid?-EACCES:package_stop(id,force)<0?-errno:0;
		goto done;
	}
	if(operation==PKGD_METHOD_CLEAR){
		if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||
		   !pkgd_identifier_valid(id))return -EINVAL;
		pkgd_record*record=NULL;
		if(index_load(&records,&count)<0||record_find(records,count,id,&record)<0){result=-errno;goto done;}
		bool kept=false;
		result=msg->uid&&record->owner!=msg->uid?-EACCES:package_clear(id,&kept)<0?-errno:0;
		if(result)goto done;
		ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"settingsKept");ipcbus_write_bool(&writer,kept);ipcbus_write_map_end(&writer);
		result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
		ipcbus_writer_fini(&writer);
		goto done;
	}
	if (operation == PKGD_METHOD_RESOLVE_INTENT) {
		char action[PKGD_FILTER_ACTION_MAX];
		char category[PKGD_FILTER_CATEGORY_MAX];
		char mime[PKGD_FILTER_MIME_MAX];
		char scheme[PKGD_FILTER_SCHEME_MAX];
		char host[PKGD_FILTER_HOST_MAX];
		char path[PKGD_FILTER_PATH_MAX];
		ipcbus_writer writer;

		if (text(ipcbus_view_get(msg->value, "action"),
			 action, sizeof(action), true) < 0 ||
		    text(ipcbus_view_get(msg->value, "category"),
			 category, sizeof(category), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "mime"),
			 mime, sizeof(mime), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "scheme"),
			 scheme, sizeof(scheme), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "host"),
			 host, sizeof(host), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "path"),
			 path, sizeof(path), false) < 0)
			return -EINVAL;
		if (index_load(&records, &count) < 0) {
			result = -errno;
			goto done;
		}
		ipcbus_writer_init(&writer, NULL, 0);
		ipcbus_write_array_begin(&writer);
		for (size_t i = 0; i < count; i++) {
			const pkgd_record *rec = &records[i];

			if (!rec->registered)
				continue;
			if (msg->uid && rec->owner != msg->uid)
				continue;
			for (size_t j = 0; j < rec->manifest.activity_count; j++) {
				const pkgd_activity *act =
					&rec->manifest.activities[j];

				if (msg->uid && rec->owner != msg->uid &&
				    !act->exported)
					continue;
				if (!intent_matches_filters(
					act->filters_json, action, category,
					mime, scheme, host, path))
					continue;
				ipcbus_write_map_begin(&writer);
				ipcbus_write_key(&writer, "id");
				ipcbus_write_string(&writer, rec->manifest.id);
				ipcbus_write_key(&writer, "activity");
				ipcbus_write_string(&writer, act->id);
				ipcbus_write_key(&writer, "name");
				ipcbus_write_string(&writer, rec->manifest.name);
				ipcbus_write_key(&writer, "runtime");
				ipcbus_write_string(&writer,
						    rec->manifest.runtime_kind);
				ipcbus_write_key(&writer, "exported");
				ipcbus_write_bool(&writer, act->exported);
				ipcbus_write_map_end(&writer);
			}
		}
		ipcbus_write_array_end(&writer);
		result = ipcbus_reply_writer(call, 0, &writer) < 0 ? -errno : 0;
		ipcbus_writer_fini(&writer);
		goto done;
	}
	if (operation == PKGD_METHOD_START_SERVICE) {
		char svc_id[PKGD_ACTIVITY_ID_MAX];
		char idle_buf[24];
		pkgd_record *record = NULL;
		const pkgd_service_entry *svc = NULL;

		if (text(ipcbus_view_get(msg->value, "id"),
			 id, sizeof(id), true) < 0 ||
		    text(ipcbus_view_get(msg->value, "service"),
			 svc_id, sizeof(svc_id), true) < 0 ||
		    !pkgd_identifier_valid(id) ||
		    !pkgd_identifier_valid(svc_id))
			return -EINVAL;
		if (index_load(&records, &count) < 0 ||
		    record_find(records, count, id, &record) < 0) {
			result = -errno;
			goto done;
		}
		if (!record->registered) {
			result = -ENOENT;
			goto done;
		}
		for (size_t i = 0; i < record->manifest.service_count; i++) {
			if (!strcmp(record->manifest.services[i].id, svc_id)) {
				svc = &record->manifest.services[i];
				break;
			}
		}
		if (!svc) {
			result = -ENOENT;
			goto done;
		}
		if (!component_allowed(bus,records,count,msg->uid,record,svc->exported,
			 svc->permission)) {
			result = -EACCES;
			goto done;
		}
		snprintf(idle_buf, sizeof(idle_buf), "%d",
			 svc->idle_ms > 0 ? svc->idle_ms : 5000);
		result = package_spawn_headless(bus, record, "--service",
						svc->entry, idle_buf,msg->uid) < 0 ?
			-errno : 0;
		goto done;
	}
	if (operation == PKGD_METHOD_BROADCAST) {
		char action[PKGD_FILTER_ACTION_MAX];
		char category[PKGD_FILTER_CATEGORY_MAX];
		char mime[PKGD_FILTER_MIME_MAX];
		char scheme[PKGD_FILTER_SCHEME_MAX];
		char host[PKGD_FILTER_HOST_MAX];
		char path[PKGD_FILTER_PATH_MAX];
		struct {
			const pkgd_record *rec;
			const pkgd_receiver *rcv;
		} targets[8];
		size_t target_count = 0;
		size_t dispatched = 0;
		ipcbus_writer writer;

		if (text(ipcbus_view_get(msg->value, "action"),
			 action, sizeof(action), true) < 0 ||
		    text(ipcbus_view_get(msg->value, "category"),
			 category, sizeof(category), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "mime"),
			 mime, sizeof(mime), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "scheme"),
			 scheme, sizeof(scheme), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "host"),
			 host, sizeof(host), false) < 0 ||
		    text(ipcbus_view_get(msg->value, "path"),
			 path, sizeof(path), false) < 0)
			return -EINVAL;
		if (index_load(&records, &count) < 0) {
			result = -errno;
			goto done;
		}
		for (size_t i = 0; i < count && target_count < 8; i++) {
			const pkgd_record *rec = &records[i];

			if (!rec->registered)
				continue;
			if (msg->uid && rec->owner != msg->uid)
				continue;
			for (size_t j = 0;
			     j < rec->manifest.receiver_count &&
			     target_count < 8; j++) {
				const pkgd_receiver *rcv =
					&rec->manifest.receivers[j];
				const char *entry = rcv->entry[0] ?
					rcv->entry : rcv->script;

				if (!entry[0])
					continue;
				if (!component_allowed(bus,records,count,msg->uid,rec,
						rcv->exported,rcv->permission))
					continue;
				if (!intent_matches_filters(
					rcv->filters_json, action, category,
					mime, scheme, host, path))
					continue;
				targets[target_count].rec = rec;
				targets[target_count].rcv = rcv;
				target_count++;
			}
		}
		/* Order matched receivers by descending priority. */
		for (size_t i = 1; i < target_count; i++) {
			for (size_t j = i;
			     j > 0 &&
			     targets[j].rcv->priority >
			     targets[j - 1].rcv->priority; j--) {
				const pkgd_record *tr = targets[j].rec;
				const pkgd_receiver *tv = targets[j].rcv;

				targets[j] = targets[j - 1];
				targets[j - 1].rec = tr;
				targets[j - 1].rcv = tv;
			}
		}
		for (size_t i = 0; i < target_count; i++) {
			const char *entry = targets[i].rcv->entry[0] ?
				targets[i].rcv->entry : targets[i].rcv->script;

			if (package_spawn_headless(bus, targets[i].rec,
						   "--receiver", entry,
						   action,msg->uid) == 0)
				dispatched++;
		}
		ipcbus_writer_init(&writer, NULL, 0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "dispatched");
		ipcbus_write_int(&writer, (int64_t)dispatched);
		ipcbus_write_map_end(&writer);
		result = ipcbus_reply_writer(call, 0, &writer) < 0 ? -errno : 0;
		ipcbus_writer_fini(&writer);
		goto done;
	}
done:
	free(records);return result;
}

/*
 * Runtime identity for desktopd's StartActivity handler. Only root may look
 * up runtime identities; every non-root caller is refused. The ipcbus ABI
 * carries the sender's effective UID but not capabilities, so the euid test
 * stays until #225 makes a capability-aware sender check available. Portal
 * grants are not committed by this service yet, so permissions stays empty
 * until the F18 grant writer lands.
 */
static int32_t query_identity(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL,*found=NULL;size_t count=0;int64_t uid;int32_t result;
	ipcbus_writer writer;(void)bus;(void)opaque;
	if(!call||!msg)return -EINVAL;
	if(msg->uid)return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"uid"),&uid)||
	   uid<(int64_t)PKGD_APP_UID_BASE||uid>=(int64_t)PKGD_APP_UID_END)return -EINVAL;
	if(index_load(&records,&count)<0){free(records);return -errno;}
	for(size_t i=0;i<count;i++){
		pkgd_record*record=&records[i];
		if(record->runtime!=(uid_t)uid||!record_app(record))continue;
		if(found){free(records);return -EEXIST;}
		found=record;
	}
	if(!found){free(records);return -ENOENT;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,found->manifest.id);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,found->manifest.code);
	ipcbus_write_key(&writer,"permissions");ipcbus_write_array_begin(&writer);ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,"permissionsRevision");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	free(records);
	return result;
}

/* The display whose desktop session's application group this is. */
static int session_of_cgroup(const char*cgroup,char*session,size_t size){
	static const char prefix[]=PKGD_APP_CGROUP_ROOT "/system/desktop-session/",apps[]="/apps/";
	const char*at=cgroup+strlen(prefix);
	size_t length;
	if(strncmp(cgroup,prefix,strlen(prefix))||!(length=strspn(at,"0123456789"))||
	   strncmp(at+length,apps,strlen(apps))){errno=ENOENT;return -1;}
	if(length>=size){errno=ENAMETOOLONG;return -1;}
	memcpy(session,at,length);
	session[length]=0;
	return 0;
}

/*
 * Only the process launched for a package, as its user, answers for its session.
 * *runtime is the uid that names the package, also when it runs as the session's user.
 */
static int session_of_process(pid_t pid,uid_t uid,char*session,size_t size,const char**id,uid_t*runtime){
	char cgroup[PKGD_PATH_MAX];
	uid_t current;
	launch_reap();
	for(size_t i=0;i<child_count;i++){
		if(children[i].pid<=0||children[i].pid!=pid||children[i].uid!=uid)continue;
		*id=children[i].id;
		*runtime=children[i].runtime;
		launch_session(pid,session,size);
		if(session[0])return 0;
		errno=ENOENT;
		return -1;
	}
	USER_INITDATA_FOREACH(USER_INITDATA_PKGD_APP,item){
		const struct pkgd_builtin*app=item->value;
		if(app->uid!=uid)continue;
		if(process_uid(pid,&current,NULL)<0||current!=uid||
		   app_cgroup_find(pid,cgroup,sizeof(cgroup))<0){errno=ENOENT;return -1;}
		*id=app->id;
		*runtime=uid;
		return session_of_cgroup(cgroup,session,size);
	}
	errno=ENOENT;
	return -1;
}

static int32_t query_session(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	ipcbus_writer writer;
	char session[24];
	const char*id;
	int64_t pid,uid;
	int32_t result;
	pkgd_record*records=NULL;
	size_t count=0;
	uid_t runtime;
	bool write;
	(void)opaque;
	if(msg->uid)return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||pid<=0||pid>INT_MAX||
	   !ipcbus_view_int(ipcbus_view_get(msg->value,"uid"),&uid)||uid<=0||uid>=UINT32_MAX)return -EINVAL;
	if(session_of_process((pid_t)pid,(uid_t)uid,session,sizeof(session),&id,&runtime)<0)return -errno;
	if(index_load(&records,&count)<0){result=-errno;free(records);return result;}
	write=system_package_granted(bus,records,count,runtime,PKGD_PERMISSION_FILES_WRITE);
	free(records);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	ipcbus_write_key(&writer,"session");ipcbus_write_string(&writer,session);
	ipcbus_write_key(&writer,"writeFiles");ipcbus_write_bool(&writer,write);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	return result;
}

#ifdef PKGD_TEST
/* The session of caller while child runs a package in cgroup with uid own; *found is the package's uid. */
int pkgd_test_session(pid_t child,uid_t runtime,uid_t own,const char*cgroup,pid_t caller,uid_t uid,
	char*session,size_t size,uid_t*found){
	launch_child saved=children[0];
	size_t count=child_count;
	const char*id;
	int result,pidfd=pidfd_open(child,0);
	/* Adopted, as in pkgd_test_caller(). */
	children[0]=(launch_child){.pid=child,.args=-1,.runtime=runtime,.uid=own,.pidfd=pidfd,.adopted=true};
	strlcpy(children[0].cgroup,cgroup,sizeof(children[0].cgroup));
	child_count=1;
	result=session_of_process(caller,uid,session,size,&id,found);
	if(pidfd>=0)close(pidfd);
	children[0]=saved;
	child_count=count;
	return result;
}
#endif

#ifdef PKGD_TEST
int64_t pkgd_test_delegated_display(const char*display,size_t length){
	return launch_display_number(display,length);
}
#endif

static int32_t apps_launch_delegated(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque){
	ipcbus_writer writer;
	launch_origin origin={0};
	const char*id,*display;
	size_t length;
	int fd,pid,error;
	bool reused;
	(void)opaque;
	if(!ipcbus_peer_in_unit(bus,msg,"esysmgr"))return -EACCES;
	if(ipcbus_view_count(msg->value)!=3||
		!(id=ipcbus_view_string(ipcbus_view_get(msg->value,"id"),NULL))||
		!(display=ipcbus_view_string(ipcbus_view_get(msg->value,"display"),&length))||
		!pkgd_identifier_valid(id)||(origin.display=launch_display_number(display,length))<0)return -EINVAL;
	if(pkgd_builtin_find(id))return -EACCES;
	fd=ipcbus_view_take_fd(ipcbus_view_get(msg->value,"cgroup"));
	if(fd<0)return -EINVAL;
	if(package_launch(bus,id,"",0,0,&origin,(ipcbus_view){0},fd,&pid,&reused)<0)return -errno;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	/* Then nothing was put in the group. */
	ipcbus_write_key(&writer,"reused");ipcbus_write_bool(&writer,reused);
	ipcbus_write_map_end(&writer);
	error=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	return error;
}

static int32_t apps_prepare_builtin(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*opaque){
	ipcbus_writer writer;
	const struct pkgd_builtin*builtin;
	const char*id;
	int error=0;
	(void)opaque;
	if(!ipcbus_peer_in_unit(bus,msg,"esysmgr"))return -EACCES;
	if(ipcbus_view_count(msg->value)!=1||
		!(id=ipcbus_view_string(ipcbus_view_get(msg->value,"id"),NULL))||
		!pkgd_identifier_valid(id))return -EINVAL;
	if(!(builtin=pkgd_builtin_find(id)))return -ENOENT;
	if(!admit())return -EBUSY;
	active_call=ipcbus_call_id(call);request_canceled=false;
	if(app_namespace_create(bus,id,builtin->uid,builtin->uid)<0)error=errno;
	if(!error){
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"builtin");ipcbus_write_string(&writer,builtin->id);
		ipcbus_write_map_end(&writer);
		error=writer.error?writer.error:
			ipcbus_reply_writer(call,0,&writer)<0?errno:0;
		ipcbus_writer_fini(&writer);
	}
	active_call=0;release();
	return error?-error:0;
}

static int32_t apps_register_locked(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL,*record=NULL;char id[PKGD_ACTIVITY_ID_MAX],descriptor[PKGD_PATH_MAX],expected[PKGD_PATH_MAX];
	size_t count=0;int32_t result=0;(void)bus;(void)call;(void)opaque;
	if(msg->uid)return -EPERM;
	if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||
	   text(ipcbus_view_get(msg->value,"descriptor"),descriptor,sizeof(descriptor),true)<0||
	   !pkgd_identifier_valid(id))return -EINVAL;
	if(index_load(&records,&count)<0){result=-errno;goto done;}
	if(record_find(records,count,id,&record)<0){result=-ENOENT;goto done;}
	if(!record_app(record)||record_path(record,"application.desktop",expected,sizeof(expected))<0||
	   strcmp(descriptor,expected)){result=-EINVAL;goto done;}
	if(!record->registered){
		record->registered=true;
		if(index_store(records,count,NULL)<0)result=-errno;
	}
	if(!result)app_namespaces_kick(bus);
	if(namespace_reconcile_pending)result=-errno;
done:
	free(records);return result;
}

static int32_t apps_list_locked(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL;size_t count=0;int32_t result;(void)bus;(void)msg;(void)opaque;
	/* The image's own applications stay listed without the store. */
	result=!store_unavailable&&index_load(&records,&count)<0?-errno:
		reply_records(call,records,count,true,msg->uid);
	free(records);return result;
}

static int32_t apps_unregister_locked(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL,*record=NULL;char id[PKGD_ACTIVITY_ID_MAX];size_t count=0;int32_t result=0;
	(void)bus;(void)call;(void)opaque;
	if(msg->uid)return -EPERM;
	if(text(ipcbus_view_get(msg->value,"id"),id,sizeof(id),true)<0||!pkgd_identifier_valid(id))return -EINVAL;
	if(index_load(&records,&count)<0){result=-errno;goto done;}
	if(record_find(records,count,id,&record)<0){result=-ENOENT;goto done;}
	if(!record_app(record)){result=-EINVAL;goto done;}
	if(record->registered){
		record->registered=false;
		if(index_store(records,count,NULL)<0)result=-errno;
	}
	if(!result)app_namespaces_kick(bus);
	if(namespace_reconcile_pending)result=-errno;
done:
	free(records);return result;
}

static int32_t dispatch(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque,ipcbus_method_cb handler){
	pkgd_method operation=(pkgd_method)(uintptr_t)opaque;
	if(prompt_pending&&(handler==apps_list_locked||(handler==method_locked&&
	   (operation==PKGD_METHOD_LIST||operation==PKGD_METHOD_LAUNCH||operation==PKGD_METHOD_STOP)))){
		prompt_pending=false;
		int32_t result=handler(bus,call,msg,opaque);
		prompt_pending=true;return result;
	}
	if(!admit())return -EBUSY;
	active_call=ipcbus_call_id(call);request_canceled=false;
	int32_t result=handler(bus,call,msg,opaque);
	active_call=0;request_canceled=false;release();return result;
}

static void canceled(int bus,int method,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)method;(void)opaque;
	if(active_call&&active_call==msg->call_id)request_canceled=true;
}

static int32_t method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	return dispatch(bus,call,msg,opaque,method_locked);
}

static int mutation_method(int bus,const char*name,pkgd_method operation){
	int handle=ipcbus_create_method_ex(bus,PKGD_PATH,name,IPCBUS_REG_CANCEL,method,(void*)(uintptr_t)operation);
	return handle<0?-1:ipcbus_method_on_cancel(handle,canceled);
}

static int32_t apps_register(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	return dispatch(bus,call,msg,opaque,apps_register_locked);
}

static int32_t apps_list(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	return dispatch(bus,call,msg,opaque,apps_list_locked);
}

static int32_t apps_unregister(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	return dispatch(bus,call,msg,opaque,apps_unregister_locked);
}

#ifdef PKGD_TEST
void pkgd_test_auto_confirm(bool enable){test_auto_confirm=enable;}
void pkgd_test_fail_readback(void){test_fail_readback=true;}
void pkgd_test_drop_privileges_error(int error){test_drop_privileges_error=error;}
int pkgd_test_event_channel(int bus){
	app_epoch=ipcbus_bus_id(bus);
	test_external_event_bus=app_bus>=0&&app_bus!=bus;
	app_channels_create(bus);
	return bus;
}
int pkgd_test_owner_event_channel(int bus,uid_t uid){(void)uid;return pkgd_test_event_channel(bus);}
int pkgd_test_event_path(char*path,size_t size){
	if(!path||snprintf(path,size,"%s",PKGD_APPS_PATH)>=(int)size){errno=EINVAL;return -1;}
	return 0;
}
int pkgd_test_owner_event_path(uid_t uid,char*path,size_t size){
	(void)uid;
	if(!path||snprintf(path,size,"%s/instances",PKGD_APPS_PATH)>=(int)size){errno=EINVAL;return -1;}
	return 0;
}
void pkgd_test_fail_launch_ready(bool fail){(void)fail;}
void pkgd_test_exit_launch_ready(bool exit_child){(void)exit_child;}
void pkgd_test_system_image_inventory(const char*path){
	system_image_inventory=path?path:PKGD_SYSTEM_IMAGE_INVENTORY;
}
void pkgd_test_permission_paths(const char*table,const char*groups,const char*privapp){
	test_permission_table=table;
	test_permission_groups=groups;
	test_privapp_permissions=privapp;
}
int pkgd_test_admit(void){return admit()?0:-1;}
void pkgd_test_release(void){release();}
int pkgd_test_confirm(int bus){return confirm_at(bus,"/tests/pkgd-stall","Install package","timeout test",1);}
int pkgd_test_stop_child(pid_t pid){return child_stop(pid,false);}
void pkgd_test_service_reap(int bus){service_reap(bus);}
size_t pkgd_test_live_instances(void){
	size_t count=0;
	for(size_t i=0;i<PKGD_MAX;i++)if(app_snapshots[i].used&&strcmp(app_snapshots[i].state,"exited"))count++;
	return count;
}
static const launch_origin test_origin={.display=-1};
/* The display of a launch by from, on the session of the package it is of, or its error. */
int64_t pkgd_test_launch_display(pid_t from,int64_t wanted,uid_t caller,const char*session){
	const launch_origin origin={.from=from,.display=wanted};
	int64_t display;
	return launch_display(&origin,caller,session,&display)<0?-errno:display;
}
/* The display that a launch asks for, which names wanted itself and has args, or its error. */
int64_t pkgd_test_launch_asked(const pkgd_activity*activity,int64_t wanted,const char*const*args,size_t count){
	launch_origin origin={.display=wanted};
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int error=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<count;i++)ipcbus_write_string(&writer,args[i]);
	ipcbus_write_array_end(&writer);
	if(ipcbus_writer_finish(&writer,&data,&length)<0||
	   launch_origin_args(&origin,activity,ipcbus_view_root(data,length,NULL))<0)error=errno;
	ipcbus_writer_fini(&writer);
	return error?-error:origin.display;
}
int pkgd_test_display_present(int64_t display){
	int bus=ipcbus_create(),result=bus<0||launch_display_present(bus,display)<0?-errno:0;
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}
/*
 * The error when caller launches a system package of owner, with "-d display" unless that is NULL.
 * Its files are missing, so a launch that is allowed gets ENOENT. ECHILD if a process started.
 */
int pkgd_test_launch_on(const pkgd_manifest*manifest,uid_t owner,uid_t caller,const char*display){
	pkgd_record*records=calloc(2,sizeof(*records));
	const size_t before=child_count;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	pid_t pid=-1;
	int bus=ipcbus_create(),error=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	if(display){ipcbus_write_string(&writer,"-d");ipcbus_write_string(&writer,display);}
	ipcbus_write_array_end(&writer);
	if(!records||bus<0||ipcbus_writer_finish(&writer,&data,&length)<0){error=ENOMEM;goto done;}
	records[0].manifest=*manifest;
	strcpy(records[0].manifest.id,"launch-target");
	strcpy(records[0].root,"pkg-missing");
	records[0].owner=owner;
	records[0].runtime=PKGD_APP_UID_BASE+1U;
	records[0].registered=records[0].system_package=true;
	strcpy(records[1].manifest.id,"hello-world");
	strcpy(records[1].manifest.permission_uses[0],PKGD_PERMISSION_LAUNCH);
	records[1].manifest.permission_use_count=1;
	records[1].runtime=PKGD_APP_UID_BASE;
	records[1].registered=records[1].system_package=true;
	test_index=records;test_index_count=2;
	if(package_launch(bus,"launch-target","",caller,caller,&test_origin,ipcbus_view_root(data,length,NULL),-1,&pid,NULL)<0)error=errno;
	test_index=NULL;test_index_count=0;
	if(pid>0||child_count>before)error=ECHILD;
done:
	ipcbus_writer_fini(&writer);
	if(bus>=0)ipcbus_destroy(bus);
	free(records);
	return error;
}
int pkgd_test_launch(void){
	int bus=ipcbus_create(),result=bus<0?-1:package_launch(bus,"hello-world","",0,0,&test_origin,(ipcbus_view){0},-1,NULL,NULL);
	if(!result)(void)package_stop("hello-world",true);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}
int pkgd_test_spawn_headless(const char*id,const char*entry){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;
	int bus,result=-1,saved;
	if(!id||!entry||index_load(&records,&count)<0||
		record_find(records,count,id,&record)<0){free(records);return -1;}
	bus=ipcbus_create();
	if(bus>=0)result=package_spawn_headless(bus,record,"--service",entry,"5000",0);
	saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	free(records);errno=saved;return result;
}
pid_t pkgd_test_launch_as(uid_t uid,gid_t gid){
	return pkgd_test_launch_in(uid,gid,-1);
}
pid_t pkgd_test_launch_in(uid_t uid,gid_t gid,int attach_fd){
	int bus=ipcbus_create(),result=-1;pid_t pid=-1;
	test_hold_launch=true;
	if(bus>=0)result=package_launch(bus,"hello-world","",uid,gid,&test_origin,(ipcbus_view){0},attach_fd,NULL,NULL);
	else if(attach_fd>=0)close(attach_fd);
	test_hold_launch=false;
	if(!result){
		launch_reap();
		for(size_t i=0;i<child_count;i++)
			if(!strcmp(children[i].id,"hello-world")){pid=children[i].pid;break;}
	}
	if(bus>=0)ipcbus_destroy(bus);
	return pid;
}
/* Launches again, telling channel; true when pid took it. */
bool pkgd_test_relaunch(int channel,pid_t pid){
	int bus=ipcbus_create();pid_t taken=-1;bool reused=false;
	relaunched_channel=channel;
	if(bus<0||package_launch(bus,"hello-world","",0,0,&test_origin,(ipcbus_view){0},-1,&taken,&reused)<0)reused=false;
	relaunched_channel=-1;
	if(bus>=0)ipcbus_destroy(bus);
	return reused&&taken==pid;
}
/* Launches again with arguments; the error, or 0. */
int pkgd_test_relaunch_args(void){
	int bus=ipcbus_create(),error=0;ipcbus_writer writer;const void*data;size_t length;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_string(&writer,"argument");
	ipcbus_write_array_end(&writer);
	if(bus<0||ipcbus_writer_finish(&writer,&data,&length)<0||
	   package_launch(bus,"hello-world","",0,0,&test_origin,ipcbus_view_root(data,length,NULL),-1,NULL,NULL)<0)error=errno;
	ipcbus_writer_fini(&writer);
	if(bus>=0)ipcbus_destroy(bus);
	return error;
}
int pkgd_test_running(const char*id){
	launch_reap();
	for(size_t i=0;i<child_count;i++)if(!strcmp(children[i].id,id))return 1;
	return 0;
}
uint64_t pkgd_test_instance(const char*id){
	launch_reap();
	for(size_t i=0;i<child_count;i++)if(!strcmp(children[i].id,id))return children[i].instance;
	errno=ENOENT;return 0;
}
int pkgd_test_send_app_event(const char *path){
	char *end;
	unsigned long long instance;
	app_snapshot *snapshot=NULL;
	ipcbus_value *event=NULL,*detail=NULL;
	if(!path||strncmp(path,PKGD_APPS_PATH "/instances/i",
		strlen(PKGD_APPS_PATH "/instances/i")))return EINVAL;
	errno=0;instance=strtoull(path+strlen(PKGD_APPS_PATH "/instances/i"),&end,10);
	if(errno||*end||!instance)return EINVAL;
	for(size_t i=0;i<PKGD_MAX;i++)
		if(app_snapshots[i].used&&app_snapshots[i].instance==instance)
			snapshot=&app_snapshots[i];
	if(!snapshot||snapshot->events<0)return ENOENT;
	event=ipcbus_value_map();detail=ipcbus_value_map();
	if(!event||!detail||ipcbus_value_set(detail,"reason",
		ipcbus_value_string("process-exit"))<0||
		ipcbus_value_set(event,"kind",ipcbus_value_string("exited"))<0||
		ipcbus_value_set(event,"detail",detail)<0){
		ipcbus_value_free(event);ipcbus_value_free(detail);return ENOMEM;
	}
	int result=ipcbus_send_channel(snapshot->events,event)<0?errno:0;
	ipcbus_value_free(event);return result;
}
int pkgd_test_stop(const char*id){return package_stop(id,true);}
int pkgd_test_install_as(uid_t uid,gid_t gid,int fd){
	if(!admit())return -1;
	int bus=ipcbus_create(),result=bus<0?-1:install_fd(bus,uid,gid,fd,false),saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	release();errno=saved;return result;
}
int pkgd_test_remove_as(uid_t uid,const char*id){
	if(!admit())return -1;
	int bus=ipcbus_create(),result=bus<0?-1:remove_id(bus,uid,id),saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	release();errno=saved;return result;
}
uid_t pkgd_test_runtime(void){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;uid_t uid=0;
	if(index_load(&records,&count)==0&&record_find(records,count,"hello-world",&record)==0)uid=record->runtime;
	free(records);return uid;
}
int pkgd_test_rollback_data(const char*id,uid_t uid){
	pkgd_transaction transaction={0};char path[PKGD_PATH_MAX];int result,saved,dir=-1;struct stat st;
	if(!id||!id[0]||strlen(id)>=sizeof(transaction.data_id)||
	   format(path,sizeof(path),"%s/%s",PKGD_DATA,id)<0)return -1;
	strcpy(transaction.data_id,id);transaction.data_uid=uid;
	if((dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0||fstat(dir,&st)<0){
		if(dir>=0)close(dir);
		return -1;
	}
	transaction.data_root_existing=true;transaction.data_root_identity_valid=true;
	transaction.data_root_dev=st.st_dev;transaction.data_root_ino=st.st_ino;
	transaction.data_files_created=true;transaction.data_cache_created=true;
	result=app_data_rollback(&transaction);saved=errno;close(dir);errno=saved;return result;
}
int pkgd_test_reclaim_stale(void){return app_cgroup_reclaim_stale();}
/* As a restarted pkgd: only the launch records know what runs. */
int pkgd_test_adopt(void){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	child_count=0;
	launch_adopt_all(bus);
	ipcbus_destroy(bus);
	return 0;
}
/* Runs Clear in this process, where the writer hook is set, not in the service. */
int pkgd_test_clear_writer(const char*id,bool at_root,int wakeup,int ready){
	int result,saved;bool kept;
	test_clear_writer_wakeup=wakeup;test_clear_writer_ready=ready;
	test_clear_writer_at_root=at_root;
	result=package_clear(id,&kept);
	saved=errno;
	if(test_clear_writer_wakeup>=0){
		close(test_clear_writer_wakeup);
		close(test_clear_writer_ready);
		test_clear_writer_wakeup=test_clear_writer_ready=-1;
	}
	errno=saved;
	return result;
}
int pkgd_test_install(int fd){
	if(!admit())return -1;
	int bus=ipcbus_create(),result=bus<0?-1:install_fd(bus,0,0,fd,true),saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	release();errno=saved;return result;
}
int pkgd_test_remove(const char*id){
	if(!admit())return -1;
	int bus=ipcbus_create(),result=bus<0?-1:remove_id(bus,0,id),saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	release();errno=saved;return result;
}
int pkgd_test_recover(void){
	if(!admit())return -1;
	int result=transaction_recover(),saved=errno;
	release();errno=saved;return result;
}
int pkgd_test_namespaces_settle(int bus){
	namespace_reconcile_pending=true;
	return app_namespaces_settle(bus);
}
int pkgd_test_tzdata_settle(int bus){
	tzdata_reconcile_pending=true;
	return tzdata_settle(bus);
}
int pkgd_test_tzdata_settle_with_policy(int bus,int policy){
	int saved=service_bus;
	service_bus=policy;
	int result=pkgd_test_tzdata_settle(bus);
	service_bus=saved;
	return result;
}
int pkgd_test_namespaces_pending(void){return namespace_reconcile_pending;}
int pkgd_test_namespaces_error(void){return namespace_reconcile_error;}
int pkgd_test_pending(void){return access(PKGD_TXN,F_OK)==0;}
int pkgd_test_startup(void){int stop=1;return pkgd_service(&stop);}
int pkgd_test_entry(const char*id,int64_t*code,char hash[65]){
	pkgd_record*records=NULL,*record=NULL;size_t count=0;
	if(index_load(&records,&count)<0||record_find(records,count,id,&record)<0){
		free(records);return -1;
	}
	if(code)*code=record->manifest.code;
	if(hash)strcpy(hash,record->hash);
	free(records);return 0;
}
#endif

static uint64_t memory_total_bytes(void){
	char buffer[4096];uint64_t result=0;char*line;ssize_t length;
	int fd=open("/proc/meminfo",O_RDONLY|O_CLOEXEC);
	if(fd<0)return 0;
	length=read(fd,buffer,sizeof(buffer)-1U);
	close(fd);
	if(length<=0)return 0;
	buffer[length]=0;
	line=strstr(buffer,"MemTotal:");
	if(line)result=(uint64_t)strtoull(line+9,NULL,10)*1024U;
	return result;
}

static int publish_policy(int bus){
	uint64_t memory=memory_total_bytes();
	pkgd_instance_policy policy;ipcbus_value*version=ipcbus_value_int(PKGD_FRAMEWORK_VERSION);
	ipcbus_writer writer;const char*class_name;int result=-1;
	STAGE("startup-claim");
	if(FAULT(PKGD_FAULT_STARTUP_CLAIM)){errno=EBUSY;goto done;}
	if(!version||pkgd_instance_policy_init(&policy,memory,1)<0)goto done;
	if(ipcbus_create_property(bus,PKGD_PATH,"FrameworkVersion",IPCBUS_PROP_READONLY,version,NULL,NULL)<0)goto done;
	switch(policy.memory_class){
	case PKGD_MEMORY_LOW:class_name="low";break;
	case PKGD_MEMORY_HIGH:class_name="high";break;
	default:class_name="normal";break;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,policy.revision);
	ipcbus_write_key(&writer,"perAppLimit");ipcbus_write_int(&writer,policy.per_app_limit);
	ipcbus_write_key(&writer,"systemTaskLimit");ipcbus_write_int(&writer,policy.system_task_limit);
	ipcbus_write_key(&writer,"memoryClass");ipcbus_write_string(&writer,class_name);
	ipcbus_write_map_end(&writer);
	if(!writer.error&&ipcbus_create_property_writer(bus,PKGD_PATH,"InstancePolicy",
	   IPCBUS_PROP_READONLY,&writer,NULL,NULL)>=0)result=0;
	ipcbus_writer_fini(&writer);
done:
	ipcbus_value_free(version);return result;
}

static int32_t package_snapshot(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL;
	size_t count=0;
	ipcbus_writer writer;
	(void)bus;(void)opaque;
	if(msg->uid)return -EACCES;
	/* The packages that may run: none does without the store. */
	if(!store_unavailable&&index_load(&records,&count)<0)return -errno;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"epoch");ipcbus_write_int(&writer,package_events_epoch);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,package_events_revision);
	ipcbus_write_key(&writer,"packages");ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<count;i++){
		const pkgd_record*record=&records[i];
		if(!record->registered||!record_app(record))continue;
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,record->manifest.id);
		ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,package_uid(record));
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	free(records);
	return result;
}

static int grants_write_record(int bus,ipcbus_writer*writer,const pkgd_record*record,
	int*policy_error,size_t*size_limit){
	pkgd_manifest_context context={.signer=record->signer,
		.permission_table=permission_table_path(),.privapp_permissions=privapp_permissions_path(),
		.permission_groups=permission_groups_path(),.system_package=record->system_package,
		.dangerous_approved=true};
	pkgd_permission_grant*grants=calloc(PKGD_PERMISSION_MAX,sizeof(*grants));
	size_t grant_count=0;int result=-1;
	if(!grants){errno=ENOMEM;goto done;}
	if(pkgd_permission_grants(&record->manifest,&context,grants,&grant_count,policy_error)<0)goto done;
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");ipcbus_write_string(writer,record->manifest.id);
	ipcbus_write_key(writer,"owner");ipcbus_write_int(writer,record->owner);
	ipcbus_write_key(writer,"groups");ipcbus_write_array_begin(writer);
	for(size_t i=0;i<record->manifest.permission_group_count;i++){
		if(*size_limit<PKGD_PERMISSION_NAME_MAX+32U){errno=E2BIG;goto done;}
		ipcbus_write_string(writer,record->manifest.permission_groups[i]);
		*size_limit-=PKGD_PERMISSION_NAME_MAX+32U;
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"grants");ipcbus_write_array_begin(writer);
	for(size_t j=0;j<grant_count;j++){
		if((!strcmp(grants[j].level,"dangerous")||
			!strcmp(grants[j].name,PKGD_PERMISSION_NETWORK))&&
		   !pkgd_permission_granted(bus,record->manifest.id,grants[j].name))continue;
		if(*size_limit<PKGD_PERMISSION_NAME_MAX+96U){errno=E2BIG;goto done;}
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"name");ipcbus_write_string(writer,grants[j].name);
		ipcbus_write_key(writer,"level");ipcbus_write_string(writer,grants[j].level);
		ipcbus_write_map_end(writer);
		*size_limit-=PKGD_PERMISSION_NAME_MAX+96U;
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);result=0;
done:free(grants);return result;
}

static int32_t grants_method_locked(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	pkgd_record*records=NULL;size_t count=0,start=0,next=0,written=0,size_limit=IPCBUS_PROPERTY_MAX;
	int policy_error=0,result;ipcbus_writer writer;
	int64_t cursor=0;
	uid_t caller;
	(void)bus;(void)opaque;
	if(!call||!msg)return -EINVAL;
	caller=package_caller(msg);
	if(caller==PKGD_CALLER_UNKNOWN)return -EACCES;
	if(ipcbus_view_int(ipcbus_view_get(msg->value,"cursor"),&cursor)&&
	   (cursor<0||(uint64_t)cursor>PKGD_MAX))return -EINVAL;
	pkgd_permission_group*groups=calloc((size_t)pkgd_permission_groups_max(),
		sizeof(*groups));size_t group_count=0;
	if(!groups)return -ENOMEM;
	pkgd_manifest*empty=calloc(1,sizeof(*empty));
	pkgd_permission_grant*probe=calloc(PKGD_PERMISSION_MAX,sizeof(*probe));
	size_t probe_count=0;
	if(!empty||!probe){free(empty);free(probe);free(groups);return -ENOMEM;}
	pkgd_manifest_context empty_context={.permission_table=permission_table_path(),
		.privapp_permissions=privapp_permissions_path(),.permission_groups=permission_groups_path()};
	if(pkgd_permission_grants(empty,&empty_context,probe,&probe_count,&policy_error)<0){
		int error=errno;free(empty);free(probe);free(groups);return -error;
	}
	free(empty);free(probe);
	if(!policy_error&&pkgd_permission_groups_read(permission_groups_path(),groups,&group_count)<0)
		policy_error=errno?errno:EINVAL;
	if(index_load(&records,&count)<0){free(groups);return -errno;}
	start=(size_t)cursor;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,grants_revision);
	ipcbus_write_key(&writer,"availableGroups");ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<group_count;i++){
		if(size_limit<PKGD_PERMISSION_NAME_MAX+32U){
			ipcbus_writer_fini(&writer);free(records);free(groups);errno=E2BIG;return -errno;
		}
		ipcbus_write_string(&writer,groups[i].name);
		size_limit-=PKGD_PERMISSION_NAME_MAX+32U;
	}
	ipcbus_write_array_end(&writer);
	free(groups);
	ipcbus_write_key(&writer,"entries");ipcbus_write_array_begin(&writer);
	for(size_t i=start;i<count&&written<PKGD_GRANTS_PAGE_MAX;i++){
		next=i+1;
		if(caller&&records[i].owner!=caller&&records[i].runtime!=caller)continue;
			if(grants_write_record(bus,&writer,records+i,&policy_error,&size_limit)<0){
			ipcbus_writer_fini(&writer);free(records);return -errno;
		}
		written++;
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,"next");ipcbus_write_int(&writer,(int64_t)next);
	ipcbus_write_key(&writer,"policyError");
	ipcbus_write_int(&writer,policy_error);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);free(records);
	return result<0?-errno:0;
}

static int grants_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	if(!call||!msg)return -EINVAL;
	return dispatch(bus,call,msg,opaque,grants_method_locked);
}

static int republish_grants(int bus){
	int handle=ipcbus_create_method_ex(bus,PKGD_PATH,"Grants",
		IPCBUS_REG_ALLOW_REPLACE|IPCBUS_REG_QUEUE,grants_method,NULL);
	if(handle>=0){
		if(grants_method_handle>=0)ipcbus_close(grants_method_handle);
		grants_method_handle=handle;grants_revision++;
	}
	return handle;
}

static void system_packages_reconcile(int bus);

/* Reads what the store holds, after finishing the change a crash cut short, and the policy over it. */
static int store_open(int bus){
	pkgd_record*records=NULL;size_t count=0;
	if(app_cgroup_reclaim_stale()<0||store_ready()<0||transaction_recover()<0||
	   index_load(&records,&count)<0)return -1;
	for(size_t i=0;i<count;i++)if(records[i].broken)
		fprintf(stderr,"pkgd: package %s disabled: its stored manifest is not accepted, install it again or remove it\n",
			records[i].manifest.id);
	free(records);return pkgd_security_init(bus);
}

/*
 * The desktop needs this service for its own applications, so a store that
 * cannot be opened only turns its packages off: none of them keeps running,
 * and nothing is reconciled, as it is not an empty store.
 */
static bool store_start(int bus){
	int error,stopped;
	store_unavailable=false;
	if(!store_open(bus)){
		if(store_error)fprintf(stderr,"pkgd: package store available again\n");
		store_error=0;
		system_packages_reconcile(bus);
		namespace_reconcile_pending=tzdata_reconcile_pending=true;
		return true;
	}
	error=errno?errno:EIO;
	store_unavailable=true;
	/* One that runs as the session's user is only known by its group. */
	stopped=children_stop(NULL,true)<0?errno:0;
	if(app_uids_quiesce(PKGD_APP_UID_BASE,PKGD_APP_UID_END)<0)stopped=errno?errno:EIO;
	if(stopped){
		error=stopped;
		if(error!=store_error)report_error("stop packages without a store",error);
	}else if(error!=store_error)
		fprintf(stderr,"pkgd: package store unavailable, its packages stay off: %s\n",strerror(error));
	store_error=error;
	return false;
}

/* What is on disk is wrong then, and stays so until someone repairs it. */
static bool store_damaged(int error){
	switch(error){
	case EINVAL:case E2BIG:case EFBIG:case EEXIST:case EACCES:case EPERM:
	case ELOOP:case ENOTDIR:case EISDIR:case EKEYREJECTED:return true;
	default:return false;
	}
}

/* The mounts this service sees change with the generation of its own namespace. */
static uint64_t mount_generation(int bus){
	static char path[IPCBUS_PATH_MAX];
	unsigned char data[64];ipcbus_view value;int64_t generation;
	if(!path[0]){
		ipcbus_result reply={0};
		if(!ipcbus_call_method(bus,"/kernel/mounts","Self",NULL,&reply)&&!reply.status){
			const char*own=ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL);
			if(own)(void)strlcpy(path,own,sizeof(path));
		}
		ipcbus_result_release(bus,&reply);
	}
	if(!path[0]||ipcbus_read_property_into(bus,path,"Generation",data,sizeof(data),&value)<0||
	   !ipcbus_view_int(value,&generation))return 0;
	return (uint64_t)generation;
}

static void confd_event(int bus,int sub,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)sub;(void)opaque;
	if(msg->type!=IPCBUS_MSG_HANGUP)reconcile_confd_event=true;
}

static void mount_event(int bus,int sub,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)sub;(void)opaque;
	if(msg->type==IPCBUS_MSG_LOST||(msg->name&&!strcmp(msg->name,"Generation")))reconcile_mount_event=true;
}

static bool reconcile_wanted(void){
	return store_unavailable||namespace_reconcile_pending||tzdata_reconcile_pending;
}

/*
 * When to try again what an attempt left, in milliseconds: -1 with nothing
 * left, or with damage that only an event can end. A mount changed during
 * the attempt may be its own work, so it only leads to a delayed one.
 */
static int reconcile_next(int bus,uint64_t mounts){
	reconcile_mounts=mount_generation(bus);
	if(!reconcile_wanted()){reconcile_delay=0;reconcile_at=0;return -1;}
	if(store_unavailable&&store_damaged(store_error)&&reconcile_mounts==mounts){
		reconcile_delay=0;reconcile_at=UINT64_MAX;return -1;
	}
	reconcile_delay=!reconcile_delay?PKGD_RECONCILE_DELAY_MIN:
		reconcile_delay>=PKGD_RECONCILE_DELAY_MAX/2U?PKGD_RECONCILE_DELAY_MAX:reconcile_delay*2U;
	reconcile_at=now_ms()+reconcile_delay;
	return (int)reconcile_delay;
}

/* The configuration service coming back or a changed mount brings the next attempt forward. */
static int reconcile_run(int bus){
	uint64_t now,mounts;
	bool event=reconcile_confd_event;
	if(!reconcile_wanted()){reconcile_confd_event=reconcile_mount_event=false;return -1;}
	if(reconcile_mount_event&&mount_generation(bus)!=reconcile_mounts)event=true;
	reconcile_confd_event=reconcile_mount_event=false;
	if(event){reconcile_delay=0;reconcile_at=0;}
	now=now_ms();
	if(now<reconcile_at)return reconcile_at==UINT64_MAX?-1:(int)(reconcile_at-now);
	mounts=mount_generation(bus);
	if(store_unavailable){
		if(!store_start(bus))return reconcile_next(bus,mounts);
		/* Whoever asked meanwhile was told that nothing is granted. */
		(void)republish_grants(bus);
	}
	(void)app_namespaces_settle(bus);
	(void)tzdata_settle(bus);
	return reconcile_next(bus,mounts);
}

/* Safe in a signal handler: ends the wait of a service told to stop. */
void pkgd_service_wake(void){
	const uint64_t one=1;
	int saved=errno;
	if(service_wake>=0)(void)write(service_wake,&one,sizeof(one));
	errno=saved;
}

struct sys_reconcile_batch {
	pkgd_record *records;
	size_t count;
	cJSON *history_root;
	char *inventory_data;
	size_t *updated_idx;
	size_t updated_count;
	size_t updated_cap;
};

static bool batch_inventory_contains(
	const struct sys_reconcile_batch *batch, const char *hash
)
{
	const char *p;
	size_t hlen;

	if (!batch->inventory_data)
		return pkgd_system_image_contains(system_image_inventory,
						  hash) == 1;
	hlen = strlen(hash);
	if (hlen != 64U)
		return false;
	for (p = batch->inventory_data; *p;) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);

		if (len > 0 && p[len - 1] == '\r')
			len--;
		if (len == hlen && memcmp(p, hash, hlen) == 0)
			return true;
		p = nl ? nl + 1 : p + strlen(p);
	}
	return false;
}

/* A package of the image never runs as one that was installed under its ID. */
static int batch_assign_runtime(
	struct sys_reconcile_batch *batch, pkgd_record *record,
	uid_t *displaced
)
{
	cJSON *item = history_find(batch->history_root, record->manifest.id);

	*displaced = 0;
	if (item) {
		uid_t runtime =
			(uid_t)cJSON_GetObjectItem(item, "runtime")->valuedouble;

		if (history_system(item)) {
			record->runtime = runtime;
			return 0;
		}
		*displaced = runtime;
	}
	{
		cJSON *hist = cJSON_GetObjectItem(batch->history_root, "history");
		unsigned int hcount = (unsigned int)cJSON_GetArraySize(hist);

		if (hcount >= PKGD_APP_UID_END - PKGD_APP_UID_BASE) {
			errno = ENOSPC;
			return -1;
		}
		record->runtime = PKGD_APP_UID_BASE + hcount;
		return 0;
	}
}

/* Sets the data of the application whose ID the image took aside for the user. */
static int app_data_displace(const char *id, uid_t uid)
{
	char name[PKGD_ACTIVITY_ID_MAX];
	int dir = -1, result = -1, saved;

	if (displaced_name(uid, name, sizeof(name)) < 0 ||
	    app_uid_quiesce(uid) < 0 || (dir = ensure_data_root()) < 0)
		return -1;
	if (renameat(dir, id, dir, name) == 0) {
		fprintf(stderr, "pkgd: %s is now a system package, the data of user %u is in %s/%s\n",
			id, (unsigned int)uid, PKGD_DATA, name);
		result = fsync(dir);
	} else if (errno == ENOENT) {
		result = 0;
	}
	saved = errno;
	close(dir);
	errno = saved;
	return result;
}

static int install_system_archive(
	int bus, const char *path, struct sys_reconcile_batch *batch
)
{
	pkgd_record *record = NULL, *existing = NULL;
	size_t replace = 0, length = 0;
	void *data = NULL;
	int dirfd = -1, result = -1, failure;
	bool replacing = false, staged = false, placed = false;
	uid_t displaced = 0;
	char stage_name[PKGD_ROOT_MAX], stage_path[PKGD_PATH_MAX];
	char root_path[PKGD_PATH_MAX], old_path[PKGD_PATH_MAX];
	char old_root[PKGD_ROOT_MAX] = {0};
	char *json = NULL, *descriptor = NULL;
	pkgd_manifest_context context = {0};

	(void)bus;
	record = calloc(1, sizeof(*record));
	if (!record)
		return -1;
	if (read_small_file(path, &data, &length, PKGD_ARCHIVE_MAX) < 0)
		goto done;
	if (pkgd_archive_hash(data, length, record->hash) < 0)
		goto done;
	if (!batch_inventory_contains(batch, record->hash)) {
		result = 0;
		goto done;
	}
	/* Fast path: if an existing record already matches this archive hash, skip. */
	for (size_t i = 0; i < batch->count; i++) {
		if (!strcmp(batch->records[i].hash, record->hash)) {
			result = 0;
			goto done;
		}
	}
	record->system_package = true;
	context = (pkgd_manifest_context) {
		.signer = record->signer,
		.permission_table = permission_table_path(),
		.privapp_permissions = privapp_permissions_path(),
		.permission_groups = permission_groups_path(),
		.system_package = true,
	};
	if (pkgd_archive_validate_context(data, length, &record->manifest,
					  record->hash, &context) < 0)
		goto done;
	record->owner = 0;
	record->group = 0;
	/* A disabled one is replaced, too: two records of an ID would turn the index away. */
	if (record_find_any(batch->records, batch->count,
			    record->manifest.id, &existing) == 0) {
		if (!strcmp(existing->hash, record->hash)) {
			result = 0;
			goto done;
		}
		replacing = true;
		replace = (size_t)(existing - batch->records);
		strcpy(old_root, existing->root);
	}
	if (batch_assign_runtime(batch, record, &displaced) < 0)
		goto done;
	if (format(record->root, sizeof(record->root), "pkg-%.16s",
		   record->hash) < 0)
		goto done;
	record->registered = record_app(record) != NULL;
	if (store_ready() < 0 ||
	    transient_name(stage_name, sizeof(stage_name), ".sys-") < 0 ||
	    format(stage_path, sizeof(stage_path), "%s/%s",
		   PKGD_STORE, stage_name) < 0 ||
	    stage_make(stage_name, &dirfd) < 0)
		goto done;
	staged = true;
	if (FAULT(PKGD_FAULT_STAGE_WRITE) ||
	    write_stage_file_opt(dirfd, "archive.zip", data, length,
				 0444, false) < 0 ||
	    mkdirat(dirfd, "zipfs", 0555) < 0 ||
	    stage_native_libs(dirfd, data, length, &record->manifest,
			      false) < 0)
		goto done;
	{
		cJSON *object = record_to_json(record);

		if (!object) {
			errno = ENOMEM;
			goto done;
		}
		json = cJSON_PrintUnformatted(object);
		cJSON_Delete(object);
		if (!json) {
			errno = ENOMEM;
			goto done;
		}
	}
	if (write_stage_file_opt(dirfd, "record.json", json, strlen(json),
				 0444, false) < 0)
		goto done;
	{
		const pkgd_config *app = record_app(record);

		if (app && (descriptor_text(record, app, &descriptor) < 0 ||
			    write_stage_file_opt(dirfd, "application.desktop",
						 descriptor, strlen(descriptor),
						 0444, false) < 0))
			goto done;
	}
	if (fchmod(dirfd, 0555) < 0 || fsync(dirfd) < 0)
		goto done;
	close(dirfd);
	dirfd = -1;
	if (format(root_path, sizeof(root_path), "%s/%s",
		   PKGD_STORE, record->root) < 0)
		goto done;
	if (remove_tree_path(root_path) < 0 ||
	    rename(stage_path, root_path) < 0)
		goto done;
	staged = false;
	placed = true;
	/* Reading it back looks for the archive where the record says it is. */
	if (mount_root(record) < 0 || record_readback(json) < 0 ||
	    (displaced && app_data_displace(record->manifest.id, displaced) < 0))
		goto done;
	if (old_root[0] &&
	    format(old_path, sizeof(old_path), "%s/%s",
		   PKGD_STORE, old_root) == 0) {
		(void)unmount_root_name(old_root);
		(void)remove_tree_path(old_path);
	}
	if (!replacing) {
		pkgd_record *grown = realloc(
			batch->records,
			(batch->count + 1U) * sizeof(*batch->records));
		if (!grown) {
			errno = ENOMEM;
			goto done;
		}
		batch->records = grown;
		replace = batch->count++;
	}
	batch->records[replace] = *record;
	(void)history_upsert(batch->history_root, record);
	if (batch->updated_count >= batch->updated_cap) {
		size_t ncap = batch->updated_cap ? batch->updated_cap * 2U : 32U;
		size_t *grown = realloc(batch->updated_idx,
					ncap * sizeof(*grown));
		if (grown) {
			batch->updated_idx = grown;
			batch->updated_cap = ncap;
		}
	}
	if (batch->updated_count < batch->updated_cap)
		batch->updated_idx[batch->updated_count++] = replace;
	result = 0;
done:
	failure = errno;
	if (dirfd >= 0)
		close(dirfd);
	if (staged)
		(void)remove_tree_path(stage_path);
	/* The one before it, if any, is as it was. */
	if (result < 0 && placed && unmount_root_name(record->root) == 0)
		(void)remove_tree_path(root_path);
	free(descriptor);
	free(json);
	free(data);
	free(record);
	errno = failure;
	return result;
}

/* Only a package of the image: whatever else is in the store may be the user's. */
static bool system_root_stale(const struct sys_reconcile_batch *batch, const char *name)
{
	char path[PKGD_PATH_MAX];
	void *data = NULL;
	size_t length = 0;
	cJSON *object;
	const char *root;
	bool stale;

	if (transient_name_valid(name, ".sys-"))
		return true;
	if (!root_valid(name))
		return false;
	for (size_t i = 0; i < batch->count; i++)
		if (!strcmp(batch->records[i].root, name))
			return false;
	if (format(path, sizeof(path), "%s/%s/record.json", PKGD_STORE, name) < 0 ||
	    read_small_file(path, &data, &length, PKGD_INDEX_MAX) < 0)
		return false;
	object = cJSON_ParseWithLength(data, length);
	free(data);
	root = json_string(object, "root");
	stale = cJSON_IsTrue(cJSON_GetObjectItem(object, "systemPackage")) &&
		root && !strcmp(root, name);
	cJSON_Delete(object);
	return stale;
}

/* What earlier versions of the image left behind. The index names what is in use. */
static void system_roots_clean(const struct sys_reconcile_batch *batch)
{
	char buffer[4096], path[PKGD_PATH_MAX];
	ssize_t length;
	bool removed;
	int fd;

	do {
		removed = false;
		fd = open(PKGD_STORE, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0)
			return;
		/* Entries may move while others are removed, so look again after that. */
		while ((length = getdents64(fd, buffer, sizeof(buffer))) > 0) {
			for (size_t at = 0; at < (size_t)length;) {
				pkgd_dir_entry *entry = (pkgd_dir_entry *)(buffer + at);

				if (!entry->record_length ||
				    at + entry->record_length > (size_t)length)
					break;
				at += entry->record_length;
				if (!system_root_stale(batch, entry->name) ||
				    format(path, sizeof(path), "%s/%s",
					   PKGD_STORE, entry->name) < 0)
					continue;
				if (unmount_root_name(entry->name) < 0 ||
				    remove_tree_path(path) < 0)
					report_error(path, errno);
				else
					removed = true;
			}
		}
		close(fd);
	} while (removed);
}

static void system_packages_reconcile(int bus)
{
	int dirfd;
	char buffer[4096];
	ssize_t length;
	struct sys_reconcile_batch batch = {0};
	bool stored = true;

	dirfd = open(system_packages_dir,
		     O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd < 0)
		return;
	if (index_load(&batch.records, &batch.count) < 0 ||
	    index_read(&batch.history_root) < 0) {
		report_error("load system package index",errno);
		close(dirfd);
		free(batch.records);
		cJSON_Delete(batch.history_root);
		return;
	}
	if (!batch.history_root) {
		batch.history_root = cJSON_CreateObject();
		if (!batch.history_root ||
		    !cJSON_AddNumberToObject(batch.history_root, "version", 2) ||
		    !cJSON_AddArrayToObject(batch.history_root, "history")) {
			close(dirfd);
			free(batch.records);
			cJSON_Delete(batch.history_root);
			return;
		}
	}
	{
		void *inv = NULL;
		size_t inv_len = 0;

		if (read_small_file(system_image_inventory, &inv, &inv_len,
				    65536U) == 0 && inv) {
			char *s = malloc(inv_len + 1U);

			if (s) {
				memcpy(s, inv, inv_len);
				s[inv_len] = '\0';
				batch.inventory_data = s;
			}
			free(inv);
		}
	}
	while ((length = getdents64(dirfd, buffer, sizeof(buffer))) > 0) {
		for (size_t at = 0; at < (size_t)length;) {
			pkgd_dir_entry *entry = (pkgd_dir_entry *)(buffer + at);
			size_t nlen;
			char full[PKGD_PATH_MAX];

			if (!entry->record_length ||
			    at + entry->record_length > (size_t)length)
				break;
			at += entry->record_length;
			if (!strcmp(entry->name, ".") ||
			    !strcmp(entry->name, ".."))
				continue;
			nlen = strlen(entry->name);
			if (nlen < 5U || strcmp(entry->name + nlen - 4U, ".zip"))
				continue;
			if (format(full, sizeof(full), "%s/%s",
				   system_packages_dir, entry->name) < 0)
				continue;
			if (install_system_archive(bus, full, &batch) < 0)
				report_error(entry->name, errno);
		}
	}
	close(dirfd);
	{
		int storefd=ensure_store();
		if(storefd<0)
			report_error("sync system package store",errno);
		else if(fsync(storefd)<0)
			report_error("sync system package store",errno);
		if(storefd>=0)close(storefd);
	}
	if (batch.updated_count > 0 || index_pruned_system) {
		const pkgd_record **updates = batch.updated_count ? calloc(
			batch.updated_count,sizeof(*updates)) : NULL;
		stored = false;
		if (updates || !batch.updated_count) {
			for (size_t i = 0; i < batch.updated_count; i++)
				updates[i] = &batch.records[batch.updated_idx[i]];
			if (index_store_batch(batch.records, batch.count,
					      updates, batch.updated_count) < 0)
				report_error("system-packages-index", errno);
			else
				stored = true;
			free(updates);
			} else
				report_error("system-packages-index allocation",ENOMEM);
	}
	if (stored)
		system_roots_clean(&batch);
	free(batch.inventory_data);
	free(batch.updated_idx);
	free(batch.records);
	cJSON_Delete(batch.history_root);
}

#ifdef PKGD_TEST
void pkgd_test_system_packages(const char*directory){
	system_packages_dir=directory;
	system_packages_reconcile(-1);
	system_packages_dir=PKGD_SYSTEM_PACKAGES_DIR;
}
#endif

/* Children may only interrupt this wait, never a request in progress. */
static int service_wait(int bus,int timeout_ms,const sigset_t*unblocked){
	struct pollfd items[2]={{.fd=bus,.events=POLLIN},{.fd=service_wake,.events=POLLIN}};
	const struct timespec timeout={.tv_sec=timeout_ms/1000,.tv_nsec=(long)(timeout_ms%1000)*1000000L};
	uint64_t wakes;
	if(ppoll(items,2,timeout_ms<0?NULL:&timeout,unblocked)<0)return -1;
	if(items[1].revents)(void)read(service_wake,&wakes,sizeof(wakes));
	return ipcbus_poll(bus,0);
}

static int service_run(volatile int*stop,const sigset_t*unblocked){

	struct sigaction action={.sa_handler=app_child_signal};
	const char*ready;int bus;
	STAGE("startup");
	service_stop=stop;
	if(signal(SIGPIPE,SIG_IGN)==SIG_ERR)return -1;
	sigemptyset(&action.sa_mask);
	if(sigaction(SIGCHLD,&action,NULL)<0)return -1;
	if((bus=ipcbus_create())<0)return -1;
	app_epoch=ipcbus_bus_id(bus);
	if(app_channels_create(bus)<0){ipcbus_destroy(bus);return -1;}
	if(ipcbus_set_policy(bus,PKGD_PATH,0,-1)<0||ipcbus_set_policy(bus,PKGD_APPS_PATH,0,-1)<0||
	   ipcbus_set_policy(bus,PKGD_PACKAGES_PATH,0,-1)<0||ipcbus_set_mode(bus,0555)<0){
		ipcbus_destroy(bus);return -1;
	}
	if(publish_policy(bus)<0){ipcbus_destroy(bus);return -1;}
	launch_adopt_all(bus);
	if(ipcbus_watch_names(bus,CONF_BUS_PATH,confd_event,NULL)<0||
	   ipcbus_watch_properties(bus,"/kernel/mounts",mount_event,NULL)<0){ipcbus_destroy(bus);return -1;}
	reconcile_delay=0;reconcile_at=0;
	reconcile_confd_event=reconcile_mount_event=false;
	namespace_reconcile_pending=tzdata_reconcile_pending=false;
	uint64_t mounts=mount_generation(bus);
	(void)store_start(bus);
	for(unsigned attempt=0;attempt<100;attempt++){
		if(tzdata_settle(bus)==0)break;
		if(usleep(10000)<0)break;
	}
	namespace_reconcile_startup=true;
	for(unsigned attempt=0;attempt<100;attempt++){
		if(app_namespaces_settle(bus)==0)break;
		if(usleep(10000)<0)break;
	}
	namespace_reconcile_startup=false;
	(void)reconcile_next(bus,mounts);
	package_events_epoch=ipcbus_bus_id(bus);
	package_events_revision=0;
	int events=ipcbus_create_channel(bus,PKGD_PACKAGES_PATH,PKGD_PACKAGE_EVENTS);
	int snapshot=ipcbus_create_method(bus,PKGD_PACKAGES_PATH,"Snapshot",package_snapshot,NULL);
	if(events<0||snapshot<0||ipcbus_chmod(events,0400)<0||ipcbus_chmod(snapshot,0500)<0){
		ipcbus_destroy(bus);return -1;
	}
	int relaunched=ipcbus_create_channel(bus,PKGD_APPS_PATH,PKGD_APPS_RELAUNCHED);
	/* Only root reads it where the group cannot be given. */
	if(relaunched<0||ipcbus_chmod(relaunched,
		ipcbus_chown(relaunched,(uid_t)-1,WINDOW_SESSION_GID)<0?0400:0440)<0){
		ipcbus_destroy(bus);return -1;
	}
	int query_identity_handle;
	if(republish_grants(bus)<0||mutation_method(bus,"Install",PKGD_METHOD_INSTALL)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"List",method,(void*)(uintptr_t)PKGD_METHOD_LIST)<0||
	   (query_identity_handle=ipcbus_create_method(bus,PKGD_PATH,"QueryIdentity",query_identity,NULL))<0||
	   ipcbus_chmod(query_identity_handle,0500)<0||
	   ipcbus_create_method_mode(bus,PKGD_PATH,"QuerySession",0500,query_session,NULL)<0||
	   mutation_method(bus,"Remove",PKGD_METHOD_REMOVE)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"Launch",method,(void*)(uintptr_t)PKGD_METHOD_LAUNCH)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"CheckDrivingActivity",method,(void*)(uintptr_t)PKGD_METHOD_CHECK_DRIVING)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"LaunchDelegated",apps_launch_delegated,NULL)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"PrepareDelegated",apps_prepare_builtin,NULL)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"Stop",method,(void*)(uintptr_t)PKGD_METHOD_STOP)<0||
	   ipcbus_create_method(bus,PKGD_PATH,"Clear",method,(void*)(uintptr_t)PKGD_METHOD_CLEAR)<0||
	   ipcbus_create_method(bus, PKGD_PATH, "ResolveIntent", method,
				(void *)(uintptr_t)PKGD_METHOD_RESOLVE_INTENT) < 0 ||
	   ipcbus_create_method(bus, PKGD_PATH, "StartService", method,
				(void *)(uintptr_t)PKGD_METHOD_START_SERVICE) < 0 ||
	   ipcbus_create_method(bus, PKGD_PATH, "Broadcast", method,
				(void *)(uintptr_t)PKGD_METHOD_BROADCAST) < 0 ||
	   ipcbus_create_method(bus,PKGD_APPS_PATH,"Register",apps_register,NULL)<0||
	   ipcbus_create_method(bus,PKGD_APPS_PATH,"Enumerate",apps_list,NULL)<0||
	   ipcbus_create_method(bus,PKGD_APPS_PATH,"Unregister",apps_unregister,NULL)<0){
		ipcbus_destroy(bus);return -1;
	}
	service_bus=bus;
	package_events_channel=events;
	relaunched_channel=relaunched;
	if((ready=getenv("ESYSMGR_STARTUP_FD"))){int fd=atoi(ready);if(fd>=3){(void)write(fd,"OK\n",3);close(fd);}}
	while(!*stop){
		/* Only a test's own thread can hold the admission here. */
		int timeout=PKGD_RECONCILE_DELAY_MIN;
		pkgd_snapshot_reap(false);
		if(admit()){
			if((app_child_event||app_children)&&!test_external_event_bus)
				service_reap(bus);
			timeout=reconcile_run(bus);
			release();
		}
		if(service_wait(bus,timeout,unblocked)<0&&errno!=EINTR)break;
	}
	launch_reap();
	pkgd_snapshot_reap(true);
	for(size_t i=0;i<child_count;i++)(void)app_cgroup_stop(children[i].cgroup,false);
	for(size_t i=0;i<child_count;i++)
		if(children[i].pid>0&&!children[i].adopted)(void)child_stop(children[i].pid,true);
	while(child_count)child_forget(child_count-1);
	app_children_reap(bus);
	ipcbus_destroy(bus);service_bus=-1;
	app_bus = -1;
	memset(app_snapshots, 0, sizeof(app_snapshots));
	return 0;
}

int pkgd_service(volatile int*stop){
	sigset_t blocked,previous,unblocked;
	int result;
	sigemptyset(&blocked);
	sigaddset(&blocked,SIGCHLD);
	if(sigprocmask(SIG_BLOCK,&blocked,&previous)<0)return -1;
	/* The caller may have had it blocked already. */
	unblocked=previous;
	sigdelset(&unblocked,SIGCHLD);
	service_stop=stop;
	/* Kept open for good, as a signal may use it at any time. */
	if(service_wake<0)service_wake=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
	result=service_wake<0?-1:service_run(stop,&unblocked);
	(void)sigprocmask(SIG_SETMASK,&previous,NULL);
	/* A start that failed must not leave later requests of this process canceled. */
	service_stop=NULL;store_unavailable=false;store_error=0;
	return result;
}
