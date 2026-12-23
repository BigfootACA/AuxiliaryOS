#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sched.h>
#include<sys/auxmac.h>
#include<sys/auxv.h>
#include<sys/mman.h>
#include<sys/ipcbus.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<ipcbus.h>

extern int role_probe_usbd(const char *result, const char *backing);

static void app_events_probe_event(int bus,int sub,const ipcbus_message *msg,
	void *userdata)
{
	(void)bus;
	(void)sub;
	(void)msg;
	(void)userdata;
}

static const char *app_events_hold_event_file;

static void app_events_hold_event(int bus,int sub,const ipcbus_message *msg,
	void *userdata)
{
	int fd;
	const char *kind;
	(void)bus;
	(void)sub;
	(void)userdata;
	if (!msg || msg->type != IPCBUS_MSG_EVENT)
		return;
	kind = ipcbus_view_string(ipcbus_view_get(msg->value, "kind"), NULL);
	if (!kind || strcmp(kind, "exited"))
		return;
	fd = open(app_events_hold_event_file,
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd >= 0) {
		(void)write(fd, "event\n", 6);
		close(fd);
	}
}

static int app_events_hold_probe(const char *path_file,const char *ready_file,
	const char *revoked_file,const char *done_file,const char *event_file)
{
	char path[256] = {0}, result[32], control[16] = {0};
	int fd, error = 0;
	ssize_t length;
	fd = open(path_file, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 1;
	length = read(fd, path, sizeof(path) - 1);
	close(fd);
	if (length <= 0)
		return 1;
	path[length] = 0;
	pid_t maker = fork();
	if (maker < 0)
		error = errno;
	else if (!maker) {
		int bus = -1, sub = -1, maker_pipe[2] = {-1, -1};
		pid_t receiver;
		bus = ipcbus_create();
		if (bus < 0)
			_exit(1);
		app_events_hold_event_file = event_file;
		sub = ipcbus_subscribe(bus, path, "Events", app_events_hold_event, NULL);
		if (sub < 0 || pipe(maker_pipe) < 0)
			_exit(1);
		receiver = fork();
		if (receiver < 0)
			_exit(1);
		if (!receiver) {
			struct ipcbus_info info;
			struct ipcbus_recv_ent entries[16];
			uint32_t releases[16];
			unsigned int release_count=0;
			void *pool=MAP_FAILED;
			bool mapping_revoked=false;
			bool stopping = false;
			char byte;
			close(maker_pipe[1]);
			while ((length = read(maker_pipe[0], &byte, 1)) > 0)
				;
			if (length < 0)
				error = errno;
			close(maker_pipe[0]);
			if (!error && prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE,
						   0, 0, 0) < 0)
				error = errno;
			if(!error){
				if(ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info)<0)error=errno;
				else{
					/* A changed service identity must lose its old event pool. */
					pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0);
					if(pool==MAP_FAILED){
						mapping_revoked=errno==EACCES;
						if(!mapping_revoked)error=errno;
					}else error=EPERM;
				}
			}
			if(!error&&!mapping_revoked)error=EPROTO;
			fd = open(revoked_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
			if (fd >= 0) {
				length = snprintf(result, sizeof(result), "%s:%d\n",
						error ? "error" : "revoked", error);
				(void)write(fd, result, (size_t)length);
				close(fd);
			}
			if (!error) {
				app_events_hold_event_file = event_file;
				/* Inspect only receive metadata after the privileged map is revoked. */
				for (unsigned int i = 0; i < 300; i++) {
					struct ipcbus_recv_args args={
						.release=(uintptr_t)releases,
						.ents=(uintptr_t)entries,
						.nrelease=release_count,
						.ents_cap=sizeof(entries)/sizeof(entries[0]),
						.timeout_ms=100,
						.flags=IPCBUS_CLOEXEC,
					};
					int control_fd = open(revoked_file, O_RDONLY | O_CLOEXEC);
					ssize_t control_len = control_fd >= 0 ?
						read(control_fd, control, sizeof(control) - 1) : -1;
					if (control_fd >= 0)
						close(control_fd);
					if (control_len >= 4 && !strncmp(control, "stop", 4))
						stopping = true;
					int count=ipcbus_sys_recv(bus,&args);
					release_count=0;
					if(count<0){
						if(errno!=EACCES&&errno!=EAGAIN&&errno!=EINTR){
							error=errno;
							break;
						}
						if(stopping)break;
						usleep(100000);
						continue;
					}
					for(int j=0;j<count;j++){
						if(entries[j].type==IPCBUS_MSG_EVENT){
							int event_fd=open(event_file,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0666);
							if(event_fd>=0){(void)write(event_fd,"event\n",6);close(event_fd);}
						}
						if(entries[j].handle)releases[release_count++]=entries[j].handle;
					}
					if (stopping)
						break;
				}
			}
			if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
			fd = open(done_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
			if (fd >= 0) {
				(void)write(fd, "done\n", 5);
				close(fd);
			}
			close(sub);
			close(bus);
			_exit(error ? 1 : 0);
		}
		close(maker_pipe[0]);
		fd = open(ready_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
		if (fd >= 0) {
			char ready[32];
			length = snprintf(ready, sizeof(ready), "allowed:0\n");
			(void)write(fd, ready, (size_t)length);
			close(fd);
		}
		close(maker_pipe[1]);
		_exit(0);
	}
	for (unsigned int i = 0; !error && i < 500; i++) {
		fd = open(ready_file, O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			length = read(fd, result, sizeof(result) - 1);
			close(fd);
			if (length > 0 && !strncmp(result, "allowed", 7))
				break;
		}
		usleep(10000);
	}
	if (error || maker < 0) {
		fd = open(ready_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
		if (fd >= 0) {
			length = snprintf(result, sizeof(result), "denied:%d\n",
				error ? error : EIO);
			(void)write(fd, result, (size_t)length);
			close(fd);
		}
		return 1;
	}
	for (unsigned int i = 0; i < 300; i++) {
		fd = open(revoked_file, O_RDONLY | O_CLOEXEC);
		length = fd >= 0 ? read(fd, control, sizeof(control) - 1) : -1;
		if (fd >= 0)
			close(fd);
		if (length >= 4 && !strncmp(control, "stop", 4))
			break;
		usleep(10000);
	}
	return 0;
}

static int app_events_probe(const char *expected,const char *path_file,
	const char *result_file)
{
	char path[256] = {0}, result[16];
	int fd, bus, sub, error = 0, match = 0;
	ssize_t length;

	fd = open(path_file, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		error = errno;
		goto report;
	}
	length = read(fd, path, sizeof(path) - 1);
	close(fd);
	if (length <= 0) {
		error = EIO;
		goto report;
	}
	if (path[length - 1] == '\n')
		path[length > 0 ? length - 1 : 0] = 0;
	else
		path[length] = 0;
	bus = ipcbus_create();
	if (bus >= 0) {
		sub = ipcbus_subscribe(bus, path, "Events", app_events_probe_event,
			NULL);
		if (sub < 0)
			error = errno;
		else
			ipcbus_close(sub);
		ipcbus_destroy(bus);
	} else {
		error = errno;
	}
	if (!strcmp(expected, "allow"))
		match = !error;
	else if (!strcmp(expected, "deny"))
		match = error == EACCES;
	else
		return 1;
report:
	fd = open(result_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return 1;
	length = snprintf(result, sizeof(result), "%s:%d\n",
		error ? "denied" : "allowed", error);
	if (write(fd, result, (size_t)length) != length)
		match = 0;
	close(fd);
	return match ? 0 : 1;
}

static int role_ime_request(int argc,char**argv){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=250};
	int bus,r;
	char go,call_ready='c';
	struct{
		char ready;
		uint64_t bus;
	}handshake;
	if(argc!=5||strcmp(argv[1],"--ime-request"))return -1;
	if((bus=ipcbus_create())<0)return 1;
	handshake.ready='r';
	handshake.bus=ipcbus_bus_id(bus);
	if(write(atoi(argv[3]),&handshake,sizeof(handshake))!=sizeof(handshake)||
		read(atoi(argv[4]),&go,1)!=1){
		ipcbus_destroy(bus);
		return 1;
	}
	if(write(atoi(argv[3]),&call_ready,1)!=1||read(atoi(argv[4]),&go,1)!=1){
		ipcbus_destroy(bus);
		return 1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"shown");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,argv[2],"ImeRequest",&writer,&result);
	if(r==0&&result.status<0)r=-1;
	if(r==0||result.value.at)ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	return r?1:0;
}

static const char *ipc_role_name(void)
{
	/* the role comes after the signal, capability and affinity lines, past the first KiB */
	static char name[32], text[4096];
	char *line;
	int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
	ssize_t n = fd < 0 ? -1 : read(fd, text, sizeof(text) - 1);

	if (fd >= 0)
		close(fd);
	strlcpy(name, "unknown", sizeof(name));
	if (n <= 0)
		return name;
	text[n] = 0;
	line = strstr(text, "AuxRole:");
	if (line) {
		line += 8;
		while (*line == '\t' || *line == ' ')
			line++;
		for (n = 0; line[n] && line[n] != '\n' && n < (ssize_t)sizeof(name) - 1; n++)
			name[n] = line[n];
		name[n] = 0;
	}
	return name;
}

/* The end of an ipc probe: what this process is, and what CoreReady and the session scopes say to it. */
static int ipc_final(const char *variant, const char *out)
{
	ipcbus_result reply = {0};
	ipcbus_value *args;
	int bus, call = -1, status = 0, sessions = 0, fd;
	uid_t ruid, euid, suid;
	char report[256];
	int n;

	/* What a worker that is admin keeps when it serves a user, and when it serves root. */
	if (!strcmp(variant, "drop") && aux_drop_admin_for_user(2000))
		return 1;
	if (!strcmp(variant, "keep") && aux_drop_admin_for_user(0))
		return 1;
	bus = ipcbus_create();
	if (bus >= 0) {
		call = ipcbus_call_method(bus, "/kernel/boot", "CoreReady", NULL, &reply);
		status = call < 0 ? -errno : reply.status;
		ipcbus_result_release(bus, &reply);
		/* A scope no one has: a full root admin is let in and finds none, anyone else is refused. */
		args = ipcbus_value_map();
		if (args && !ipcbus_value_set(args, "scope", ipcbus_value_int(999999))) {
			reply = (ipcbus_result){0};
			sessions = ipcbus_call_method(bus, "/system/esysmgr/sessions", "State", args, &reply);
			sessions = sessions < 0 ? -errno : reply.status;
			ipcbus_result_release(bus, &reply);
		}
		ipcbus_value_free(args);
		ipcbus_destroy(bus);
	} else {
		status = -errno;
	}
	if (getresuid(&ruid, &euid, &suid))
		ruid = euid = suid = (uid_t)-1;
	fd = open(out, O_WRONLY | O_TRUNC);
	if (fd < 0)
		return 1;
	n = snprintf(report, sizeof(report),
		"AuxRole:\t%s\nUid:\t%u\t%u\t%u\nCoreReady:\t%d\nDumpable:\t%d\nSessions:\t%d\nCall:\t%d\n",
		ipc_role_name(), ruid, euid, suid, status,
		prctl(PR_SET_DUMPABLE, 1UL, 0UL, 0UL, 0UL), sessions, call);
	n = n > 0 && write(fd, report, (size_t)n) == n ? 0 : 1;
	close(fd);
	return n;
}

/*
 * The first stage of an ipc probe: become a kind of caller through the real
 * calls (prctl, fork, setresuid, exec), then run the last stage as it.
 */
static int ipc_start(const char *variant, const char *out)
{
	char *next[] = {"role-probe", "--ipc-final", (char *)variant, (char *)out, NULL};
	extern char **environ;
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);

	if (fd < 0 || fchmod(fd, 0666))
		return 1;
	close(fd);
	/* The service variants keep the role their unit gave them: what their exec leaves is the test. */
	if (strncmp(variant, "service", 7)) {
		if (!strcmp(variant, "none")) {
			if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0))
				return 1;
		} else if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0))
			return 1;
	}
	if (!strcmp(variant, "ruid") && setresuid(2000, 0, 0))
		return 1;
	if (!strcmp(variant, "euid") && setresuid(0, 2000, 0))
		return 1;
	if (!strcmp(variant, "nocap") && prctl(PR_CAPBSET_DROP, 21, 0, 0, 0))
		return 1;
	if (!strcmp(variant, "ptrace") && prctl(PR_CAPBSET_DROP, 19, 0, 0, 0))
		return 1;
	if (!strcmp(variant, "userns") && unshare(CLONE_NEWUSER) < 0) {
		fd = open(out, O_WRONLY | O_TRUNC);
		if (fd < 0 || errno != EINVAL)
			return 1;
		return write(fd, "Userns:\tunsupported\nCall:\t0\n", 28) == 28 ? 0 : 1;
	}
	if (!strcmp(variant, "service-ids") && setresuid(1000, 0, 0))
		return 1;
	if (!strcmp(variant, "fork") || !strcmp(variant, "service-fork")) {
		int status;
		pid_t child = fork();

		if (child < 0)
			return 1;
		if (!child) {
			execve("/bin/role-probe", next, environ);
			_exit(127);
		}
		return waitpid(child, &status, 0) == child && WIFEXITED(status) ?
			WEXITSTATUS(status) : 1;
	}
	execve("/bin/role-probe", next, environ);
	return 1;
}

