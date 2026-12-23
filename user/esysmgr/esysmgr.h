/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * esysmgr: the service manager, which runs as init
 *
 * Units come from YAML or JSON files in esysmgr's format: groups that
 * gather others, services, timers, sockets, mounts, and actions that shut
 * the system down. Each has a status, and what it requires, wants, comes
 * after and conflicts with decides when it may start and what stops with
 * it. One epoll loop waits for everything: children ending and signals
 * through a signalfd, deadlines through a timerfd, each service's control
 * group through its cgroup.events, sockets, logs, and IPCBUS, which is
 * how esysctl and anyone else talk to it.
 */
#ifndef ESYSMGR_H
#define ESYSMGR_H
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<sys/types.h>
#include<list.h>
#include<ipcbus.h>

#define ESYSMGR_BUS_PATH "/system/esysmgr"
// where session scopes are made and managed
#define ESYSMGR_SESSIONS_PATH ESYSMGR_BUS_PATH "/sessions"
// one owner may hold this many, and a service this many; each is a connection's channels
#define ESYSMGR_SCOPES_PER_OWNER 64
#define ESYSMGR_SCOPES_PER_SERVICE 256
// where each unit's control group is
#define ESYSMGR_CGROUP "/sys/fs/cgroup/system"

/* ------------------------------------------------------------- config tree */

// a parsed YAML or JSON document, whichever it came from
typedef enum cfg_kind{
	CFG_NULL,
	CFG_SCALAR,
	CFG_LIST,
	CFG_MAP,
}cfg_kind;

typedef struct cfg cfg;
struct cfg{
	cfg_kind kind;
	// a scalar's text; a map's keys go with items, room for cap of them
	char*value;
	size_t count,cap;
	char**keys;
	cfg**items;
	// where it came from, for messages
	int line;
};

// cfg.c: the document in a file, by its extension; NULL with *error saying why
extern cfg*cfg_load_file(const char*path,char*error,size_t len);
extern cfg*cfg_load_yaml(const char*text,size_t len,char*error,size_t elen);
extern void cfg_free(cfg*c);
extern cfg*cfg_dup(const cfg*c);
// drop-ins: what over says goes into base, maps merged key by key; false when out of memory, base then half merged
extern bool cfg_merge(cfg*base,const cfg*over);
extern const cfg*cfg_get(const cfg*map,const char*key);
extern const char*cfg_str(const cfg*c);
// a scalar as a bool, a number, or seconds that may have a fraction; false when it is none
extern bool cfg_bool(const cfg*c,bool*out);
extern bool cfg_long(const cfg*c,long*out);
extern bool cfg_seconds(const cfg*c,uint64_t*ms);
// a scalar or a list of scalars as strings, NULL terminated, duplicated
extern char**cfg_strings(const cfg*c);

/* -------------------------------------------------------------- utilities */

extern void strv_free(char**v);
extern size_t strv_len(char*const*v);
extern char**strv_add(char**v,const char*s);
extern char**strv_add_pair(char**v,const char*key,const char*value);
extern bool strv_has(char*const*v,const char*s);
// a command line split the way a shell would, quotes and backslashes and all
extern char**split_command(const char*text);
extern int mkdir_p(const char*path,mode_t mode);
extern char*read_text(const char*path,size_t*len);
// a unit file's text: a file, of a size a unit file may be, else NULL with errno
extern char*read_config(const char*path,size_t*len);
// a field of a line of /proc/self/mounts, its \ooo escapes undone in place, and *at past it
extern char*mount_field(char**at);
// whether something is mounted on path, and what and of which type, when asked, for the one on top
extern bool mounted_at(const char*path,char*source,size_t slen,char*fstype,size_t flen);
extern int write_text(const char*path,const char*text);
// the names in a folder, sorted; NULL with errno for one that is not there, ENOENT or ENOTDIR, or could not be read
extern char**list_dir(const char*path);
extern uint64_t now_ms(void);
// a user or group by name or number, its home and supplementary groups with users
extern int lookup_user(const char*name,uid_t*uid,gid_t*gid,char**home);
extern int lookup_group(const char*name,gid_t*gid);
extern int user_groups(const char*user,gid_t primary,gid_t*groups,size_t cap,size_t*count);
extern int signal_number(const char*name);
extern const char*signal_name(int sig);

