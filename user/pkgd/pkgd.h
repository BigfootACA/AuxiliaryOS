/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PKGD_H
#define AUXILIARYOS_PKGD_H
#include<pkgd/manifest.h>
#include<pkgd/package-events.h>
#include<conf.h>
#include<stddef.h>
extern int pkgd_manifest_parse_stored(pkgd_manifest*out,const char*json,size_t length);
#include<app-accounting.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/types.h>

#define PKGD_PATH "/system/pkgd"
#define PKGD_STORE "/var/lib/auxiliaryos/packages"
#define PKGD_INDEX PKGD_STORE "/index.json"
#define PKGD_DATA "/var/lib/auxiliaryos/app-data"
#define PKGD_MAX PKGD_PACKAGE_LIMIT
#define PKGD_APPS_PATH "/system/apps"
#ifdef PKGD_TEST
#define PKGD_TEST_APPS_PATH "/tests/pkgd-apps"
#endif
#define PKGD_ARCHIVE_MAX (32U*1024U*1024U)
#define PKGD_ENTRY_MAX (8U*1024U*1024U)
#define PKGD_EXPANDED_MAX (64U*1024U*1024U)
#define PKGD_ENTRY_COUNT_MAX 4096U
#define PKGD_CLEAR_DEPTH_MAX 256U
/* What a caller may hand an application, and the one message that carries it. */
#define PKGD_LAUNCH_ARGS_MAX (16U*1024U)
#define PKGD_LAUNCH_ARGS_DEPTH 8U
#define PKGD_LAUNCH_ARGS_MESSAGE_MAX (PKGD_LAUNCH_ARGS_MAX+1024U)
#define PKGD_MANIFEST_MAX (1024U*1024U)
#define PKGD_SECURITY_NS "security/pkgd"
#define PKGD_ADDRESS_MAX 64U
#define PKGD_ADDRESS_COUNT_MAX 16U
#define PKGD_PERMISSION_NETWORK "aux.permission.network"
#define PKGD_PERMISSION_NOTIFICATIONS "aux.permission.notifications"
#define PKGD_PERMISSION_CLIPBOARD "aux.permission.clipboard"
#define PKGD_PERMISSION_FILES "aux.permission.portal.files"
#define PKGD_PERMISSION_FILES_WRITE "aux.permission.portal.files.write"
#define PKGD_PERMISSION_SYSTEM "aux.permission.system"
#define PKGD_PERMISSION_LAUNCH "aux.permission.launch"
#define PKGD_SYSTEM_PACKAGES_DIR "/kifs/share/auxiliaryos/packages"
#define PKGD_APP_ID_MAX (CONF_NAMESPACE_NAME_MAX - sizeof("app/"))
#define PKGD_CALL_TIMEOUT 150000
#define PKGD_PROMPT_TIMEOUT 120000
_Static_assert(PKGD_CALL_TIMEOUT>PKGD_PROMPT_TIMEOUT+16000,
	"pkgd calls must outlast the approval prompt and archive snapshot");
#define PKGD_APP_UID_BASE APP_UID_BASE
#define PKGD_APP_UID_END APP_UID_END

#ifdef PKGD_TEST
enum pkgd_fault{
	PKGD_FAULT_STAGE_WRITE,
	PKGD_FAULT_STAGE_FSYNC,
	PKGD_FAULT_STAGE_RENAME,
	PKGD_FAULT_STAGE_MOUNT,
	PKGD_FAULT_INDEX_WRITE,
	PKGD_FAULT_INDEX_FSYNC_FILE,
	PKGD_FAULT_INDEX_RENAME,
	PKGD_FAULT_INDEX_FSYNC_DIR,
	PKGD_FAULT_OLD_RENAME,
	PKGD_FAULT_OLD_REMOVE,
	PKGD_FAULT_REMOVE_UNMOUNT,
	PKGD_FAULT_REMOVE_RENAME,
	PKGD_FAULT_REMOVE_TRASH,
	PKGD_FAULT_RECOVER_NEW_UNMOUNT,
	PKGD_FAULT_RECOVER_NEW_REMOVE,
	PKGD_FAULT_RECOVER_NEW_MOUNT,
	PKGD_FAULT_RECOVER_OLD_UNMOUNT,
	PKGD_FAULT_RECOVER_OLD_REMOVE,
	PKGD_FAULT_RECOVER_OLD_RENAME,
	PKGD_FAULT_RECOVER_OLD_MOUNT,
	PKGD_FAULT_RECOVER_STAGE_REMOVE,
	PKGD_FAULT_RECOVER_TRASH_REMOVE,
	PKGD_FAULT_RECOVER_INDEX,
	PKGD_FAULT_RECOVER_FINISH,
	PKGD_FAULT_STARTUP_CLAIM,
	PKGD_FAULT_DATA_PREPARE_CRASH,
	PKGD_FAULT_REMOVE_DATA,
	PKGD_FAULT_RECOVER_DATA_REMOVE,
	PKGD_FAULT_REMOVE_DATA_CRASH,
	PKGD_FAULT_DATA_BEGIN_CRASH,
	PKGD_FAULT_DATA_IDENTITY_CRASH,
	PKGD_FAULT_DATA_CHOWN_CRASH,
};

