/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.uefi-dxe-load. */

#include <errno.h>
#include <fcntl.h>
#include <aux/efi.h>
#include <gui/apphost-native.h>
#include <gui/file-chooser.h>
#include <ipcbus.h>
#include <limits.h>
#include <poll.h>
#include <script/script.h>
#include <uefi-dxe-load.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syscall.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct dxe_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

static const struct aux_app_native_host *dxe_host;
static pid_t dxe_shell_child = -1;
static bool dxe_load_busy;
static bool dxe_unload_busy;

struct dxe_choose_state {
	int bus;
	uint64_t watch;
	gui_file_chooser_call *call;
	bool done;
	int error;
	int fd;
	char path[GUI_FILE_CHOOSER_PATH_MAX];
};

static struct dxe_choose_state dxe_choose = { .bus = -1, .fd = -1 };

/* The descriptor a confirmation was asked about; only it can be loaded. */
static int dxe_pinned = -1;
static int64_t dxe_pin_token;

struct dxe_job {
	uefi_dxe_config config;
};

static void dxe_set_output(const char *text, char **output, size_t *length)
{
	*output = strdup(text);
	*length = *output ? strlen(text) : 0;
}

static int dxe_load_worker(void *opaque, char **output, size_t *length)
{
	struct dxe_job *job = opaque;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX] = { 0 };
	char text[UEFI_DXE_RESULT_MAX];
	int bus, rc, saved;

	bus = ipcbus_create();
	if (bus < 0) {
		saved = errno ? errno : EIO;
		snprintf(error, sizeof(error), "The EFI service is unavailable: %s",
			strerror(saved));
		dxe_set_output(error, output, length);
		close(job->config.image_fd);
		free(job);
		return saved;
	}
	rc = uefi_dxe_load(bus, &job->config, &result, error, sizeof(error));
	saved = errno;
	close(job->config.image_fd);
	ipcbus_destroy(bus);
	free(job);
	if (rc < 0) {
		dxe_set_output(error, output, length);
		return saved ? saved : EIO;
	}
	uefi_dxe_format_result(&result, text, sizeof(text));
	dxe_set_output(text, output, length);
	return 0;
}

static int dxe_unload_worker(void *opaque, char **output, size_t *length)
{
	struct dxe_job *job = opaque;
	char error[UEFI_DXE_ERROR_MAX] = { 0 };
	int bus, rc = -1, saved;

	bus = ipcbus_create();
	if (bus < 0) {
		saved = errno ? errno : EIO;
		snprintf(error, sizeof(error), "The EFI service is unavailable: %s",
			strerror(saved));
	} else {
		rc = uefi_dxe_unload(bus, job->config.runtime, job->config.generation,
			error, sizeof(error));
		saved = errno ? errno : EIO;
		ipcbus_destroy(bus);
	}
	free(job);
	if (rc < 0) {
		dxe_set_output(error, output, length);
		return saved;
	}
	return 0;
}

static void dxe_drop_pin(void)
{
	if (dxe_pinned >= 0)
		close(dxe_pinned);
	dxe_pinned = -1;
}

static void dxe_stop(void *opaque)
{
	(void)opaque;
	if (dxe_choose.call)
		(void)gui_file_chooser_cancel(dxe_choose.call);
}

static void dxe_fini(void *opaque)
{
	(void)opaque;
	dxe_drop_pin();
	if (dxe_choose.fd >= 0)
		close(dxe_choose.fd);
	if (dxe_choose.bus >= 0) {
		/* A watch only exists once a host was taken. */
		if (dxe_host->unwatch_fd)
			(void)dxe_host->unwatch_fd(dxe_host->ctx, dxe_choose.watch);
		ipcbus_destroy(dxe_choose.bus);
	}
	dxe_host = NULL;
	dxe_shell_child = -1;
	dxe_load_busy = false;
	dxe_unload_busy = false;
	dxe_choose = (struct dxe_choose_state){ .bus = -1, .fd = -1 };
}

/* The chooser names only the file; the descriptor tells where it is. */
static int dxe_fd_path(int fd, char *path, size_t size)
{
	char link[64];
	ssize_t length;

	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	length = readlink(link, path, size - 1);
	if (length < 0)
		return -1;
	path[length] = 0;
	return 0;
}

