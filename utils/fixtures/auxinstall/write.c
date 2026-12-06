// SPDX-License-Identifier: LGPL-3.0-or-later
#include <auxinstall/host-api.h>

int32_t aux_install_main(int32_t version)
{
	uint32_t state;
	int32_t ret;

	if (version != AUX_INSTALL_HOST_ABI_VERSION)
		return AUX_INSTALL_HOST_E_VERSION;
	if (aux_install_host_command() == AUX_INSTALL_HOST_PREFLIGHT)
		return 0;
	ret = aux_install_host_action_state(0, (uint32_t)(uintptr_t)&state);
	if (ret)
		return ret;
	if (state < 2) {
		ret = aux_install_host_action(AUX_INSTALL_HOST_WRITE_IMAGE, 0);
		if (ret)
			return ret;
	}
	if (state < 3)
		return aux_install_host_action(AUX_INSTALL_HOST_VERIFY_IMAGE, 0);
	return 0;
}