/*
 * getty runs login in its own process: it must not be admin while the account
 * is unchecked, and the account it then logs in sets the role of its shell.
 */
static int login_start(unsigned uid, const char *out)
{
	char *final[] = {"role-probe", "/proc/self/status", (char *)out, NULL};
	extern char **environ;
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	gid_t extra = 4242;

	if (fd < 0 || fchmod(fd, 0666))
		return 1;
	close(fd);
	if (aux_role_is_admin())
		return 1;
	/* A caller with groups of its own, as a getty may be: none may reach the account it logs in */
	if (uid && uid != (unsigned)-1 && setgroups(1, &extra) < 0)
		return 1;
	if (aux_login_session(uid, uid) < 0) {
		fd = open(out, O_WRONLY | O_TRUNC);
		return fd >= 0 && write(fd, "Login:\trefused\n", 15) == 15 ? 0 : 1;
	}
	execve("/bin/role-probe", final, environ);
	return 1;
}

/* What the image that ran at the first exec was told of it: AT_SECURE is set for a role that is pending. */
static int secure_start(const char *out)
{
	char report[48];
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600), n;

	if (fd < 0)
		return 1;
	n = snprintf(report, sizeof(report), "AT_SECURE:\t%lu\n", getauxval(23));
	n = n > 0 && write(fd, report, (size_t)n) == n ? 0 : 1;
	close(fd);
	return n;
}

