// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool keys(ipcbus_view map, const char *const *allowed, size_t count)
{
	if (ipcbus_view_type(map) != IPCBUS_TYPE_MAP)
		return false;
	for (size_t i = 0; i < ipcbus_view_count(map); i++) {
		const char *key = ipcbus_view_key_at(map, i, NULL);
		bool found = false;

		for (size_t j = 0; j < count; j++)
			if (!strcmp(key, allowed[j]))
				found = true;
		if (!found)
			return false;
	}
	return true;
}

static const char *string(ipcbus_view map, const char *key, size_t maximum)
{
	size_t length;
	const char *s = ipcbus_view_string(ipcbus_view_get(map, key), &length);

	return s && length <= maximum && strlen(s) == length ? s : NULL;
}

static bool integer(ipcbus_view map, const char *key, uint64_t *out,
		    uint64_t fallback)
{
	ipcbus_view field = ipcbus_view_get(map, key);
	int64_t value;

	if (!field.at) {
		*out = fallback;
		return true;
	}
	if (!ipcbus_view_int(field, &value) || value < 0)
		return false;
	*out = value;
	return true;
}

int vmmgr_parse_create(struct vmmgr_server *s, const ipcbus_message *msg,
		       struct vmmgr_request *r)
{
	static const char *const config_keys[] = {
		"architecture", "cpus",	   "memory_bytes", "memory_model",
		"format",	"cmdline", "devices",
	};
	static const char *const resource_keys[] = { "memory_max_bytes",
						     "cpu_quota_us",
						     "pids_max" };
	static const char *const image_keys[] = { "kernel" };
	static const char *const device_keys[] = { "type", "backend" };
	ipcbus_view config = ipcbus_view_get(msg->value, "config");
	ipcbus_view resources = ipcbus_view_get(msg->value, "resources");
	ipcbus_view images = ipcbus_view_get(msg->value, "images");
	ipcbus_view devices = ipcbus_view_get(config, "devices");
	uint64_t generation, version, cpus, pids;
	const char *name = string(msg->value, "name", sizeof(r->name) - 1);
	const char *arch = string(config, "architecture", 16);
	const char *model = string(config, "memory_model", 16);
	const char *format = string(config, "format", 16);
	const char *cmdline = string(config, "cmdline", sizeof(r->cmdline) - 1);
	struct stat st;

	memset(r, 0, sizeof(*r));
	if (!name || !arch || !model || !format || !cmdline ||
	    !integer(msg->value, "version", &version, 0) ||
	    !integer(msg->value, "platform_generation", &generation, 0) ||
	    !keys(config, config_keys, ARRAY_SIZE(config_keys)) ||
	    !keys(resources, resource_keys, ARRAY_SIZE(resource_keys)) ||
	    !keys(images, image_keys, ARRAY_SIZE(image_keys)) ||
	    !integer(config, "cpus", &cpus, 1) || cpus > 2 ||
	    !integer(config, "memory_bytes", &r->ram, 0) ||
	    r->ram > 128 * VMMGR_MIB ||
	    !integer(resources, "pids_max", &pids, 32) || pids > 32 ||
	    !integer(resources, "memory_max_bytes", &r->memory,
		     r->ram * 2 + 64 * VMMGR_MIB) ||
	    !integer(resources, "cpu_quota_us", &r->quota_us, 100000) ||
	    ipcbus_view_type(devices) != IPCBUS_TYPE_ARRAY)
		return EINVAL;
	if (version != 1 || strcmp(arch, "arm64") || strcmp(model, "host") ||
	    strcmp(format, "raw"))
		return ENOTSUP;
	/* Secondary CPU power management and quota controllers are separate work. */
	if (cpus > 1 || r->quota_us != 100000)
		return ENOTSUP;
	if (generation != s->platform.generation)
		return ESTALE;
	if (cpus > s->platform.max_vcpus ||
	    r->ram > s->platform.max_memory_size)
		return ERANGE;
	if (ipcbus_view_count(devices) > 1)
		return ENOTSUP;
	if (ipcbus_view_count(devices)) {
		ipcbus_view device = ipcbus_view_at(devices, 0);
		const char *type = string(device, "type", 16);
		const char *backend = string(device, "backend", 16);

		if (!type || !backend ||
		    !keys(device, device_keys, ARRAY_SIZE(device_keys)))
			return EINVAL;
		if (!strcmp(type, "pl011"))
			r->serial = 1;
		else if (!strcmp(type, "ns16550"))
			r->serial = 2;
		else
			return ENOTSUP;
		if (!strcmp(backend, "console"))
			r->console = true;
		else if (strcmp(backend, "null"))
			return ENOTSUP;
	}
	r->image_fd = ipcbus_view_fd(ipcbus_view_get(images, "kernel"));
	if (r->image_fd < 0 || fstat(r->image_fd, &st) < 0 ||
	    (fcntl(r->image_fd, F_GETFL) & O_ACCMODE) == O_WRONLY ||
	    !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    (uint64_t)st.st_size > r->ram)
		return EINVAL;
	r->cpus = cpus;
	r->pids = pids;
	strcpy(r->name, name);
	strcpy(r->cmdline, cmdline);
	return 0;
}
