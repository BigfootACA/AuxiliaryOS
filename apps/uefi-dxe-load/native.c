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
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <syscall.h>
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
static volatile sig_atomic_t dxe_shell_child = -1;
static bool dxe_load_busy;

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

struct dxe_load_work {
	uefi_dxe_config config;
};

struct dxe_shell_work {
	pid_t child;
};

static int dxe_load_worker(void *opaque, char **output, size_t *length)
{
	struct dxe_load_work *work = opaque;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX] = { 0 };
	char text[UEFI_DXE_RESULT_MAX];
	int bus, rc, saved;

	if (!work)
		return EINVAL;
	bus = ipcbus_create();
	if (bus < 0) {
		saved = errno;
		free(work);
		return saved;
	}
	rc = uefi_dxe_load(bus, &work->config, &result, error, sizeof(error));
	saved = errno;
	if (work->config.has_image_fd)
		close(work->config.image_fd);
	ipcbus_destroy(bus);
	if (rc < 0) {
		if (error[0]) {
			*length = strlen(error);
			*output = strdup(error);
		}
		free(work);
		return saved ? saved : EIO;
	}
	uefi_dxe_format_result(&result, text, sizeof(text));
	*length = strlen(text);
	*output = malloc(*length);
	if (!*output) {
		free(work);
		return ENOMEM;
	}
	memcpy(*output, text, *length);
	free(work);
	return 0;
}

static int dxe_shell_worker(void *opaque, char **output, size_t *length)
{
	struct dxe_shell_work *work = opaque;
	int status;

	if (!work)
		return EINVAL;
	if (waitpid(work->child, &status, 0) < 0) {
		int saved = errno;
		dxe_shell_child = -1;
		free(work);
		return saved;
	}
	dxe_shell_child = -1;
	free(work);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	*length = 0;
	*output = NULL;
	return EIO;
}

static void dxe_stop(void *opaque)
{
	(void)opaque;
	dxe_load_busy = false;
	if (dxe_choose.call)
		(void)gui_file_chooser_cancel(dxe_choose.call);
}

static void dxe_fini(void *opaque)
{
	(void)opaque;
	dxe_host = NULL;
	dxe_shell_child = -1;
	dxe_load_busy = false;
	if (dxe_choose.fd >= 0)
		close(dxe_choose.fd);
	if (dxe_choose.bus >= 0)
		ipcbus_destroy(dxe_choose.bus);
	dxe_choose = (struct dxe_choose_state){ .bus = -1, .fd = -1 };
}

static void dxe_choose_done(void *opaque, int error,
	const gui_file_chooser_result *result)
{
	(void)opaque;
	dxe_choose.call = NULL;
	dxe_choose.done = true;
	dxe_choose.error = error;
	if (dxe_choose.fd >= 0) {
		close(dxe_choose.fd);
		dxe_choose.fd = -1;
	}
	if (!error && result && result->count == 1 && result->files[0].fd >= 0) {
		dxe_choose.fd = fcntl(result->files[0].fd, F_DUPFD_CLOEXEC, 3);
		if (dxe_choose.fd < 0)
			dxe_choose.error = errno;
		strlcpy(dxe_choose.path, result->files[0].path,
			sizeof(dxe_choose.path));
	} else if (!error) {
		dxe_choose.error = EPROTO;
	}
}