/* A task's name is a field of its status, not its role: a name that reads as the role line is no role. */
static int spoof_start(const char *out)
{
	char report[64];
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666), n;

	if (fd < 0 || fchmod(fd, 0666) || prctl(PR_SET_NAME, "AuxRole:\tadmin", 0, 0, 0))
		return 1;
	n = snprintf(report, sizeof(report), "Spoof:\tadmin=%d\n", aux_role_is_admin());
	n = n > 0 && write(fd, report, (size_t)n) == n ? 0 : 1;
	close(fd);
	return n;
}

/*
 * A service opens a shell for a user as sshd does: root gets admin if it
 * holds the grant, which changing the groups ends, so the role is asked for
 * first. The groups variant changes them first and so is left without it.
 */
static int grant_start(const char *variant, const char *out)
{
	char *next[] = {"role-probe", "/proc/self/status", (char *)out, NULL};
	extern char **environ;
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	unsigned uid = !strcmp(variant, "user") ? 2000 : 0;
	int groups_first = !strcmp(variant, "groups");

	if (fd < 0 || fchmod(fd, 0666))
		return 1;
	close(fd);
	/* A session of a non-root user has ended the grant before it runs; a root path after that is no admin */
	if (!strcmp(variant, "dropped") && aux_drop_admin_grant() < 0)
		return 1;
	if ((groups_first && setgroups(0, NULL) < 0) || aux_exec_role_for_user(uid) < 0 ||
		(!groups_first && setgroups(0, NULL) < 0) ||
		(uid && (setresgid(uid, uid, uid) || setresuid(uid, uid, uid))) ||
		aux_session_dumpable(uid, 1) < 0)
		return 1;
	execve("/bin/role-probe", next, environ);
	return 1;
}