extern void pkgd_test_fault(unsigned mask);
extern void pkgd_test_policy_invalid(int bus,bool invalid);
extern void pkgd_test_auto_confirm(bool enable);
extern void pkgd_test_fail_readback(void);
extern void pkgd_test_drop_privileges_error(int error);
extern const char*pkgd_test_stage(void);
extern int pkgd_test_install(int fd);
extern int pkgd_test_remove(const char*id);
extern int pkgd_test_uid_kill_once(uid_t uid,unsigned*found);
extern void pkgd_test_set_uid_kill_hook(void(*hook)(pid_t*pid,uid_t uid));
extern int pkgd_test_entry(const char*id,int64_t*code,char hash[65]);
extern int pkgd_test_recover(void);
extern int pkgd_test_namespaces_settle(int bus);
extern int pkgd_test_namespaces_pending(void);
extern int pkgd_test_namespaces_error(void);
extern int pkgd_test_pending(void);
extern int pkgd_test_startup(void);
extern void pkgd_test_system_packages(const char*directory);
extern void pkgd_test_system_image_inventory(const char*path);
extern int pkgd_test_reclaim_stale(void);
extern int pkgd_test_adopt(void);
extern int pkgd_test_session(pid_t child,uid_t runtime,uid_t own,const char*cgroup,pid_t caller,uid_t uid,
	char*session,size_t size,uid_t*found);
extern int pkgd_test_admit(void);
extern void pkgd_test_release(void);
extern int pkgd_test_confirm(int bus);
extern int pkgd_test_stop_child(pid_t pid);
extern int pkgd_test_stalled_file(int(*install)(int));
extern int pkgd_test_stalled_pool(int(*probe)(void));
extern int pkgd_test_launch(void);
extern int pkgd_test_event_channel(int bus);
extern int pkgd_test_owner_event_channel(int bus, uid_t uid);
extern int pkgd_test_event_path(char *path, size_t size);
extern int pkgd_test_owner_event_path(uid_t uid, char *path, size_t size);
extern void pkgd_test_fail_launch_ready(bool fail);
extern void pkgd_test_exit_launch_ready(bool exit_child);
extern uint64_t pkgd_test_instance(const char *id);
extern int pkgd_test_send_app_event(const char *path);
extern int pkgd_test_stop(const char *id);
extern pid_t pkgd_test_launch_as(uid_t uid,gid_t gid);
extern pid_t pkgd_test_launch_in(uid_t uid,gid_t gid,int attach_fd);
extern int pkgd_test_spawn_headless(const char*id,const char*entry);
extern bool pkgd_test_relaunch(int channel,pid_t pid);
extern int pkgd_test_relaunch_args(void);
extern int pkgd_test_running(const char*id);
extern void pkgd_test_service_reap(int bus);
extern size_t pkgd_test_live_instances(void);
extern int pkgd_test_install_as(uid_t uid,gid_t gid,int fd);
extern int pkgd_test_remove_as(uid_t uid,const char*id);
extern uid_t pkgd_test_runtime(void);
extern int pkgd_test_tzdata_settle(int bus);
extern int pkgd_test_tzdata_settle_with_policy(int bus,int policy_bus);
extern int pkgd_test_rollback_data(const char*id,uid_t uid);
extern int pkgd_test_clear_writer(const char*id,bool at_root,int wakeup,int ready);
extern int pkgd_test_session_policy(bool system);
extern int pkgd_test_window_policy(bool system,const pkgd_activity*activity);
extern int pkgd_test_window_record(const pkgd_activity*activity,char*text,size_t size);
extern int pkgd_test_launch_record(const pkgd_activity*activity,char*text,size_t size);
extern int pkgd_test_launch_target(const pkgd_activity*activity,bool system,
	const char*const*args,size_t count);
