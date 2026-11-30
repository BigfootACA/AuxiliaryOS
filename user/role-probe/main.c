#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sched.h>
#include<sys/auxv.h>
#include<sys/ipcbus.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<ipcbus.h>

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
	char path[256] = {0}, result[16];
	int fd, bus, sub, error = 0;
	ssize_t length;

	fd = open(path_file, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 1;
	length = read(fd, path, sizeof(path) - 1);
	close(fd);
	if (length <= 0)
		return 1;
	path[length] = 0;
	bus = ipcbus_create();
	if (bus < 0)
		return 1;
	app_events_hold_event_file = event_file;
	sub = ipcbus_subscribe(bus, path, "Events", app_events_hold_event, NULL);
	if (sub < 0)
		error = errno;
	if (!error) {
		pid_t child = fork();

		if (child == 0) {
			int prefix = -1, prefix_error = 0, result_fd;
			const char *prefix_path = "/system/apps/instances";
			struct ipcbus_reg_args prefix_args = {
				.flags = IPCBUS_REG_PREFIX,
				.path = (uintptr_t)prefix_path,
			};

			app_events_hold_event_file = "/run/pkgd-app-events-fork-event";
			if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0) < 0 ||
			    (prefix = ipcbus_sys_subscribe(bus, &prefix_args)) < 0)
				prefix_error = errno;
			result_fd = open("/run/pkgd-app-events-fork", O_WRONLY |
					 O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
			if (result_fd >= 0) {
				length = snprintf(result, sizeof(result), "%s:%d\n",
						  prefix < 0 ? "denied" : "allowed",
						  prefix < 0 ? prefix_error : 0);
				(void)write(result_fd, result, (size_t)length);
				close(result_fd);
			}
			if (prefix >= 0)
				ipcbus_close(prefix);
			ipcbus_destroy(bus);
			_exit(prefix < 0 && prefix_error == EACCES ? 0 : 1);
		}
		if (child < 0)
			error = errno;
		else {
			int status;

			if (waitpid(child, &status, 0) != child ||
				!WIFEXITED(status) || WEXITSTATUS(status))
				error = EACCES;
		}
	}
	fd = open(ready_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd >= 0) {
		length = snprintf(result, sizeof(result), "%s:%d\n",
			error ? "denied" : "allowed", error);
		(void)write(fd, result, (size_t)length);
		close(fd);
	}
	if (error) {
		ipcbus_destroy(bus);
		return 1;
	}
	fd = open(revoked_file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd >= 0) {
		(void)write(fd, "attempt\n", 8);
		close(fd);
	}
	if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0) < 0)
		error = errno;
	fd = open(revoked_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd >= 0) {
		length = snprintf(result, sizeof(result), "%s:%d\n",
			error ? "error" : "revoked", error);
		(void)write(fd, result, (size_t)length);
		close(fd);
	}
	fd = open(event_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd >= 0)
		close(fd);
	for (unsigned int i = 0; i < 300; i++)
		(void)ipcbus_poll(bus, 100);
	fd = open(done_file, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd >= 0) {
		(void)write(fd, "done\n", 5);
		close(fd);
	}
	ipcbus_close(sub);
	ipcbus_destroy(bus);
	return error ? 1 : 0;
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

static int role_probe(int argc, char **argv)
{
	char text[512], report[640], *line, *next;
	int fd, out = -1, n;

	if (argc == 5 && !strcmp(argv[1], "--app-events"))
		return app_events_probe(argv[2], argv[3], argv[4]);
	if (argc == 7 && !strcmp(argv[1], "--app-events-hold"))
		return app_events_hold_probe(argv[2], argv[3], argv[4], argv[5], argv[6]);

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
	n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n <= 0) {
		if (out >= 0)
			close(out);
		return 1;
	}
	text[n] = 0;
	for (line = text; line; line = next ? next + 1 : NULL) {
		next = strchr(line, '\n');
		if (next)
			*next = 0;
		if (!strncmp(line, "AuxRole:", 8)) {
			if (out < 0)
				out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0600);
			if (out < 0)
				return 1;
			n = snprintf(report, sizeof(report), "%s\nAT_SECURE:\t%lu\n", line, getauxval(23));
			n = n > 0 && (size_t)n < sizeof(report) && write(out, report, (size_t)n) == n ? 0 : 1;
			close(out);
			return n;
		}
	}
	if (out >= 0)
		close(out);
	return 1;
}

int main(int argc, char **argv)
{
	return role_probe(argc, argv);
}
