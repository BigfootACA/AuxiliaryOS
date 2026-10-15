// SPDX-License-Identifier: GPL-2.0-only

#define TAG "typec-dp-test"
#include <kernel/tests/selftest.h>
#include "../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include "../../drivers/soc/qcom/pmic-glink-altmode/pmic-glink-altmode.h"

static unsigned int passed, failed;

static void check(bool ok, const char *reason)
{
	if (ok)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", reason);
	}
}

static void mode_tests(void)
{
	static const unsigned int lane_counts[] = { 4, 2, 4, 2, 4, 2 };
	typec_dp_mode mode = { 0 };
	typec_displayport_data data = { .status = DP_STATUS_HPD_STATE };
	typec_mux_state state = { .svid = USB_TYPEC_DP_SID, .data = &data };

	for (unsigned int i = 0; i < ARRAY_SIZE(lane_counts); i++) {
		state.mode = TYPEC_DP_STATE_A + i;
		data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(i));
		check(!typec_dp_mode_decode(&state, &mode) && mode.active &&
			      mode.hpd && mode.lanes == lane_counts[i] &&
			      mode.usb3 == (lane_counts[i] == 2),
		      "decode the negotiated DP assignment and USB lane roles");
	}
	state.mode = TYPEC_DP_STATE_D;
	data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(2));
	check(typec_dp_mode_decode(&state, &mode) == EPROTO,
	      "reject conflicting mode and pin-assignment data");
	data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(3));
	data.status = DP_STATUS_IRQ_HPD;
	check(typec_dp_mode_decode(&state, &mode) == EPROTO,
	      "reject an IRQ without asserted HPD");
	state = (typec_mux_state){ .mode = TYPEC_STATE_SAFE };
	check(!typec_dp_mode_decode(&state, &mode) && !mode.active &&
		      !mode.lanes,
	      "safe mode releases DP ownership");
	state.mode = TYPEC_MODE_USB4;
	check(typec_dp_mode_decode(&state, &mode) == ENOTSUP,
	      "do not present USB4 tunneling as native DP AltMode");
}

static void phy_tests(void)
{
	struct qmp_combo *qmp = zalloc(sizeof(*qmp));
	phy_configure_opts_dp options = { .link_rate = 2700, .lanes = 4 };

	if (!qmp) {
		check(false, "allocate a PHY contract fixture");
		return;
	}
	mutex_init(&qmp->lock, "qmp-contract-test");
	qmp->dp_lane.private = qmp;
	qmp->qmpphy_mode = QMPPHY_MODE_USB3DP;
	qmp->dp_lane_limit = 2;
	check(qmp_combo_dp_configure(&qmp->dp_lane, &options) == EINVAL &&
		      !qmp->dp_opts.lanes,
	      "a two-lane AltMode refuses four-lane configuration before MMIO");
	options.lanes = 2;
	check(!qmp_combo_dp_configure(&qmp->dp_lane, &options) &&
		      qmp->dp_opts.lanes == 2,
	      "the same PHY accepts a legal two-lane configuration");
	qmp->dp_lane_limit = 0;
	check(qmp_combo_dp_configure(&qmp->dp_lane, &options) == ENODEV,
	      "USB-only mode has no DP lanes to configure");
	qmp->dp_lane_limit = 4;
	qmp->dp_powered = true;
	options.lanes = 4;
	check(qmp_combo_dp_configure(&qmp->dp_lane, &options) == EBUSY &&
		      qmp->dp_opts.lanes == 2,
	      "a live link cannot silently replace its lane count");
	check(qmp_combo_reconfigure_locked(qmp, true, QMPPHY_MODE_DP_ONLY) == EBUSY &&
		      qmp->qmpphy_mode == QMPPHY_MODE_USB3DP && !qmp->reverse,
	      "lane routing waits until the DP owner has drained the PHY");
	qmp->dp_powered = false;
	check(!qmp_combo_reconfigure_locked(qmp, true, QMPPHY_MODE_DP_ONLY) &&
		      qmp->reverse && qmp->dp_lane_limit == 4,
	      "a drained PHY can accept the new polarity and lane role");
	free(qmp);
}

static void queue_tests(void)
{
	qcom_pmic_glink_altmode *altmode = zalloc(sizeof(*altmode));
	pmic_altmode_event event = {
		.type = PMIC_ALTMODE_EVENT_NOTIFY,
		.generation = 1,
		.svid = USB_TYPEC_DP_SID,
		.hpd_state = true,
		.hpd_irq = true,
	};
	pmic_altmode_event *queued;

	if (!altmode) {
		check(false, "allocate an AltMode notification fixture");
		return;
	}
	spinlock_init(&altmode->event_lock);
	spinlock_init(&altmode->state_lock);
	completion_init(&altmode->event_available, "altmode-queue-test");
	altmode->events = list_queue_initiator;
	altmode->generation = 1;
	check(!pmic_altmode_queue(altmode, &event) &&
		      !pmic_altmode_queue(altmode, &event),
	      "queue repeated HPD IRQ notifications independently");
	event.hpd_state = false;
	event.hpd_irq = false;
	check(!pmic_altmode_queue(altmode, &event),
	      "queue disconnect after IRQs");
	for (unsigned int i = 0; i < 3; i++) {
		queued = pmic_altmode_dequeue(altmode);
		check(queued && queued->hpd_irq == (i < 2) &&
			      queued->hpd_state == (i < 2),
		      "notification order preserves IRQ edges and disconnect");
		free(queued);
	}
	for (unsigned int i = 0; i < PMIC_GLINK_MAX_EVENTS; i++)
		check(!pmic_altmode_queue(altmode, &event),
		      "fill the bounded queue");
	check(pmic_altmode_queue(altmode, &event) == ENOSPC &&
		      altmode->resync && altmode->generation == 2,
	      "overflow invalidates old link state and requests resynchronization");
	while ((queued = pmic_altmode_dequeue(altmode)))
		free(queued);
	free(altmode);
}

static int typec_dp_selftest(void)
{
	passed = failed = 0;
	mode_tests();
	phy_tests();
	queue_tests();
	log_info("Type-C DP self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(typec_dp, "typec-dp",
			 "Type-C DP lane and IRQ contract", typec_dp_selftest,
			 SELFTEST_DEFAULT);