/*
 * Privilege changes before an exec, through the real calls: admin must never
 * be gained from a setuid-root file, nor outlive root, no_new_privs or NOROOT.
 */
static __attribute__((noinline)) int priv_start(const char *variant, const char *out)
{
	char *next[] = {"role-probe", "/proc/self/status", (char *)out, NULL};
	const char *path = "/bin/role-probe";
	const char *copy_dir = "/tmp/role-probe";
	const char *copy_path = "/tmp/role-probe/role-probe-suid";
	extern char **environ;
	int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666), in, copy;
	struct stat copy_stat;
	bool temporary = !strcmp(variant, "suid-user") || !strcmp(variant, "drop-suid");
	char block[1024];
	ssize_t n;

	if (fd < 0 || fchmod(fd, 0666))
		return 1;
	close(fd);
	if (temporary) {
		if (mkdir(copy_dir, 0711)) {
			if (errno != EEXIST || lstat(copy_dir, &copy_stat) ||
				!S_ISDIR(copy_stat.st_mode) || copy_stat.st_uid != 0 ||
				(copy_stat.st_mode & 0022))
				return 1;
		}
		if (chmod(copy_dir, 0711) ||
			lstat(copy_dir, &copy_stat) || !S_ISDIR(copy_stat.st_mode) ||
			copy_stat.st_uid != 0 || (copy_stat.st_mode & 0022) ||
			(copy_stat.st_mode & 0777) != 0711)
			return 1;
		if (unlink(copy_path) && errno != ENOENT)
			return 1;
		in = open("/bin/role-probe", O_RDONLY | O_CLOEXEC);
		copy = open(copy_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0755);
		if (in < 0 || copy < 0)
			return 1;
		while ((n = read(in, block, sizeof(block))) > 0)
			if (write(copy, block, (size_t)n) != n)
				return 1;
		if (n < 0 || fchmod(copy, 04755))
			return 1;
		close(in);
		close(copy);
		path = copy_path;
	}
	if (!strcmp(variant, "suid-user")) {
		if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0))
			return 1;
	} else if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0))
		return 1;
	if (!strcmp(variant, "nnp") && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		return 1;
	if (!strcmp(variant, "noroot") &&
		prctl(PR_SET_SECUREBITS, SECBIT_NOROOT, 0, 0, 0))
		return 1;
	if (temporary) {
		pid_t child = fork();
		int status;
		if (child < 0)
			return 1;
		if (!child) {
			if (setresuid(2000, 2000, 2000))
				_exit(126);
			execve(path, next, environ);
			_exit(127);
		}
		while (waitpid(child, &status, 0) < 0 && errno == EINTR)
			;
		(void)unlink(copy_path);
		(void)rmdir(copy_dir);
		return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
	}
	if (!strcmp(variant, "drop-exec") && setresuid(2000, 2000, 2000))
		return 1;
	execve(path, next, environ);
	return 1;
}

