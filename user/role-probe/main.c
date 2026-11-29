#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sched.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>

static int role_probe(int argc, char **argv)
{
	char text[512], report[640], *line, *next;
	int fd, out = -1, n;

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