// log.c: bounded logging over IPCBUS
#define LOG_ERR    3
#define LOG_WARN   4
#define LOG_NOTICE 5
#define LOG_INFO   6
#define LOG_DEBUG  7
extern void mgr_log(int level,const char*fmt,...) __attribute__((format(printf,2,3)));
extern void log_init(void);
extern int log_service_streams(const char*unit,int*fds);
extern void log_service_stopped(const char*unit);

/* --------------------------------------------------------------- the loop */

typedef void(*watch_fn)(void*ctx,uint32_t events);
typedef struct watch watch;
// loop.c: call fn whenever fd has events (EPOLL*), until unwatched
extern watch*watch_fd(int fd,uint32_t events,watch_fn fn,void*ctx);
extern void unwatch(watch*w);

typedef struct mgr_timer mgr_timer;
typedef void(*timer_fn)(mgr_timer*t);
struct mgr_timer{
	list node;
	bool armed;
	// monotonic milliseconds
	uint64_t due;
	// the loop's round it was armed in, which fires only what was armed before it
	uint64_t round;
	timer_fn fn;
	void*ctx;
};
extern void timer_arm(mgr_timer*t,uint64_t due);
extern void timer_arm_in(mgr_timer*t,uint64_t ms);
extern void timer_cancel(mgr_timer*t);

extern int loop_init(void);
// one round: wait for something, up to timeout_ms, and handle it
extern void loop_run_once(int timeout_ms);
// a child ended: who and how, for whoever started it
typedef void(*child_fn)(void*ctx,pid_t pid,int status);
extern void child_watch(pid_t pid,child_fn fn,void*ctx);
extern void child_unwatch(pid_t pid);
// what the signalfd delivers besides SIGCHLD
extern void loop_on_signal(void(*fn)(int sig));

/* ------------------------------------------------------------------ units */

typedef enum unit_type{
	UNIT_GROUP,
	UNIT_ACTION,
	UNIT_SERVICE,
	UNIT_MOUNT,
	UNIT_TIMER,
	UNIT_SOCKET,
	UNIT_GATE,
	UNIT_TYPES,
}unit_type;

typedef enum unit_status{
	STAT_STOPPED,
	STAT_START_WAITING,
	STAT_STARTING,
	// done and inactive, as a group or a service run once
	STAT_STARTED,
	// a process or resource is there
	STAT_RUNNING,
	STAT_STOP_WAITING,
	STAT_STOPPING,
	STAT_COUNT,
}unit_status;

// why a unit is being started, kept across a stop that delays it
typedef enum unit_start_origin{
	UNIT_START_EXTERNAL,
	UNIT_START_LEASE,
	UNIT_START_RESTART,
	UNIT_START_ACTIVATION,
}unit_start_origin;

typedef enum unit_result{
	RES_NONE,
	RES_SUCCESS,
	RES_FAILED,
	// its conditions did not hold, which counts as done
	RES_SKIPPED,
}unit_result;

typedef enum restart_mode{
	RESTART_NONE,
	RESTART_ALWAYS,
	RESTART_FAILED,
	RESTART_SUCCESS,
}restart_mode;

// what a dependency says, from the unit that has it to the one it names
typedef enum dep_kind{
	DEP_AFTER,
	DEP_WANTS,
	DEP_REQUIRES,
	DEP_CONFLICTS,
	DEP_KINDS,
}dep_kind;

typedef struct unit unit;

#define RESTART_LIMIT_MAX 64

typedef struct unit_ops{
	// the type's section of a unit file, once the common keys are read
	int(*parse)(unit*u,const cfg*section,char*error,size_t len);
	// begin starting, and stopping: the unit calls unit_active or unit_stopped when done
	int(*start)(unit*u);
	void(*stop)(unit*u);
	void(*timeout)(unit*u);
	// reload in place, ENOTSUP when it cannot
	int(*reload)(unit*u);
	// restart in place, ENOTSUP when it has no way to, which is then a stop and a start
	int(*restart)(unit*u);
	// what status shows besides the common fields, as key and value pairs
	void(*describe)(unit*u,void*writer);
	void(*free)(unit*u);
}unit_ops;