static int dxe_choose_file(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	static const char *const filters[] = { "[.]efi$" };
	struct gui_file_chooser_options options = {
		.mode = GUI_FILE_CHOOSER_OPEN,
		.title = "Choose an EFI image",
		.current_folder = "/efi",
		.package = "org.auxiliaryos.uefi-dxe-load",
		.filters = filters,
		.filter_count = 1,
	};

	(void)s;
	(void)args;
	(void)result;
	if (count || dxe_choose.call) {
		errno = dxe_choose.call ? EBUSY : EINVAL;
		return -1;
	}
	dxe_choose.bus = ipcbus_create();
	if (dxe_choose.bus < 0)
		return -1;
	dxe_choose.done = false;
	dxe_choose.error = 0;
	dxe_choose.path[0] = 0;
	dxe_choose.call = gui_file_chooser_request(dxe_choose.bus, &options,
		dxe_choose_done, NULL);
	if (!dxe_choose.call || !dxe_host || !dxe_host->watch_fd ||
		dxe_host->watch_fd(dxe_host->ctx, dxe_choose.bus,
			POLLIN | POLLERR | POLLHUP, "dxe.chooser_ready", NULL,
			&dxe_choose.watch) < 0) {
		int saved = errno ? errno : EIO;
		if (dxe_choose.call)
			(void)gui_file_chooser_cancel(dxe_choose.call);
		if (dxe_choose.bus >= 0)
			ipcbus_destroy(dxe_choose.bus);
		dxe_choose = (struct dxe_choose_state){ .bus = -1, .fd = -1 };
		errno = saved;
		return -1;
	}
	return 0;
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
			ipcbus_value_bool(dxe_choose.done)) < 0 ||
	    ipcbus_value_set(reply, "error",
			ipcbus_value_int(dxe_choose.error)) < 0 ||
	    ipcbus_value_set(reply, "path",
			ipcbus_value_string(dxe_choose.path)) < 0) {
		ipcbus_value_free(reply);
		errno = ENOMEM;
		return -1;
	}
	dxe_choose.done = false;
	result->value = reply;
	return 0;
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
			if (ipcbus_value_append(array, ipcbus_value_string(full)) < 0)
				goto failed;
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

static int dxe_load(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const ipcbus_value *config;
	const char *options = NULL;
	int64_t runtime = 0, generation = 0;
	uefi_dxe_config request;
	char error[UEFI_DXE_ERROR_MAX];

	(void)s;
	if (count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	config = args[0].value;
	if (!ipcbus_value_as_int(ipcbus_value_get(config, "runtime"), &runtime) ||
	    !ipcbus_value_as_int(ipcbus_value_get(config, "generation"), &generation) ||
	    runtime <= 0 || generation < 0) {
		errno = EINVAL;
		return -1;
	}
	if (dxe_load_busy || dxe_choose.fd < 0) {
		errno = EBUSY;
		return -1;
	}
	options = ipcbus_value_as_string(ipcbus_value_get(config, "options"), NULL);
	uefi_dxe_config_init(&request);
	if (uefi_dxe_set_runtime(&request, (uint64_t)runtime,
		(uint64_t)generation, error, sizeof(error)) < 0 ||
	    uefi_dxe_set_fd(&request, dxe_choose.fd, error, sizeof(error)) < 0)
		return -1;
	dxe_choose.fd = -1;
	if (options && options[0]) {
		const char *start = options;
		while (*start) {
			const char *end = strchr(start, '\n');
			size_t length = end ? (size_t)(end - start) : strlen(start);
			char word[UEFI_DXE_ARGUMENT_BYTES];
			if (!length || length >= sizeof(word)) {
				errno = E2BIG;
				return -1;
			}
			memcpy(word, start, length);
			word[length] = 0;
			if (uefi_dxe_add_argument(&request, word, error, sizeof(error)) < 0)
				return -1;
			if (!end)
				break;
			start = end + 1;
		}
	}
	if (!dxe_host || !dxe_host->submit_work) {
		errno = ENOTSUP;
		return -1;
	}
	{
		struct dxe_load_work *work = malloc(sizeof(*work));
		uint64_t id;
		if (!work)
			return -1;
		work->config = request;
		dxe_load_busy = true;
		if (dxe_host->submit_work(dxe_host->ctx, dxe_load_worker, work,
			"dxe_load_done", &id) < 0) {
			if (work->config.has_image_fd)
				close(work->config.image_fd);
			dxe_load_busy = false;
			free(work);
			return -1;
		}
		result->value = ipcbus_value_int((int64_t)id);
		return result->value ? 0 : -1;
	}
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
		if (!item || ipcbus_value_set(item, "id", ipcbus_value_int((int64_t)info->id)) < 0 ||
		    ipcbus_value_set(item, "generation", ipcbus_value_int((int64_t)info->generation)) < 0 ||
		    ipcbus_value_set(item, "execution", ipcbus_value_int(info->execution)) < 0 ||
		    ipcbus_value_set(item, "state", ipcbus_value_int(info->state)) < 0 ||
		    ipcbus_value_set(item, "pages", ipcbus_value_int((int64_t)info->pages)) < 0 ||
		    ipcbus_value_set(item, "free_pages", ipcbus_value_int((int64_t)info->free_pages)) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			errno = ENOMEM;
			return -1;
		}
		if (ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return -1;
		}
	}
	result->value = array;
	return 0;
}