extern bool pkgd_test_system_granted(uid_t caller,bool system,const char*uses,const char*permission);
extern int64_t pkgd_test_launch_display(pid_t from,int64_t wanted,uid_t caller,const char*session);
extern int64_t pkgd_test_launch_asked(const pkgd_activity*activity,int64_t wanted,
	const char*const*args,size_t count);
extern int pkgd_test_display_present(int64_t display);
extern int pkgd_test_launch_on(const pkgd_manifest*manifest,uid_t owner,uid_t caller,const char*display);
extern int pkgd_test_launch_reuse(const char*mode,uint32_t running,uint32_t display);
extern int64_t pkgd_test_delegated_display(const char*display,size_t length);
extern int pkgd_test_principal(bool system,bool session,uid_t runtime,uid_t*uid,gid_t*gid);
extern int pkgd_test_drop_session(uint32_t groups,uint64_t capabilities);
extern uid_t pkgd_test_session_caller(pid_t caller);
extern uid_t pkgd_test_caller(pid_t child,uid_t runtime,pid_t caller,uid_t uid);
extern int pkgd_test_desktop_policy(bool system,uint32_t groups,uint64_t capabilities);
extern int pkgd_test_effective_desktop(bool system,uint32_t groups,uint64_t capabilities,
	uint32_t*out_groups,uint64_t*out_capabilities);
extern int pkgd_test_headless_effective_desktop(bool system,uint32_t groups,
	uint64_t capabilities,uint32_t*out_groups,uint64_t*out_capabilities);
extern int pkgd_test_component_policy(uid_t caller,uid_t owner,uid_t runtime,
	bool exported,bool granted);
#endif

extern int pkgd_archive_validate(const void*data,size_t length,pkgd_manifest*manifest,char hash[65]);
extern int pkgd_archive_hash(const void*data,size_t length,char hash[65]);
extern int pkgd_archive_validate_context(const void*data,size_t length,pkgd_manifest*manifest,
	char hash[65],const pkgd_manifest_context*context);
extern int pkgd_system_image_contains(const char*path,const char*hash);
extern int pkgd_read_archive(const char*path,pkgd_manifest*manifest,char hash[65]);
extern int pkgd_archive_extract(const void*data,size_t length,const char*entry,int directory);
extern int pkgd_archive_extract_file(
	const void *data, size_t length, const char *entry,
	int directory, const char *dest_name, mode_t mode, bool require_elf
);
extern int pkgd_security_init(int bus);
extern bool pkgd_policy_valid(int bus);
extern bool pkgd_installer(int bus,uid_t uid);
extern bool pkgd_driving_approved(int bus,const char*hash,const char*activity);
extern int pkgd_archive_authenticate(int bus,const void*data,size_t length,char signer[65]);
extern int pkgd_snapshot(int fd,void**data,size_t*length,unsigned timeout,bool(*alive)(void));
extern int pkgd_snapshot_child(int fd,int output);
extern void pkgd_snapshot_reap(bool stop);
extern int pkgd_service(volatile int*stop);
extern void pkgd_service_wake(void);

struct script_api;
struct pkgd_app;
extern const struct script_api*pkgd_app_api_table(size_t*count);
extern int pkgd_app_open(const char*id,bool network,const char*allowed,struct pkgd_app**app);
extern void pkgd_app_set_permissions(
	struct pkgd_app *app, bool notifications, bool clipboard
);
extern void pkgd_app_set_activity(
	struct pkgd_app *app, const char *activity, bool launcher, int schema
);
extern void pkgd_app_set_intent_action(
	struct pkgd_app *app, const char *action
);
extern void pkgd_app_close(struct pkgd_app*app);
extern int pkgd_network_allowlist(int bus,char*text,size_t size);
extern bool pkgd_permission_granted(int bus,const char*id,const char*permission);
extern bool pkgd_effective_network(int bus,const char*id,const pkgd_manifest*manifest);
extern void pkgd_apphost_read_grants(
	const char *id, bool *network, bool *notifications, bool *clipboard
);
extern bool pkgd_apphost_has_permission(const char *id, const char *permission);
extern bool pkgd_apphost_network_grant(const char*id);
#endif
