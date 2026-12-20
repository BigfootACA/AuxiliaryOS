/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.settings. */

#include <arpa/inet.h>
#include <conf.h>
#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <net/if.h>
#include <netinet/in.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

struct settings_state {
	int bus;
};

static int settings_bus(struct script *s)
{
	struct settings_state *st = script_call_data(s);

	if (!st)
		return -1;
	if (st->bus < 0)
		st->bus = ipcbus_create();
	return st->bus;
}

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

static uint64_t read_uptime_sec(void)
{
	FILE *f = fopen("/proc/uptime", "r");
	char line[64];
	double up = 0.0;

	if (!f)
		return 0;
	if (fgets(line, sizeof(line), f))
		up = strtod(line, NULL);
	fclose(f);
	return up > 0.0 ? (uint64_t)up : 0;
}

static int64_t count_installed_packages(int bus)
{
	ipcbus_result reply = {.timeout_ms = 1500};
	int64_t n = -1;

	if (bus < 0)
		return -1;
	if (ipcbus_call_method(bus, "/system/pkgd", "List", NULL, &reply) == 0 &&
	    reply.status >= 0) {
		if (ipcbus_view_type(reply.value) == IPCBUS_TYPE_ARRAY)
			n = (int64_t)ipcbus_view_count(reply.value);
		ipcbus_result_release(bus, &reply);
	}
	return n;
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
	for (size_t i = 0; ifs[i].if_name && used + 48 < cap; i++) {
		struct ifreq ifr;
		const char *state = "DOWN";
		char ipbuf[INET_ADDRSTRLEN] = "";

		if (sock >= 0) {
			memset(&ifr, 0, sizeof(ifr));
			snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s",
				 ifs[i].if_name);
			if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0 &&
			    (ifr.ifr_flags & IFF_UP))
				state = "UP";
			memset(&ifr, 0, sizeof(ifr));
			snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s",
				 ifs[i].if_name);
			if (ioctl(sock, SIOCGIFADDR, &ifr) == 0) {
				struct sockaddr_in *sin =
					(struct sockaddr_in *)&ifr.ifr_addr;
				(void)inet_ntop(AF_INET, &sin->sin_addr,
						ipbuf, sizeof(ipbuf));
			}
		}
		used += (size_t)snprintf(out + used, cap - used,
					 "%s%s (%s)%s%s",
					 used ? "\n" : "",
					 ifs[i].if_name, state,
					 ipbuf[0] ? "  " : "", ipbuf);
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
	const char *theme = "dark", *nav = "buttons";
	bool fps = false;
	int64_t bright = 80, dpi = 320, pkg_count = -1;
	int bus;

	(void)s;
	(void)args;
	(void)count;
	memset(&uts, 0, sizeof(uts));
	(void)uname(&uts);
	collect_network_summary(netbuf, sizeof(netbuf));

	bus = settings_bus(s);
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
			     "/desktop/shell/nav_mode", &v) == 0 && v) {
			const char *nv = ipcbus_value_as_string(v, NULL);

			if (nv && !strcmp(nv, "gestures"))
				nav = "gestures";
			ipcbus_value_free(v);
			v = NULL;
		}
		if (conf_get(bus, CONF_NAMESPACE_SYSTEM,
			     "/desktop/shell/dpi", &v) == 0 && v) {
			(void)ipcbus_value_as_int(v, &dpi);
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
		pkg_count = count_installed_packages(bus);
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
	(void)ipcbus_value_set(map, "nav_mode", ipcbus_value_string(nav));
	(void)ipcbus_value_set(map, "dpi", ipcbus_value_int(dpi));
	(void)ipcbus_value_set(map, "fps_meter", ipcbus_value_bool(fps));
	(void)ipcbus_value_set(map, "brightness_pct", ipcbus_value_int(bright));
	(void)ipcbus_value_set(map, "mem_mib",
			       ipcbus_value_int((int64_t)read_mem_mib()));
	(void)ipcbus_value_set(map, "uptime_s",
			       ipcbus_value_int((int64_t)read_uptime_sec()));
	(void)ipcbus_value_set(map, "packages", ipcbus_value_int(pkg_count));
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
	bus = settings_bus(s);
	if (bus < 0)
		return -1;
	val = ipcbus_value_string(mode);
	if (!val) {
		errno = ENOMEM;
		return -1;
	}
	rc = conf_set(bus, CONF_NAMESPACE_SYSTEM, "/desktop/shell/theme", val);
	if (rc == 0)
		rc = conf_set(bus, CONF_NAMESPACE_SYSTEM,
			      "/desktop/shell/theme_pack", val);
	ipcbus_value_free(val);
	return rc;
}

static int settings_set_nav(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *mode;
	ipcbus_value *val;
	int bus, rc;

	(void)count;
	(void)result;
	mode = ipcbus_value_as_string(args[0].value, NULL);
	if (!mode || (strcmp(mode, "buttons") && strcmp(mode, "gestures"))) {
		errno = EINVAL;
		return -1;
	}
	bus = settings_bus(s);
	if (bus < 0)
		return -1;
	val = ipcbus_value_string(mode);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/shell/nav_mode", val) : -1;
	ipcbus_value_free(val);
	return rc;
}

static int settings_set_dpi(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int64_t dpi = 320;
	ipcbus_value *val;
	int bus, rc;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &dpi) || dpi < 120 || dpi > 640) {
		errno = EINVAL;
		return -1;
	}
	bus = settings_bus(s);
	if (bus < 0)
		return -1;
	val = ipcbus_value_int(dpi);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/shell/dpi", val) : -1;
	ipcbus_value_free(val);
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

	(void)count;
	(void)result;
	(void)ipcbus_value_as_bool(args[0].value, &on);
	bus = settings_bus(s);
	if (bus < 0)
		return -1;
	val = ipcbus_value_bool(on);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/shell/fps_meter", val) : -1;
	ipcbus_value_free(val);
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

	(void)count;
	(void)result;
	(void)ipcbus_value_as_int(args[0].value, &pct);
	if (pct < 1)
		pct = 1;
	if (pct > 100)
		pct = 100;
	bus = settings_bus(s);
	if (bus < 0)
		return -1;
	val = ipcbus_value_int(pct);
	rc = val ? conf_set(bus, CONF_NAMESPACE_SYSTEM,
			    "/desktop/display/brightness", val) : -1;
	ipcbus_value_free(val);
	return rc;
}

static const script_api settings_apis[] = {
	{"settings.info", "", 'v', settings_info},
	{"settings.set_theme", "s", '-', settings_set_theme},
	{"settings.set_nav", "s", '-', settings_set_nav},
	{"settings.set_dpi", "i", '-', settings_set_dpi},
	{"settings.set_fps_meter", "b", '-', settings_set_fps},
	{"settings.set_brightness", "i", '-', settings_set_brightness},
};

static void settings_fini(void *opaque)
{
	struct settings_state *st = opaque;

	if (!st)
		return;
	if (st->bus >= 0)
		ipcbus_destroy(st->bus);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct settings_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	st->bus = -1;
	if (host->register_apis(host->ctx, settings_apis,
				sizeof(settings_apis) / sizeof(*settings_apis),
				st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = settings_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