/* What a root shell has for what it runs: the admin role asked for, taking hold at the exec. */
static int admin_exec(char **argv)
{
	extern char **environ;

	if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0))
		return 126;
	execve(argv[0], argv, environ);
	return 127;
}

static int power_policy_probe(void){
	char*status=malloc(8192);
	ssize_t size;
	ipcbus_value*args;
	ipcbus_result reply={.timeout_ms=2000};
	int fd=open("/proc/self/status",O_RDONLY|O_CLOEXEC),bus,error=EIO;
	if(fd<0||!status){if(fd>=0)close(fd);free(status);return 1;}
	size=read(fd,status,8192-1);
	close(fd);
	if(size<=0){free(status);return 1;}
	status[size]=0;
	if(!strstr(status,"AuxRole:\tservice test-role-power\n")){free(status);return 1;}
	free(status);
	bus=ipcbus_create();
	args=ipcbus_value_map();
	if(bus<0||!args)goto out;
	if(ipcbus_value_set(args,"id",ipcbus_value_string("servicebattery"))<0||
	   ipcbus_value_set(args,"value",ipcbus_value_int(80))<0)goto out;
	if(ipcbus_call_method(bus,"/system/power","SetChargeLimit",args,&reply)<0)
		error=errno;
	else error=reply.status<0?-reply.status:0;
out:
	if(bus>=0)ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	if(bus>=0)ipcbus_destroy(bus);
	return error==EACCES?0:1;
}

static bool call_denied(int bus,const char*path,const char*name,const ipcbus_value*args){
	ipcbus_result reply={0};
	int rc=ipcbus_call_method(bus,path,name,args,&reply);
	int error=rc<0?errno:reply.status<0?-reply.status:0;
	ipcbus_result_release(bus,&reply);
	return error==EACCES;
}