static int dxe_unload(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	int64_t id, generation;
	char error[UEFI_DXE_ERROR_MAX];
	int bus, rc;

	(void)s;
	(void)result;
	if (count != 2 || !ipcbus_value_as_int(args[0].value, &id) ||
	    !ipcbus_value_as_int(args[1].value, &generation) || id <= 0 || generation < 0) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = uefi_dxe_unload(bus, (uint64_t)id, (uint64_t)generation,
		error, sizeof(error));
	if (rc < 0) {
		int saved = errno;
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	ipcbus_destroy(bus);
	return 0;
}

static int dxe_shell(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path;
	pid_t child;

	(void)s;
	(void)result;
	if (dxe_shell_child > 0) {
		errno = EBUSY;
		return -1;
	}
	path = count == 1 ? ipcbus_value_as_string(args[0].value, NULL) : NULL;
	if (!path || !path[0] || (strncmp(path, "/efi/", 5) &&
	    strncmp(path, "/kifs/efi/", 10) && strncmp(path, "/boot/efi/", 10))) {
		errno = EACCES;
		return -1;
	}
	if (!dxe_host || !dxe_host->submit_work) {
		errno = ENOTSUP;
		return -1;
	}
	child = fork();
	if (child < 0)
		return -1;
	if (!child) {
		char *argv[] = { "/kifs/bin/uefi-dxe-load", "--shell", (char *)path, NULL };
		execv(argv[0], argv);
		_exit(127);
	}
	dxe_shell_child = child;
	{
		struct dxe_shell_work *work = malloc(sizeof(*work));
		uint64_t id;
		if (!work) {
			dxe_shell_child = -1;
			(void)waitpid(child, NULL, 0);
			return -1;
		}
		work->child = child;
		if (dxe_host->submit_work(dxe_host->ctx, dxe_shell_worker, work,
			"dxe_shell_done", &id) < 0) {
			int saved = errno;
			free(work);
			dxe_shell_child = -1;
			(void)waitpid(child, NULL, 0);
			errno = saved;
			return -1;
		}
	}
	return 0;
}

static int dxe_finish(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	(void)s;
	(void)args;
	(void)result;
	if (count) {
		errno = EINVAL;
		return -1;
	}
	dxe_load_busy = false;
	return 0;
}

static int dxe_clear_choice(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	(void)s;
	(void)args;
	(void)result;
	if (count) {
		errno = EINVAL;
		return -1;
	}
	if (dxe_choose.fd >= 0) {
		close(dxe_choose.fd);
		dxe_choose.fd = -1;
	}
	dxe_choose.path[0] = 0;
	return 0;
}

static int dxe_choice_ready(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	(void)s;
	(void)args;
	if (count) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_bool(dxe_choose.fd >= 0);
	return result->value ? 0 : -1;
}

static const script_api dxe_apis[] = {
	{"dxe.scan", "", 'v', dxe_scan},
	{"dxe.files", "", 'v', dxe_scan},
	{"dxe.choose", "", '-', dxe_choose_file},
	{"dxe.choose_poll", "", 'v', dxe_choose_poll},
	{"dxe.runtimes", "", 'v', dxe_runtimes},
	{"dxe.load", "v", 'v', dxe_load},
	{"dxe.unload", "ii", '-', dxe_unload},
	{"dxe.shell", "s", '-', dxe_shell},
	{"dxe.finish", "", '-', dxe_finish},
	{"dxe.clear_choice", "", '-', dxe_clear_choice},
	{"dxe.choice_ready", "", 'v', dxe_choice_ready},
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
		    !host->register_apis || !host->submit_work || !host->set_stop) {
		errno = EINVAL;
		return -1;
	}
	dxe_host = host;
	dxe_shell_child = -1;
	dxe_load_busy = false;
	if (host->set_stop(host->ctx, dxe_stop, NULL) < 0)
		return -1;
	return host->register_apis(host->ctx, dxe_apis,
				   sizeof(dxe_apis) / sizeof(*dxe_apis), NULL);
}