static void dxe_choose_done(void *opaque, int error,
	const gui_file_chooser_result *result)
{
	char path[GUI_FILE_CHOOSER_PATH_MAX];
	int fd = -1;

	(void)opaque;
	dxe_choose.call = NULL;
	dxe_choose.done = true;
	if (!error && (!result || result->count != 1 || result->files[0].fd < 0))
		error = EPROTO;
	if (!error && (fd = fcntl(result->files[0].fd, F_DUPFD_CLOEXEC, 3)) < 0)
		error = errno;
	if (!error && dxe_fd_path(fd, path, sizeof(path)) < 0)
		error = errno;
	dxe_choose.error = error;
	/* The callback owns what a result holds; the choice is its own duplicate. */
	for (size_t index = 0; result && index < result->count; index++) {
		if (result->files[index].fd >= 0)
			close(result->files[index].fd);
		if (result->files[index].dirfd >= 0)
			close(result->files[index].dirfd);
	}
	/* a canceled or failed request keeps the earlier choice */
	if (error) {
		if (fd >= 0)
			close(fd);
		return;
	}
	if (dxe_choose.fd >= 0)
		close(dxe_choose.fd);
	dxe_choose.fd = fd;
	strlcpy(dxe_choose.path, path, sizeof(dxe_choose.path));
}

static int dxe_choose_setup(void)
{
	if (dxe_choose.bus >= 0)
		return 0;
	dxe_choose.bus = ipcbus_create();
	if (dxe_choose.bus < 0)
		return -1;
	if (dxe_host->watch_fd(dxe_host->ctx, dxe_choose.bus,
			POLLIN | POLLERR | POLLHUP, "dxe.chooser_ready", NULL,
			&dxe_choose.watch) < 0) {
		int saved = errno;

		ipcbus_destroy(dxe_choose.bus);
		dxe_choose.bus = -1;
		errno = saved;
		return -1;
	}
	return 0;
}

static int dxe_choose_file(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	static const char *const filters[] = { "[.]efi$" };
	struct gui_file_chooser_options options = {
		.mode = GUI_FILE_CHOOSER_OPEN,
		.title = ipcbus_value_as_string(args[0].value, NULL),
		.current_folder = "/efi",
		.package = "org.auxiliaryos.uefi-dxe-load",
		.filters = filters,
		.filter_count = 1,
	};

	(void)s;
	(void)count;
	(void)result;
	if (dxe_choose.call) {
		errno = EBUSY;
		return -1;
	}
	if (dxe_choose_setup() < 0)
		return -1;
	dxe_choose.done = false;
	dxe_choose.call = gui_file_chooser_request(dxe_choose.bus, &options,
		dxe_choose_done, NULL);
	return dxe_choose.call ? 0 : -1;
}

static int dxe_choose_poll(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	ipcbus_value *reply;

	(void)s;
	(void)args;
	if (count || dxe_choose.bus < 0) {
		errno = EINVAL;
		return -1;
	}
	if (ipcbus_poll(dxe_choose.bus, 0) < 0)
		return -1;
	reply = ipcbus_value_map();
	if (!reply || ipcbus_value_set(reply, "done",
			ipcbus_value_bool(dxe_choose.done)) ||
	    ipcbus_value_set(reply, "error",
			ipcbus_value_int(dxe_choose.error)) ||
	    ipcbus_value_set(reply, "message",
			ipcbus_value_string(dxe_choose.error ?
				strerror(dxe_choose.error) : "")) ||
	    ipcbus_value_set(reply, "path",
			ipcbus_value_string(dxe_choose.path))) {
		ipcbus_value_free(reply);
		errno = ENOMEM;
		return -1;
	}
	dxe_choose.done = false;
	result->value = reply;
	return 0;
}

/* Opens the file a confirmation is about to name and returns its token. */
static int dxe_pin(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	struct stat status;

	(void)s;
	(void)count;
	dxe_drop_pin();
	if (dxe_choose.fd >= 0 && !strcmp(path, dxe_choose.path))
		dxe_pinned = fcntl(dxe_choose.fd, F_DUPFD_CLOEXEC, 3);
	else
		dxe_pinned = uefi_dxe_open_path(path);
	if (dxe_pinned < 0)
		return -1;
	if (fstat(dxe_pinned, &status) < 0 || !S_ISREG(status.st_mode)) {
		dxe_drop_pin();
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_int(++dxe_pin_token);
	return result->value ? 0 : -1;
}

static int dxe_scan_dir(ipcbus_value *array, const char *path,
	unsigned int depth)
{
	int dirfd;
	char *buf;
	ssize_t length;

	if (depth > 16U) {
		errno = ELOOP;
		return -1;
	}
	dirfd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd < 0)
		return -1;
	buf = malloc(4096);
	if (!buf) {
		int saved = errno;

		close(dirfd);
		errno = saved;
		return -1;
	}
	while ((length = getdents64(dirfd, buf, 4096)) > 0) {
		for (size_t at = 0; at < (size_t)length;) {
			struct dxe_dirent64 *entry = (struct dxe_dirent64 *)(buf + at);
			char full[AUX_EFI_PATH_MAX];
			size_t name_length;

			if (!entry->d_reclen || at + entry->d_reclen > (size_t)length)
				goto failed;
			at += entry->d_reclen;
			if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
				continue;
			if (snprintf(full, sizeof(full), "%s/%s", path, entry->d_name) >=
			    (int)sizeof(full))
				continue;
			if (entry->d_type == 4U) {
				if (dxe_scan_dir(array, full, depth + 1U) < 0 && errno != ENOENT)
					goto failed;
				continue;
			}
			name_length = strlen(entry->d_name);
			if (name_length < 4U ||
			    strcasecmp(entry->d_name + name_length - 4U, ".efi"))
				continue;
			if (ipcbus_value_append(array, ipcbus_value_string(full))) {
				errno = ENOMEM;
				goto failed;
			}
		}
	}
	if (length < 0)
		goto failed;
	free(buf);
	close(dirfd);
	return 0;
failed:
	{
		int saved = errno;

		free(buf);
		close(dirfd);
		errno = saved;
	}
	return -1;
}