typedef struct dep{
	list node;
	char*from;
	char*to;
	dep_kind kind;
	// from a link folder rather than the unit file, which reload keeps apart
	bool link;
	// the unit whose file, or link folder, said it
	char*origin;
}dep;

struct unit{
	list node;
	char*name;
	unit_type type;
	const unit_ops*ops;
	char*description;
	// the file it came from, NULL for a built in one
	char*source;
	restart_mode restart;
	// restarts allowed within interval, 0 for any number, RESTART_LIMIT_MAX at most; delay before one
	unsigned restart_limit;
	uint64_t restart_interval;
	uint64_t restart_delay;
	// 0 for none
	uint64_t timeout_start;
	uint64_t timeout_stop;
	uint64_t timeout_running;
	// started only when these exist, rechecked every condition_retry ms when given
	char**cond_path_exists;
	char**cond_path_not_exists;
	char**cond_char_device;
	char**cond_directory;
	char**cond_bus_object;
	uint64_t condition_retry;
	bool condition_block_event;
	// what enable links it into
	char**install_wanted_by;
	char**install_required_by;

	unit_status status;
	unit_result result;
	// why it last failed, for status
	char*reason;
	uint64_t since;
	// monotonic milliseconds it last became active, and last went down, 0 for never
	uint64_t active_enter,inactive_enter;
	// asked to be up, and kept so by restarts
	bool wanted;
	// asked to stop, not by its own end nor a restart, since it was last asked to start
	bool stop_asked;
	// stopping as part of a restart, or asked to start while stopping
	bool restart_after_stop;
	// where a start delayed by that stop came from
	unit_start_origin restart_origin;
	// the walk of marks that last marked it to stop, how and how deep: once is enough in one walk
	unsigned stop_walk,stop_flags,stop_depth;
	// stopping because it did not start in time: it failed
	bool failing;
	// a restart is due at restart_timer
	bool restarting;
	uint64_t restart_times[RESTART_LIMIT_MAX];
	unsigned restart_count;
	mgr_timer restart_timer;
	mgr_timer timeout_timer;
	mgr_timer condition_timer;
	// staged by a reload, put in place while the unit is inactive
	unit*pending;
	// seen in the latest load
	bool loaded;
	/*
	 * unit.c's index, built again whenever units or dependencies change:
	 * whom it names in dependencies of each kind, [0], and who names it,
	 * [1]; a unit it requires that there is not; and, while units wait on
	 * each other, which of them it waits in a ring with.
	 */
	struct{unit**v;size_t n,cap;}links[DEP_KINDS][2];
	const char*missing;
	unsigned scc,scc_index,scc_low;
	bool scc_on;
	void*data;
};

// unit.c
extern list_queue units;
extern list_queue deps;
extern unit*unit_find(const char*name);
extern const char*unit_type_name(unit_type type);
extern bool unit_type_parse(const char*name,unit_type*type);
extern const char*unit_status_name(unit_status status);
extern const char*unit_result_name(unit_result result);
extern bool unit_active(const unit*u);
extern bool unit_inactive(const unit*u);
// ask for a unit to be started or stopped, with what goes along: 0, or an errno
extern int unit_start(unit*u);
extern int unit_start_for_lease(unit *u);
extern int unit_stop(unit*u);
extern int unit_stop_for_lease(unit*u);
extern int unit_restart(unit*u);
// a stop and a start, whatever restart action it has, with what requires it going down and back too
extern int unit_cycle(unit*u);
// the same for a socket or bus activation, which does not take a leased unit over
extern int unit_cycle_for_activation(unit*u);
// for a shutdown: every unit but the actions
extern void unit_stop_all(void);
/*
 * What a timer, a socket or a bus activation does to what it starts:
 * nothing to one up or on its way, a run-once service that ran already is
 * run again, anything else is started. *started says whether it was.
 */