static bool read_denied(int bus,const char*path,const char*name){
	ipcbus_result reply={0};
	int rc=ipcbus_read_property(bus,path,name,&reply);
	int error=rc<0?errno:0;
	ipcbus_result_release(bus,&reply);
	return error==EACCES;
}

static int usb_policy_probe(void){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_value*comp=ipcbus_value_string("adb");
	int bus=ipcbus_create(),errors=0;
	if(bus<0||!args||!comp)goto out;
	ipcbus_value_set(args,"id",ipcbus_value_string("0"));
	ipcbus_value_set(args,"authorized",ipcbus_value_bool(true));
	errors+=!call_denied(bus,"/system/usb","SetDefaultAuthorized",NULL);
	errors+=!call_denied(bus,"/system/usb","SetAuthorized",args);
	errors+=!call_denied(bus,"/system/usb","SetComposition",comp);
	errors+=!call_denied(bus,"/system/usb/storage","AddLun",args);
	errors+=!call_denied(bus,"/system/usb/storage","RemoveLun",args);
	errors+=!call_denied(bus,"/system/usb/storage","Eject",args);
	errors+=!call_denied(bus,"/system/usb/storage","Luns",NULL);
	errors+=!read_denied(bus,"/kernel/usb/storage","Luns");
out:
	ipcbus_value_free(args);
	ipcbus_value_free(comp);
	if(bus>=0)ipcbus_destroy(bus);
	return errors?1:0;
}

static int device_policy_probe(int bus){
	ipcbus_result reply={0};
	char id[128],path[256];
	ipcbus_value*arg=NULL;
	bool seen_id=false,seen_status=false;
	int errors=0,rc;
	rc=ipcbus_call_method(bus,"/system/device","Devices",NULL,&reply);
	if(rc<0||reply.status<0){errors++;goto out;}
	ipcbus_view rows=ipcbus_view_get(reply.value,"entries");
	if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||!ipcbus_view_count(rows)){errors++;goto out;}
	ipcbus_view row=ipcbus_view_at(rows,0);
	if(ipcbus_view_type(row)!=IPCBUS_TYPE_MAP){errors++;goto out;}
	for(size_t i=0;i<ipcbus_view_count(row);i++){
		const char*key=ipcbus_view_key_at(row,i,NULL);
		if(!key||(strcmp(key,"Id")&&strcmp(key,"Status")))errors++;
	}
	const char*name=ipcbus_view_string(ipcbus_view_get(row,"Id"),NULL);
	if(!name||strlcpy(id,name,sizeof(id))>=sizeof(id)||
	   snprintf(path,sizeof(path),"/kernel/device/%s",id)>=(int)sizeof(path)){
		errors++;goto out;
	}
	ipcbus_result_release(bus,&reply);
	reply=(ipcbus_result){0};
	if(!(arg=ipcbus_value_string(id))){errors++;goto out;}
	rc=ipcbus_call_method(bus,"/system/device","Get",arg,&reply);
	if(rc<0||reply.status<0){errors++;goto out;}
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
		const char*key=ipcbus_view_key_at(reply.value,i,NULL);
		if(key&&!strcmp(key,"Id"))seen_id=true;
		else if(key&&!strcmp(key,"Status"))seen_status=true;
		else errors++;
	}
	if(!seen_id||!seen_status)errors++;
	ipcbus_result_release(bus,&reply);
	reply=(ipcbus_result){0};
	errors+=!read_denied(bus,path,"Driver");
	errors+=!read_denied(bus,"/kernel/devices","Blocks");
out:
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(arg);
	return errors;
}

static int device_role_probe(void){
	int bus=ipcbus_create();
	int errors;
	if(bus<0)return 1;
	errors=device_policy_probe(bus);
	ipcbus_destroy(bus);
	return errors?1:0;
}

