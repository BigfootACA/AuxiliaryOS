/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <errno.h>
#include <gui/apphost-native.h>
#include <boot-config/model.h>

static const struct {
	const char *name;
	int marker;
} bcd_api_names[] = {
	{"bcd.list", 0}, {"bcd.object", 0}, {"bcd.apply", 0},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out)
{
	const script_api *apis;
	size_t count;

	(void)fini_out;
	(void)opaque_out;
	(void)bcd_api_names;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	apis = boot_config_model_apis(&count);
	return host->register_apis(host->ctx, apis, count, NULL);
}
