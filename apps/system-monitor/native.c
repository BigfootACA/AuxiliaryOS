/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.system-monitor. */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syscall.h>
#include <unistd.h>

struct sysmon_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

static ssize_t read_proc_file(const char *path, char *buf, size_t cap)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, cap - 1U);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return n;
}

static bool parse_meminfo(uint64_t *total_kib, uint64_t *avail_kib)
{
	char buf[2048];
	char *line, *save = NULL;
	uint64_t total = 0, avail = 0, memfree = 0;

	if (read_proc_file("/proc/meminfo", buf, sizeof(buf)) <= 0)
		return false;
	for (line = strtok_r(buf, "\n", &save); line;
	     line = strtok_r(NULL, "\n", &save)) {
		unsigned long long v = 0;

		if (sscanf(line, "MemTotal: %llu kB", &v) == 1)
			total = v;
		else if (sscanf(line, "MemAvailable: %llu kB", &v) == 1)
			avail = v;
		else if (sscanf(line, "MemFree: %llu kB", &v) == 1)
			memfree = v;
	}
	*total_kib = total;
	*avail_kib = avail ? avail : memfree;
	return true;
}

static uint64_t read_uptime_s(void)
{
	char buf[128];
	unsigned long long sec = 0;

	if (read_proc_file("/proc/uptime", buf, sizeof(buf)) <= 0)
		return 0;
	(void)sscanf(buf, "%llu", &sec);
	return sec;
}

static int sysmon_snapshot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *map, *procs;
	uint64_t total_kib = 0, avail_kib = 0;
	int dirfd;
	char *dbuf;
	ssize_t len;

	(void)s;
	(void)args;
	(void)count;
	(void)parse_meminfo(&total_kib, &avail_kib);
	dbuf = malloc(4096);
	map = ipcbus_value_map();
	procs = ipcbus_value_array();
	if (!dbuf || !map || !procs) {
		free(dbuf);
		ipcbus_value_free(map);
		ipcbus_value_free(procs);
		errno = ENOMEM;
		return -1;
	}
	dirfd = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd >= 0) {
		while ((len = getdents64(dirfd, dbuf, 4096)) > 0) {
			for (size_t at = 0; at < (size_t)len;) {
				struct sysmon_dirent64 *de =
					(struct sysmon_dirent64 *)(dbuf + at);
				char path[64], statbuf[512], comm[64];
				char *lp, *rp, state = '?';
				long rss_pages = 0;
				int pid;

				if (!de->d_reclen || at + de->d_reclen > (size_t)len)
					break;
				at += de->d_reclen;
				if (!isdigit((unsigned char)de->d_name[0]))
					continue;
				pid = atoi(de->d_name);
				if (pid <= 0)
					continue;
				snprintf(path, sizeof(path), "/proc/%d/stat", pid);
				if (read_proc_file(path, statbuf, sizeof(statbuf)) <= 0)
					continue;
				lp = strchr(statbuf, '(');
				rp = strrchr(statbuf, ')');
				if (!lp || !rp || rp <= lp)
					continue;
				{
					size_t clen = (size_t)(rp - lp - 1);

					if (clen >= sizeof(comm))
						clen = sizeof(comm) - 1;
					memcpy(comm, lp + 1, clen);
					comm[clen] = '\0';
				}
				if (rp[1] == ' ' && rp[2])
					state = rp[2];
				{
					const char *p = rp + 2;
					int field = 3;

					while (*p && field < 24) {
						while (*p == ' ')
							p++;
						if (field == 24)
							break;
						while (*p && *p != ' ')
							p++;
						field++;
					}
					if (*p)
						rss_pages = strtol(p, NULL, 10);
				}
				{
					ipcbus_value *item = ipcbus_value_map();
					char st_str[2] = {state, '\0'};

					if (!item)
						continue;
					(void)ipcbus_value_set(item, "pid",
							       ipcbus_value_int(pid));
					(void)ipcbus_value_set(item, "name",
							       ipcbus_value_string(comm));
					(void)ipcbus_value_set(item, "state",
							       ipcbus_value_string(st_str));
					(void)ipcbus_value_set(
						item, "rss_kib",
						ipcbus_value_int(
							rss_pages > 0 ?
							rss_pages * 4 : 0));
					if (ipcbus_value_append(procs, item) < 0)
						ipcbus_value_free(item);
				}
			}
		}
		close(dirfd);
	}
	free(dbuf);
	(void)ipcbus_value_set(map, "mem_total_kib",
			       ipcbus_value_int((int64_t)total_kib));
	(void)ipcbus_value_set(map, "mem_avail_kib",
			       ipcbus_value_int((int64_t)avail_kib));
	(void)ipcbus_value_set(map, "uptime_s",
			       ipcbus_value_int((int64_t)read_uptime_s()));
	if (ipcbus_value_set(map, "procs", procs) < 0) {
		ipcbus_value_free(procs);
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static int sysmon_signal(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int64_t pid = 0, sig = SIGTERM;

	(void)s;
	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &pid) ||
	    !ipcbus_value_as_int(args[1].value, &sig) || pid <= 1) {
		errno = EINVAL;
		return -1;
	}
	return kill((pid_t)pid, (int)sig);
}

static const script_api sysmon_apis[] = {
	{"sysmon.snapshot", "", 'v', sysmon_snapshot},
	{"sysmon.signal", "ii", '-', sysmon_signal},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	(void)fini_out;
	(void)opaque_out;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	return host->register_apis(host->ctx, sysmon_apis,
				   sizeof(sysmon_apis) / sizeof(*sysmon_apis),
				   NULL);
}