static int role_probe(int argc, char **argv)
{
	static char text[1024], report[2048], role_line[1024], ids[128], groups[1024], caps[256];
	static size_t line_length;
	int fd, out = -1, n;
	int ime;
	ids[0]=groups[0]=caps[0]=0;
	line_length=0;
	if(argc>=2&&!strcmp(argv[1],"--exit"))return 0;
	if(argc==2&&!strcmp(argv[1],"--power"))return power_policy_probe();
	if(argc==2&&!strcmp(argv[1],"--usb"))return usb_policy_probe();
	if(argc==2&&!strcmp(argv[1],"--device"))return device_role_probe();
	if((ime=role_ime_request(argc,argv))>=0)return ime;

	if (argc == 4 && !strcmp(argv[1], "--usbd"))
		return role_probe_usbd(argv[2], argv[3]);
	if (argc >= 3 && !strcmp(argv[1], "--admin-exec"))
		return admin_exec(argv + 2);

	if (argc == 5 && !strcmp(argv[1], "--app-events"))
		return app_events_probe(argv[2], argv[3], argv[4]);
	if (argc == 7 && !strcmp(argv[1], "--app-events-hold"))
		return app_events_hold_probe(argv[2], argv[3], argv[4], argv[5], argv[6]);

	if (argc == 4 && !strcmp(argv[1], "--ipc"))
		return ipc_start(argv[2], argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--ipc-final"))
		return ipc_final(argv[2], argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--login-getty"))
		return login_start((unsigned)strtoul(argv[2], NULL, 10), argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--priv"))
		return priv_start(argv[2], argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--grant"))
		return grant_start(argv[2], argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--name-spoof"))
		return spoof_start(argv[3]);
	if (argc == 4 && !strcmp(argv[1], "--secure"))
		return secure_start(argv[3]);

	if (argc == 4 && !strcmp(argv[1], "--drop-root")) {
		out = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (out < 0)
			return 1;
		if (setresuid(1000, 1000, 1000)) {
			close(out);
			return 1;
		}
		argc--;
		argv++;
	} else if (argc == 4) {
		char *exec_argv[] = {"role-probe", argv[2], argv[3], NULL, NULL};
		extern char **environ;
		const char *service_next=NULL;
		unsigned long service_grants=0;
		if(!strcmp(argv[1],"--service-accessibility")){
			service_next="--accessibility";
			service_grants=PR_AUX_GRANT_ACCESSIBILITY;
		}else if(!strcmp(argv[1],"--service-no-accessibility"))
			service_next="--accessibility-denied";
		else if(!strcmp(argv[1],"--service-admin")){
			service_next="--admin-denied";
			service_grants=PR_AUX_GRANT_ADMIN;
		}else if(!strcmp(argv[1],"--service-accessibility-uid-drop")){
			service_next="--accessibility-uid-drop";
			service_grants=PR_AUX_GRANT_ACCESSIBILITY;
		}
		if(service_next){
			char *service_argv[]={"role-probe",(char*)service_next,
				argv[2],argv[3],NULL};
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"test-role-accessibility",
				service_grants,0)<0)return 20;
			execve("/bin/role-probe",service_argv,environ);
			return 21;
		}
		if(!strcmp(argv[1],"--accessibility-denied")){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0)
				return errno==EPERM?0:1;
			return 1;
		}
		if(!strcmp(argv[1],"--admin-denied")){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0)<0)
				return errno==EPERM?0:1;
			return 1;
		}
		if(!strcmp(argv[1],"--accessibility-uid-drop")){
			if(setresuid(1000,1000,1000)<0)return 1;
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0)
				return errno==EPERM?0:1;
			return 1;
		}
		if(!strcmp(argv[1],"--egid-drop")){
			char*probe_argv[]={argv[0],argv[2],argv[3],NULL};
			if(setegid(1)<0)return 1;
			return role_probe(3,probe_argv);
		}
		if(!strcmp(argv[1],"--pending-service-egid")){
			char*probe_argv[]={argv[0],argv[2],argv[3],NULL};
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
				"test-role-pending-service-egid",0,0)<0||setegid(1)<0)return 1;
			return role_probe(3,probe_argv);
		}
		if(!strcmp(argv[1],"--pending-accessibility-egid")){
			char*probe_argv[]={argv[0],argv[2],argv[3],NULL};
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0||
				setegid(1)<0)return 1;
			return role_probe(3,probe_argv);
		}
		if(!strcmp(argv[1],"--accessibility-egid")){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0)return 1;
			exec_argv[1]="--egid-drop";
			exec_argv[2]=argv[2];
			exec_argv[3]=argv[3];
		}

		if (!strcmp(argv[1], "--accessibility") ||
			!strcmp(argv[1], "--accessibility-other")) {
			if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ACCESSIBILITY, 0, 0, 0))
				return 1;
		}
		if (!strcmp(argv[1], "--accessibility-other")) {
			char *other[] = {"role-probe-other", "/proc/self/status", argv[3], NULL};
			int status;
			pid_t child = fork();
			if (child < 0)
				return 1;
			if (!child) {
				execve("/bin/role-probe-other", other, environ);
				_exit(127);
			}
			if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
				return 1;
			return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
		}
		if (!strcmp(argv[1], "--exec-other")) {
			char *other[] = {"ktests", "--role-probe", "direct", NULL};
			execve("/bin/ktests", other, environ);
			return 1;
		} else if (!strcmp(argv[1], "--fork-exec")) {
			int status;
			pid_t child = fork();
			if (child < 0)
				return 1;
			if (child > 0)
				return waitpid(child, &status, 0) == child &&
					WIFEXITED(status) ? WEXITSTATUS(status) : 1;
		} else if (!strcmp(argv[1], "--admin") || !strcmp(argv[1], "--admin-drop") ||
			!strcmp(argv[1],"--pending-admin-drop")) {
			if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0))
				return 1;
			if(!strcmp(argv[1],"--pending-admin-drop")){
				int report=open(argv[3],O_WRONLY|O_CREAT|O_TRUNC,0666);
				if(report<0)return 1;
				int status=fchmod(report,0666);
				close(report);
				if(status||setresuid(1000,1000,1000))return 1;
			}
			if (!strcmp(argv[1], "--admin-drop")) {
				exec_argv[1] = "--drop-root";
				exec_argv[2] = argv[2];
				exec_argv[3] = argv[3];
			}
		} else if (!strcmp(argv[1], "--userns")) {
			if (unshare(CLONE_NEWUSER)>=0||errno!=EINVAL)
				return 1;
			return role_probe(3, exec_argv);
		} else if (strcmp(argv[1], "--exec") &&
			strcmp(argv[1], "--accessibility-egid") &&
			strcmp(argv[1], "--accessibility")) {
			return 1;
		}
		execve("/bin/role-probe", exec_argv, environ);
		return 1;
	}
	if (argc != 3)
		return 1;
	fd = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (out >= 0)
			close(out);
		return 1;
	}
	while((n=read(fd,text,sizeof(text)))>0)for(int index=0;index<n;index++){
		if(text[index]=='\n'){
			role_line[line_length]=0;
			if(!strncmp(role_line,"Uid:",4)||!strncmp(role_line,"Gid:",4))
				snprintf(ids+strlen(ids),sizeof(ids)-strlen(ids),"%s\n",role_line);
			if(!strncmp(role_line,"Groups:",7))
				snprintf(groups,sizeof(groups),"%s\n",role_line);
			if(!strncmp(role_line,"CapPrm:",7)||!strncmp(role_line,"CapEff:",7)||
				!strncmp(role_line,"CapBnd:",7)||!strncmp(role_line,"NoNewPrivs:",11))
				snprintf(caps+strlen(caps),sizeof(caps)-strlen(caps),"%s\n",role_line);
			if(!strncmp(role_line,"AuxRole:",8)){
				close(fd);
			if (out < 0)
				out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0600);
			if (out < 0)
				return 1;
			n = snprintf(report, sizeof(report),
				"%s\n%s%s%sAT_SECURE:\t%lu\n",role_line,ids,groups,caps,getauxval(23));
			n = n > 0 && (size_t)n < sizeof(report) && write(out, report, (size_t)n) == n ? 0 : 1;
			close(out);
			return n;
		}
			line_length=0;
		}else if(line_length<sizeof(role_line)-1)
			role_line[line_length++]=text[index];
		else line_length=0;
	}
	close(fd);
	if (out >= 0)
		close(out);
	return 1;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--mac-context")) {
		char label[AUXMAC_CONTEXT_MAX];
		if (auxmac_get_context(label, sizeof(label)))
			return 1;
		size_t length = strlen(label) + 1;
		return write(STDOUT_FILENO, label, length) == (ssize_t)length ? 0 : 1;
	}
	return role_probe(argc, argv);
}