static int dxe_scan(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *arr;

	(void)s;
	(void)args;
	(void)count;
	arr = ipcbus_value_array();
	if (!arr) {
		errno = ENOMEM;
		return -1;
	}
	if (dxe_scan_dir(arr, "/efi", 0) < 0) {
		int saved = errno;

		ipcbus_value_free(arr);
		errno = saved;
		return -1;
	}
	result->value = arr;
	return 0;
}

static int dxe_add_options(uefi_dxe_config *config, const char *options,
	char *error, size_t size)
{
	while (options && *options) {
		const char *end = strchr(options, '\n');
		size_t length = end ? (size_t)(end - options) : strlen(options);
		char word[UEFI_DXE_ARGUMENT_BYTES];

		if (!length || length >= sizeof(word)) {
			errno = E2BIG;
			return -1;
		}
		memcpy(word, options, length);
		word[length] = 0;
		if (uefi_dxe_add_argument(config, word, error, size) < 0)
			return -1;
		options = end ? end + 1 : NULL;
	}
	return 0;
}

static int dxe_load(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const ipcbus_value *config;
	int64_t runtime = 0, generation = 0, token = 0;
	struct dxe_job *job;
	char error[UEFI_DXE_ERROR_MAX];
	uint64_t id;
	int fd, saved;

	(void)s;
	(void)result;
	if (count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	config = args[0].value;
	if (!ipcbus_value_as_int(ipcbus_value_get(config, "runtime"), &runtime) ||
	    !ipcbus_value_as_int(ipcbus_value_get(config, "generation"), &generation) ||
	    !ipcbus_value_as_int(ipcbus_value_get(config, "token"), &token) ||
	    runtime <= 0 || generation < 0) {
		errno = EINVAL;
		return -1;
	}
	if (dxe_load_busy) {
		errno = EBUSY;
		return -1;
	}
	if (dxe_pinned < 0 || token != dxe_pin_token) {
		errno = ESTALE;
		return -1;
	}
	if (!(job = malloc(sizeof(*job))))
		return -1;
	uefi_dxe_config_init(&job->config);
	if (uefi_dxe_set_runtime(&job->config, (uint64_t)runtime,
			(uint64_t)generation, error, sizeof(error)) < 0 ||
	    dxe_add_options(&job->config,
			ipcbus_value_as_string(ipcbus_value_get(config, "options"), NULL),
			error, sizeof(error)) < 0) {
		saved = errno;
		free(job);
		errno = saved;
		return -1;
	}
	fd = fcntl(dxe_pinned, F_DUPFD_CLOEXEC, 3);
	if (fd < 0 || uefi_dxe_set_fd(&job->config, fd, error, sizeof(error)) < 0 ||
	    dxe_host->submit_work(dxe_host->ctx, dxe_load_worker, job,
			"dxe_load_done", &id) < 0) {
		saved = errno;
		if (fd >= 0)
			close(fd);
		free(job);
		errno = saved;
		return -1;
	}
	dxe_load_busy = true;
	dxe_drop_pin();
	return 0;
}

static int dxe_runtimes(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	aux_efi_domain_info infos[UEFI_DXE_RUNTIMES_MAX];
	size_t used = 0;
	char error[UEFI_DXE_ERROR_MAX];
	ipcbus_value *array;
	int bus;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	if (uefi_dxe_scan(bus, infos, UEFI_DXE_RUNTIMES_MAX, &used,
			error, sizeof(error)) < 0) {
		int saved = errno;
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	ipcbus_destroy(bus);
	array = ipcbus_value_array();
	if (!array) {
		errno = ENOMEM;
		return -1;
	}
	for (size_t index = 0; index < used; index++) {
		ipcbus_value *item = ipcbus_value_map();
		const aux_efi_domain_info *info = &infos[index];
		if (!item || ipcbus_value_set(item, "id", ipcbus_value_int((int64_t)info->id)) ||
		    ipcbus_value_set(item, "generation", ipcbus_value_int((int64_t)info->generation)) ||
		    ipcbus_value_set(item, "execution", ipcbus_value_int(info->execution)) ||
		    ipcbus_value_set(item, "state", ipcbus_value_int(info->state)) ||
		    ipcbus_value_set(item, "pages", ipcbus_value_int((int64_t)info->pages)) ||
		    ipcbus_value_set(item, "free_pages", ipcbus_value_int((int64_t)info->free_pages))) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			errno = ENOMEM;
			return -1;
		}
		/* The array takes the item over, also when it cannot. */
		if (ipcbus_value_append(array, item)) {
			ipcbus_value_free(array);
			errno = ENOMEM;
			return -1;
		}
	}
	result->value = array;
	return 0;
}

static int dxe_unload(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	int64_t runtime, generation;
	struct dxe_job *job;
	uint64_t id;

	(void)s;
	(void)result;
	if (count != 2 || !ipcbus_value_as_int(args[0].value, &runtime) ||
	    !ipcbus_value_as_int(args[1].value, &generation) || runtime <= 0 || generation < 0) {
		errno = EINVAL;
		return -1;
	}
	if (dxe_unload_busy) {
		errno = EBUSY;
		return -1;
	}
	if (!(job = malloc(sizeof(*job))))
		return -1;
	uefi_dxe_config_init(&job->config);
	job->config.runtime = (uint64_t)runtime;
	job->config.generation = (uint64_t)generation;
	if (dxe_host->submit_work(dxe_host->ctx, dxe_unload_worker, job,
			"dxe_unload_done", &id) < 0) {
		int saved = errno;

		free(job);
		errno = saved;
		return -1;
	}
	dxe_unload_busy = true;
	return 0;
}

/* The typed image when it can be read, else the usual places, as in ui.c. */
static int dxe_shell(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	static const char *const candidates[] = {
		"/efi/Shell.efi", "/efi/BOOT/Shell.efi",
		"/kifs/efi/Shell.efi", "/boot/efi/Shell.efi",
	};
	const char *typed = ipcbus_value_as_string(args[0].value, NULL);
	const char *image = NULL;
	pid_t child;

	(void)s;
	(void)count;
	if (dxe_shell_child > 0 && waitpid(dxe_shell_child, NULL, WNOHANG) == 0) {
		result->value = ipcbus_value_string("");
		return result->value ? 0 : -1;
	}
	dxe_shell_child = -1;
	if (typed[0] && access(typed, R_OK) == 0)
		image = typed;
	for (size_t i = 0; !image && i < sizeof(candidates) / sizeof(*candidates); i++)
		if (access(candidates[i], R_OK) == 0)
			image = candidates[i];
	if (!image) {
		errno = ENOENT;
		return -1;
	}
	child = fork();
	if (child < 0)
		return -1;
	if (!child) {
		char *argv[] = { "/kifs/bin/uefi-dxe-load", "--shell", (char *)image, NULL };

		execv(argv[0], argv);
		_exit(127);
	}
	dxe_shell_child = child;
	result->value = ipcbus_value_string(image);
	return result->value ? 0 : -1;
}

static int dxe_finish(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	(void)s;
	(void)count;
	(void)result;
	if (!strcmp(ipcbus_value_as_string(args[0].value, NULL), "unload"))
		dxe_unload_busy = false;
	else
		dxe_load_busy = false;
	return 0;
}

static const script_api dxe_apis[] = {
	{"dxe.files", "", 'v', dxe_scan},
	{"dxe.choose", "s", '-', dxe_choose_file},
	{"dxe.choose_poll", "", 'v', dxe_choose_poll},
	{"dxe.pin", "s", 'v', dxe_pin},
	{"dxe.runtimes", "", 'v', dxe_runtimes},
	{"dxe.load", "v", '-', dxe_load},
	{"dxe.unload", "ii", '-', dxe_unload},
	{"dxe.shell", "s", 'v', dxe_shell},
	{"dxe.finish", "s", '-', dxe_finish},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	if (fini_out)
		*fini_out = dxe_fini;
	if (opaque_out)
		*opaque_out = NULL;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		    !host->register_apis || !host->submit_work || !host->set_stop ||
		    !host->watch_fd) {
		errno = EINVAL;
		return -1;
	}
	dxe_host = host;
	dxe_shell_child = -1;
	if (host->set_stop(host->ctx, dxe_stop, NULL) < 0)
		return -1;
	return host->register_apis(host->ctx, dxe_apis,
				   sizeof(dxe_apis) / sizeof(*dxe_apis), NULL);
}
