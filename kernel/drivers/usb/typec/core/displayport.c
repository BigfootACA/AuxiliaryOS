// SPDX-License-Identifier: LGPL-3.0-or-later

#include <errno.h>
#include <kernel/usb/typec.h>

int typec_dp_mode_decode(const typec_mux_state *state, typec_dp_mode *mode)
{
	typec_dp_mode result = {0};
	unsigned int assignment;

	if (!state || !mode)
		return EINVAL;
	if (state->mode == TYPEC_STATE_SAFE || state->mode == TYPEC_STATE_USB) {
		result.usb3 = state->mode == TYPEC_STATE_USB;
		*mode = result;
		return 0;
	}
	if (state->svid != USB_TYPEC_DP_SID)
		return ENOTSUP;
	if (state->mode < TYPEC_DP_STATE_A || state->mode > TYPEC_DP_STATE_F)
		return EINVAL;
	assignment = (unsigned int)(state->mode - TYPEC_DP_STATE_A);
	result.pin_assignment = (uint8_t)BIT(assignment);
	result.usb3 = assignment == 1 || assignment == 3 || assignment == 5;
	result.lanes = result.usb3 ? 2 : 4;
	result.active = true;
	if (state->data) {
		const typec_displayport_data *data = state->data;
		unsigned int pins = (data->conf >> 8) & 0xffU;

		if (pins && pins != result.pin_assignment)
			return EPROTO;
		result.hpd = !!(data->status & DP_STATUS_HPD_STATE);
		result.irq = !!(data->status & DP_STATUS_IRQ_HPD);
		if (result.irq && !result.hpd)
			return EPROTO;
	}
	*mode = result;
	return 0;
}