extern int unit_activate(unit*u,bool*started);
extern int unit_reload(unit*u);
// from a type: starting is done (RUNNING or STARTED), or the unit is down with result
extern void unit_set_active(unit*u,unit_status status);
extern void unit_set_stopped(unit*u,unit_result result,const char*reason);
// the unit is going down by itself, as a service whose process ended: stop it from now
extern void unit_set_stopping(unit*u);
extern void unit_set_reason(unit*u,const char*fmt,...) __attribute__((format(printf,2,3)));
// work through every unit waiting for something, until nothing moves
extern void unit_dispatch(void);
extern void unit_free(unit*u);
// the defaults and timers of a unit just made
extern void unit_init(unit*u);
extern bool service_role_path_valid(const char *source,const char *name);
// put the definition a reload staged in place, the unit being down
extern void unit_apply_pending(unit*u);
// whom a unit names in its deps of a kind, or who names it
extern size_t unit_deps(const unit*u,dep_kind kind,bool reverse,unit**out,size_t cap);
extern unit*unit_dep_at(const unit*u,dep_kind kind,bool reverse,size_t index);
// units or dependencies were added or taken away: the index is built again when next used
extern void unit_index_invalidate(void);
// new forms put in place leave the index be while held, the holder making it dirty after
extern void unit_index_hold(bool hold);
// the pre-reload index, for replacing definitions one by one
extern unit*unit_lookup_stale(const char*name);
// a unit changed status: to whoever listens
extern void (*unit_on_change)(unit*u);

// load.c
// every unit file again; keep_going leaves out a file in error, rather than all of them
extern int load_units(char*error,size_t len,bool keep_going);
extern int unit_enable(const char*name,bool enable,char*error,size_t len);

// the types
extern const unit_ops group_ops,action_ops,service_ops,mount_ops,timer_ops,socket_ops;
extern const unit_ops gate_ops;

// socket.c: listen again once its service is down
extern void socket_service_stopped(unit*socket);
/*
 * The listening descriptors a running socket hands its service, the first
 * cap of them in out, and how many there are; and a connection it accepted
 * for it, -1 for none. A service finds its sockets through socket_target,
 * every time, so nothing it keeps goes stale when either is reloaded.
 */
extern size_t socket_fds(unit*socket,int*out,size_t cap);
extern int socket_take_connection(unit*socket);
// service.c: the prefixes a service is started for when an IPCBUS method under one is called
extern char**service_bus_prefixes(unit*u);
// service.c: whose those prefixes are, the account its start action runs as
extern int service_bus_account(unit*u,uid_t*uid,gid_t*gid);
// service.c: the prefixes it publishes under without being started for them
extern char**service_bus_declared(unit*u);
extern char**service_bus_owned(unit*target);
extern bool service_lease_idle(unit *target, uint64_t *idle);
extern bool service_lease_authorized(unit *target,const ipcbus_message *msg);
extern bool service_lease_watch_authorized(const ipcbus_message *msg);
extern bool service_lease_role_default_allowed(const ipcbus_message *msg);
extern bool service_lease_quota_reached(size_t total,size_t owned,size_t unprivileged,uid_t uid);
extern int32_t lease_acquire(int bus, ipcbus_call *call, const ipcbus_message *msg, void *userdata);
extern int32_t lease_release(int bus, ipcbus_call *call, const ipcbus_message *msg, void *userdata);
extern int32_t lease_release_all(int bus, ipcbus_call *call, const ipcbus_message *msg, void *userdata);
extern void lease_cancel(int bus, int handle, const ipcbus_message *msg, void *userdata);
extern bool lease_owner_has(uint64_t owner);
extern bool lease_unit_tracked(unit *target);
extern void lease_client_died(uint64_t owner);
extern void lease_unit_changed(unit *target);
extern void lease_recheck_all(void);
extern void lease_start(unit *target, unit_start_origin origin);
extern void lease_external_start(unit *target);
extern int service_start_bound(unit*target,uint64_t lease_bus);
extern void service_client_died(uint64_t bus);
extern bool service_client_bound(uint64_t owner);
extern bool bus_client_watched(uint64_t owner);
extern void bus_client_hold(uint64_t owner);
extern void bus_client_unlink(uint64_t owner);
extern void service_test_before_start_bound(uint64_t lease_bus);
extern void bus_test_client_gone(uint64_t owner);
extern int bus_prepare_reservations(list_queue*staged);
extern void bus_reserve_units(void);
extern void bus_delegated_changed(uint64_t handle,pid_t pid,int status);
extern int bus_manager_fd(void);
extern int bus_bind_unit(unit*target,int manager,int recipient,uint64_t lease_bus);
// service.c: how its main process last ended, 128+N for signal N; -1 before it has
extern int service_exit_code(unit*u);
// service.c: the active service cgroup pid is in, empty with ESRCH when there is none
extern int service_cgroup_of_pid(pid_t pid,char*out,size_t len);
extern int service_spawn_delegated(const char*role,const char*display,
	const char*app,ipcbus_view args,int output,uint64_t*handle,pid_t*pid);
