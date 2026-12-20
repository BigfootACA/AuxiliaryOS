/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.settings. */

#include <conf.h>
#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <net/if.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

static uint64_t read_mem_mib(void)
{
	FILE *f = fopen("/proc/meminfo", "r");
	char line[128];
	unsigned long long kib = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "MemTotal: %llu kB", &kib) == 1)
			break;
	}
	fclose(f);
	return kib / 1024ULL;
}

static void collect_network_summary(char *out, size_t cap)
{
	struct if_nameindex *ifs = if_nameindex();
	int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	size_t used = 0;

	out[0] = '\0';
	if (!ifs) {
		if (sock >= 0)
			close(sock);
		snprintf(out, cap, "No interfaces");
		return;
	}
	for (size_t i = 0; ifs[i].if_name && used + 32 < cap; i++) {
		struct ifreq ifr;
		const char *state = "DOWN";

		if (sock >= 0) {
			memset(&ifr, 0, sizeof(ifr));
			snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s",
				 ifs[i].if_name);
			if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0 &&
			    (ifr.ifr_flags & IFF_UP))
				state = "UP";
		}
		used += (size_t)snprintf(out + used, cap - used, "%s%s (%s)",
					 used ? "\n" : "",
					 ifs[i].if_name, state);
	}
	if (!used)
		snprintf(out, cap, "No interfaces");
	if (sock >= 0)
		close(sock);
	if_freenameindex(ifs);
}

static int settings_info(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct utsname uts;
	ipcbus_value *map, *v = NULL;
	char netbuf[512];
	const char *theme = "dark";
	bool fps = false;
	int64_t bright = 80;
	int bus;

	(void)s;
	(void)args;
	(void)count;
	memset(&uts, 0, sizeof(uts));
	(void)uname(&uts);
	collect_network_summary(netbuf, sizeof(netbuf));

	bus = ipcbus_create();
	if (bus >= 0) {
		if (conf_get(bus, CONF_NAMESPACE_SYSTEM,
			     "/desktop/shell/theme", &v) == 0 && v) {
			const char *tv = ipcbus_value_as_string(v, NULL);

			if (tv && tv[0])
				theme = !strcmp(tv, "light") ? "light" : "dark";
			ipcbus_value_free(v);
			v = NULL;
		}
		if (conf_get(bus, CONF_NAMESPACE_SYSTEM,
			     "/desktop/shell/fps_meter", &v) == 0 && v) {
			(void)ipcbus_value_as_bool(v, &fps);
			ipcbus_value_free(v);
			v = NULL;
		}
		if (conf_get(bus, CONF_NAMESPACE_SYSTEM,
			     "/desktop/display/brightness", &v) == 0 && v) {
			(void)ipcbus_value_as_int(v, &bright);
			ipcbus_value_free(v);
			v = NULL;
		}
		ipcbus_destroy(bus);
	}

	map = ipcbus_value_map();
	if (!map) {
		errno = ENOMEM;
		return -1;
	}
	(void)ipcbus_value_set(map, "sysname",
			       ipcbus_value_string(uts.sysname));
	(void)ipcbus_value_set(map, "release",
			       ipcbus_value_string(uts.release));
	(void)ipcbus_value_set(map, "machine",
			       ipcbus_value_string(uts.machine));
	(void)ipcbus_value_set(map, "nodename",
			       ipcbus_value_string(uts.nodename));
	(void)ipcbus_value_set(map, "theme", ipcbus_value_string(theme));
	(void)ipcbus_value_set(map, "fps_meter", ipcbus_value_bool(fps));
	(void)ipcbus_value_set(map, "brightness_pct", ipcbus_value_int(bright));
	(void)ipcbus_value_set(map, "mem_mib",
			       ipcbus_value_int((int64_t)read_mem_mib()));
	(void)ipcbus_value_set(map, "network", ipcbus_value_string(netbuf));
	result->value = map;
	return 0;
}

static int settings_set_theme(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *mode;
	ipcbus_value *val;
	int bus, rc;

	(void)s;
	(void)count;
	(void)result;
	mode = ipcbus_value_as_string(args[0].value, NULL);
	if (!mode || (strcmp(mode, "dark") && strcmp(mode, "light"))) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	val = ipcbus_value_string(mode);
	if (!val) {
		ipcbus_destroy(bus);
		errno = ENOMEM;
		return -1;
	}
	rc = conf_set(bus, CONF_NAMESPACE_SYSTEM, "/desktop/shell/theme", val);
	if (rc == 0)
		rc = conf_set(bus, CONF_NAMESPACE_SYSTEM,
			      "/desktop/shell/theme_pack", val);
	ipcbus_value_free(val);
	ipcbus_destroy(bus);
	return rc;
}

static int settings_set_fps(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	bool on = false;
	ipcbus_value *val;
	int bus, rc;

	(void)s;
	(void)count;
	(void)result;
	(void)ipcbus_value_as_bool(args[0].value, &on);
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	val = ipcbus_value_bool(on);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/shell/fps_meter", val) : -1;
	ipcbus_value_free(val);
	ipcbus_destroy(bus);
	return rc;
}

static int settings_set_brightness(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int64_t pct = 80;
	ipcbus_value *val;
	int bus, rc;

	(void)s;
	(void)count;
	(void)result;
	(void)ipcbus_value_as_int(args[0].value, &pct);
	if (pct < 1)
		pct = 1;
	if (pct > 100)
		pct = 100;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	val = ipcbus_value_int(pct);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/display/brightness", val) : -1;
	ipcbus_value_free(val);
	ipcbus_destroy(bus);
	return rc;
}

static const script_api settings_apis[] = {
	{"settings.info", "", 'v', settings_info},
	{"settings.set_theme", "s", '-', settings_set_theme},
	{"settings.set_fps_meter", "b", '-', settings_set_fps},
	{"settings.set_brightness", "i", '-', settings_set_brightness},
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
	return host->register_apis(host->ctx, settings_apis,
				   sizeof(settings_apis) /
				   sizeof(*settings_apis), NULL);
}
