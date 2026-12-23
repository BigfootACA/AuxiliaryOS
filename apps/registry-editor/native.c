/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <errno.h>
#include <gui/apphost-native.h>
#include <registry-editor/model.h>

/* Packaging reads the names the scripts may call from here. */
static const struct {
	const char *name;
	int marker;
} registry_api_names[] = {
	{"reg.list", 0}, {"reg.value", 0}, {"reg.convert", 0}, {"reg.apply", 0},
	{"reg.search", 0}, {"reg.search_take", 0}, {"reg.permissions", 0},
};

static void native_fini(void *opaque)
{
	(void)opaque;
	registry_editor_model_fini();
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out)
{
	const script_api *apis;
	size_t count;

	(void)opaque_out;
	(void)registry_api_names;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !fini_out) {
		errno = EINVAL;
		return -1;
	}
	registry_editor_model_bind(host);
	*fini_out = native_fini;
	apis = registry_editor_model_apis(&count);
	return host->register_apis(host->ctx, apis, count, NULL);
}