extern int service_signal_delegated(uint64_t handle,int signal_number);
extern int service_pause_delegated(pid_t caller,const char*display,pid_t target,uint64_t starttime,bool pause);
// service.c: whether that service may make session scopes for user processes
extern bool service_session_scopes(const char*path);
// service.c: whether name is an output's number as the session writes it
extern bool delegated_display_identifier(const char*name);
// timer.c and socket.c: what they start
extern const char*timer_target(unit*u);
extern const char*socket_target(unit*u);
// timer.c: the unit a timer starts went up or down, which some of its times count from
extern void timer_target_changed(unit*timer);

/* -------------------------------------------------------------- the system */

typedef enum shutdown_kind{
	SHUTDOWN_NONE,
	SHUTDOWN_POWEROFF,
	SHUTDOWN_REBOOT,
	SHUTDOWN_HALT,
	// a test boot's end: everything stopped, esysmgr exits and the kernel reports how
	SHUTDOWN_EXIT,
}shutdown_kind;

// shutdown.c: stop everything and end the system; true once it began
extern void shutdown_begin(shutdown_kind kind);
// SHUTDOWN_EXIT ending in exit(code)
extern void shutdown_exit(int code);
extern bool shutting_down(void);
extern void shutdown_dispatch(void);
extern const char*shutdown_kind_name(shutdown_kind kind);

// bus.c: the control interface, and starting a unit when its IPCBUS method is called
extern int bus_init(void);
extern void bus_unit_changed(unit*u);
extern int bus_add_activator(unit*u,const char*prefix);
extern int bus_protect_unit(unit*u);
extern void bus_remove_activators(unit*u);
// after a load: every service's bus-activate prefixes, and no others, have an activator
extern void bus_sync_activators(void);
// a kernel method with {key: value}, or nothing when key is NULL: 0, or an errno
extern int bus_kernel_call(const char*path,const char*method,const char*key,const char*value);
// whether anything is on the bus at or under path
extern bool bus_object_exists(const char*path);
// a kernel method with args, which stay the caller's, NULL for none: 0, or an errno
struct ipcbus_value;
extern int bus_kernel_call_with(const char*path,const char*method,const struct ipcbus_value*args);
// cgroup.c: a unit's control group and what is in it
typedef struct cgroup_watch cgroup_watch;
typedef void(*cgroup_empty_fn)(void*ctx);
extern cgroup_watch*cgroup_open(const char*name,int*error,cgroup_empty_fn empty,void*ctx);
extern void cgroup_close(cgroup_watch*cg);
extern const char*cgroup_path(const cgroup_watch*cg);
extern bool cgroup_populated(cgroup_watch*cg);
extern int cgroup_join(cgroup_watch*cg,pid_t pid);
extern void cgroup_note_populated(cgroup_watch*cg);
extern size_t cgroup_pids(cgroup_watch*cg,pid_t*out,size_t cap);
extern int cgroup_kill_all(cgroup_watch*cg);
extern int cgroup_signal(cgroup_watch*cg,int sig);
extern int cgroup_remove_empty_children(cgroup_watch*cg);
extern int cgroup_remove(cgroup_watch*cg);

// sessions.c: session scopes for services that start user processes
extern int sessions_init(int bus);
// an id no live scope has, which applications pkgd starts also take theirs from; 0 for none
extern uint64_t sessions_new_id(void);

// main.c
extern void config_unit_changed(unit*u);
extern void config_flush(void);
extern bool config_hold_mount(const char*path);
extern bool test_mode;
/* A kernel test boot: the manager may take test-only unit settings. */
extern bool test_boot;
// when esysmgr started, in monotonic milliseconds
extern uint64_t started_ms;
extern char**base_environ;

#endif
