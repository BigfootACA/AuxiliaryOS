// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dsi-cleanup-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include <kernel/tests/selftest.h>
#include <stdio.h>

struct cleanup_fixture;
struct cleanup_supply {
	struct cleanup_fixture *fixture;
	unsigned int event;
	bool enabled;
};

struct cleanup_fixture {
	qcom_dsi hosts[2];
	device devices[2], panel_dev, phy_dev;
	device_mem resources[2];
	uint32_t registers[2][0x300 / 4];
	display_panel panel;
	phy lanes[2], *lane_ptrs[2];
	phy_provider provider;
	qcom_dsi_phy_config configs[2];
	unsigned int inits[2], exits[2], ons[2], offs[2];
	unsigned int off_order[16], off_count, disables;
	int prepare_error, enable_error, disable_error, unprepare_error;
	bool channel_lost;
	bool enabled_before_video;
	fdt tree;
	uint32_t storage[1024];
	regulator_desc supply_descs[2];
	regulator_dev *supply_providers[2];
	struct cleanup_supply supply_data[2];
	gpio_chip digital_gpio;
	int power_events[24];
	unsigned int power_count, supply_failure;
	bool digital_value, digital_failure;
};

static struct cleanup_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static bool link_alive(struct cleanup_fixture *f)
{
	return f->hosts[0].powered && f->hosts[1].powered &&
		f->lanes[0].power_count == 1 && f->lanes[1].power_count == 1;
}

static int panel_prepare(display_panel *panel)
{
	struct cleanup_fixture *f = panel->private;

	f->channel_lost |= !link_alive(f);
	return f->prepare_error;
}

static int panel_enable(display_panel *panel)
{
	struct cleanup_fixture *f = panel->private;

	f->channel_lost |= !link_alive(f);
	f->enabled_before_video |= !f->hosts[0].streaming || !f->hosts[1].streaming ||
		!(dsi_read(&f->hosts[0], DSI_CTRL) & DSI_CTRL_VIDEO_MODE) ||
		!(dsi_read(&f->hosts[1], DSI_CTRL) & DSI_CTRL_VIDEO_MODE);
	return f->enable_error;
}

static int panel_disable(display_panel *panel)
{
	struct cleanup_fixture *f = panel->private;

	f->channel_lost |= !link_alive(f);
	f->disables++;
	return f->disable_error;
}

static int panel_unprepare(display_panel *panel)
{
	struct cleanup_fixture *f = panel->private;

	f->channel_lost |= !link_alive(f);
	return f->unprepare_error;
}

static const display_panel_ops panel_ops = {
	.prepare = panel_prepare, .enable = panel_enable,
	.disable = panel_disable, .unprepare = panel_unprepare,
};

static int lane_init(phy *lane)
{
	struct cleanup_fixture *f = lane->private;

	f->inits[lane->id]++;
	return 0;
}

static int lane_exit(phy *lane)
{
	struct cleanup_fixture *f = lane->private;

	f->exits[lane->id]++;
	return 0;
}

static int lane_on(phy *lane)
{
	struct cleanup_fixture *f = lane->private;

	f->ons[lane->id]++;
	return 0;
}

static int lane_off(phy *lane)
{
	struct cleanup_fixture *f = lane->private;

	f->offs[lane->id]++;
	if (f->off_count < ARRAY_SIZE(f->off_order))
		f->off_order[f->off_count++] = lane->id;
	return 0;
}

static int lane_configure(phy *lane, const void *options)
{
	struct cleanup_fixture *f = lane->private;

	f->configs[lane->id] = *(const qcom_dsi_phy_config *)options;
	return 0;
}

static const phy_ops lane_ops = {
	.init = lane_init, .exit_checked = lane_exit,
	.power_on = lane_on, .power_off_checked = lane_off, .configure = lane_configure,
};

static void power_event(struct cleanup_fixture *fixture, int event)
{
	if (fixture->power_count < ARRAY_SIZE(fixture->power_events))
		fixture->power_events[fixture->power_count++] = event;
}

static int supply_enable(regulator_dev *provider)
{
	struct cleanup_supply *supply = regulator_get_drvdata(provider);

	power_event(supply->fixture, supply->event);
	if (supply->fixture->supply_failure == supply->event)
		return EIO;
	supply->enabled = true;
	return 0;
}

static int supply_disable(regulator_dev *provider)
{
	struct cleanup_supply *supply = regulator_get_drvdata(provider);

	power_event(supply->fixture, -(int)supply->event);
	supply->enabled = false;
	return 0;
}

static int supply_enabled(regulator_dev *provider)
{
	struct cleanup_supply *supply = regulator_get_drvdata(provider);

	return supply->enabled;
}

static const regulator_ops supply_ops = {
	.enable = supply_enable, .disable = supply_disable, .is_enabled = supply_enabled,
};

static int digital_direction(gpio_chip *chip, unsigned int offset)
{
	(void)chip;
	(void)offset;
	return GPIO_DIRECTION_OUTPUT;
}

static int digital_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct cleanup_fixture *fixture = gpiochip_get_data(chip);

	(void)offset;
	power_event(fixture, value ? 2 : -2);
	if (value && fixture->digital_failure)
		return EIO;
	fixture->digital_value = value;
	return 0;
}

static int digital_get(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *fixture = gpiochip_get_data(chip);

	(void)offset;
	return fixture->digital_value;
}

static int digital_input(gpio_chip *chip, unsigned int offset)
{
	(void)chip;
	(void)offset;
	return EOPNOTSUPP;
}

static const gpio_ops digital_ops = {
	.get_direction = digital_direction, .direction_input = digital_input,
	.direction_output = digital_output, .get = digital_get, .set = digital_output,
};

static int fixture_init(struct cleanup_fixture *f)
{
	int r;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)))
		return EIO;
	f->phy_dev.status = DEVICE_STARTED;
	strlcpy(f->phy_dev.id, "dsi-cleanup-phy", sizeof(f->phy_dev.id));
	for (unsigned int i = 0; i < ARRAY_SIZE(f->lanes); i++) {
		f->lanes[i] = (phy) { .ops = &lane_ops, .private = f };
		f->lane_ptrs[i] = &f->lanes[i];
	}
	f->provider = (phy_provider) {
		.dev = &f->phy_dev, .phys = f->lane_ptrs, .count = 2,
	};
	r = phy_provider_register(&f->provider);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->hosts); i++) {
		qcom_dsi *d = &f->hosts[i];

		d->dev = &f->devices[i];
		snprintf(d->dev->id, sizeof(d->dev->id), "dsi-cleanup-host%u", i);
		d->dev->res = &f->resources[i];
		d->dev->res->real = 0x30000000U + i * 0x1000U;
		d->base = (uint8_t *)f->registers[i];
		d->length = sizeof(f->registers[i]);
		d->dsi_phy = &f->lanes[i];
		d->bonded = d->sync_dual = true;
		d->bond_master = !i;
		d->bond_peer = &f->hosts[!i];
		d->attached = true;
		d->lanes = d->max_data_lanes = 4;
		d->format = MIPI_DSI_FMT_RGB888;
		d->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_LPM;
		d->is_6g = true;
		d->hw_version = DSI_6G_VERSION_2_8;
		d->bridge.private = d;
		spinlock_init(&d->irq_lock);
		completion_init(&d->transfer_done, "dsi-cleanup-transfer");
		d->host = (display_mipi_dsi_host) {
			.dev = d->dev, .ops = &qcom_dsi_host_ops, .private = d,
		};
		r = display_mipi_dsi_host_register(&d->host);
		if (r)
			return r;
		d->host_registered = true;
	}
	f->panel_dev.of = (of_node) { .fdt = &f->tree, .node = 0 };
	strlcpy(f->panel_dev.id, "dsi-cleanup-panel", sizeof(f->panel_dev.id));
	f->panel = (display_panel) {
		.dev = &f->panel_dev, .ops = &panel_ops, .private = f,
	};
	r = display_panel_register(&f->panel);
	if (r)
		return r;
	/* Supply a registered panel node through the existing lookup path. */
	f->hosts[0].downstream_panel_valid = true;
	f->hosts[0].downstream_panel = f->panel_dev.of;
	return 0;
}

static void cleanup_cases(struct cleanup_fixture *f)
{
	static const display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	qcom_dsi *d = &f->hosts[0], *peer = &f->hosts[1];
	int r;

	f->prepare_error = EIO;
	f->unprepare_error = EREMOTEIO;
	r = qcom_dsi_bridge_ops.atomic_pre_enable(&d->bridge, &mode);
	check(r == EREMOTEIO && d->panel_cleanup_pending && link_alive(f) &&
		f->panel.cleanup_pending == DISPLAY_PANEL_CLEANUP_PREPARE &&
		f->configs[0].usecase == QCOM_DSI_PHY_MASTER &&
		f->configs[1].usecase == QCOM_DSI_PHY_SLAVE &&
		f->configs[0].pll_peer == &f->lanes[1] && f->configs[1].pll_peer == &f->lanes[0],
	      "failed pre-enable retains both native PHY references and shared PLL identities");
	r = qcom_dsi_bridge_ops.atomic_pre_enable(&d->bridge, &mode);
	check(r == EREMOTEIO && link_alive(f) && f->inits[0] == 1 && f->inits[1] == 1 &&
		f->ons[0] == 1 && f->ons[1] == 1,
	      "pre-enable retry cleans the pending panel before adding any power references");
	check(dsi_power_off_pair(d, peer) == EBUSY && dsi_bond_remove_check(peer) == EBUSY &&
		link_alive(f) && !f->off_count,
	      "direct power-off and slave removal cannot bypass pending panel cleanup");
	f->prepare_error = f->unprepare_error = 0;
	r = dsi_bridge_cleanup(d);
	check(!r && !d->panel_cleanup_pending && !d->panel && !d->powered && !peer->powered &&
		!f->lanes[0].init_count && !f->lanes[1].init_count &&
		f->offs[0] == 1 && f->offs[1] == 1 && f->exits[0] == 1 && f->exits[1] == 1 &&
		f->off_order[0] == 0 && f->off_order[1] == 1 && !f->channel_lost,
	      "cleanup retry retires the PLL source before its sink after panel commands finish");
	r = qcom_dsi_bridge_ops.atomic_pre_enable(&d->bridge, &mode);
	if (!r)
		r = qcom_dsi_bridge_ops.atomic_enable(&d->bridge, &mode);
	check(!r && f->panel.enabled && d->streaming && peer->streaming && link_alive(f) &&
		!f->enabled_before_video,
	      "both video controllers are streaming before panel enable is invoked");
	f->disable_error = EIO;
	r = dsi_bridge_stop(d);
	check(r == EIO && f->panel.enabled && d->panel_cleanup_pending && link_alive(f) &&
		!d->streaming && !peer->streaming &&
		(dsi_read(d, DSI_CTRL) & 7) == (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE) &&
		(dsi_read(peer, DSI_CTRL) & 7) == (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE) &&
		f->offs[0] == 1 && f->offs[1] == 1,
	      "panel disable failure retains command channels and PHYs after video quiesce");
	check(dsi_power_off_pair(d, peer) == EBUSY && dsi_bond_remove_check(peer) == EBUSY &&
		f->panel.cleanup_pending == DISPLAY_PANEL_CLEANUP_ENABLE && link_alive(f),
	      "an enabled panel blocks low-level power-off and slave retirement");
	f->disable_error = 0;
	f->unprepare_error = EREMOTEIO;
	r = dsi_bridge_cleanup(d);
	check(r == EREMOTEIO && d->panel_cleanup_pending && !f->panel.enabled && link_alive(f) &&
		!d->streaming && !peer->streaming &&
		f->panel.cleanup_pending == DISPLAY_PANEL_CLEANUP_PREPARE &&
		(dsi_read(d, DSI_CTRL) & (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE)) ==
			(DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE) &&
		(dsi_read(peer, DSI_CTRL) & (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE)) ==
			(DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE),
	      "unprepare failure leaves both command channels available for a later retry");
	f->unprepare_error = 0;
	r = dsi_bridge_cleanup(d);
	check(!r && !d->panel_cleanup_pending && !f->panel.cleanup_pending &&
		!f->lanes[0].power_count && !f->lanes[1].power_count &&
		f->offs[0] == 2 && f->offs[1] == 2 && f->exits[0] == 2 && f->exits[1] == 2 &&
		f->disables == 2 && !f->channel_lost,
	      "the final retry releases each PHY once without repeating completed panel disable");
	r = qcom_dsi_bridge_ops.atomic_pre_enable(&d->bridge, &mode);
	f->enable_error = EIO;
	f->disable_error = EREMOTEIO;
	if (!r)
		r = qcom_dsi_bridge_ops.atomic_enable(&d->bridge, &mode);
	check(r == EREMOTEIO && !f->enabled_before_video && link_alive(f) &&
		d->streaming && peer->streaming && d->panel_cleanup_pending &&
		f->panel.cleanup_pending == DISPLAY_PANEL_CLEANUP_ENABLE,
	      "panel enable and rollback failure retain the running video link for checked stop");
	r = dsi_bridge_stop(d);
	check(r == EREMOTEIO && link_alive(f) && !d->streaming && !peer->streaming &&
		(dsi_read(d, DSI_CTRL) & 7) == (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE) &&
		(dsi_read(peer, DSI_CTRL) & 7) == (DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE),
	      "failed rollback retries stop video while preserving both command engines");
	f->enable_error = f->disable_error = 0;
	check(!dsi_bridge_cleanup(d) && !d->panel_cleanup_pending &&
		!f->lanes[0].power_count && !f->lanes[1].power_count &&
		f->offs[0] == 3 && f->offs[1] == 3 && !f->channel_lost,
	      "checked retry finishes failed video activation without leaking PHY references");
}

static int supply_cases(struct cleanup_fixture *fixture)
{
	static const display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	const int normal[] = { 1, 2, 3, -3, -2, -1 };
	const int digital_failed[] = { 1, 2, -1 };
	const int analog_failed[] = { 1, 2, 3, -2, -1 };
	qcom_dsi *host = &fixture->hosts[0], *peer = &fixture->hosts[1];
	int result;

	host->panel_supply_count = 3;
	for (unsigned int index = 0; index < 2; index++) {
		regulator_config config = { .dev = &fixture->phy_dev,
			.driver_data = &fixture->supply_data[index] };

		fixture->supply_data[index] = (struct cleanup_supply) {
			.fixture = fixture, .event = index ? 3 : 1,
		};
		fixture->supply_descs[index] = (regulator_desc) {
			.name = index ? "dsi-cleanup-vci" : "dsi-cleanup-vddio",
			.ops = &supply_ops, .fixed_uV = 1800000, .n_voltages = 1,
		};
		fixture->supply_providers[index] = regulator_register(&fixture->supply_descs[index], &config);
		if (!fixture->supply_providers[index])
			return errno ?: EIO;
		host->panel_supplies[index * 2] = regulator_get(NULL, fixture->supply_descs[index].name);
		if (!host->panel_supplies[index * 2])
			return errno ?: EIO;
	}
	fixture->digital_gpio = (gpio_chip) {
		.label = "dsi-cleanup-digital", .dev = &fixture->phy_dev,
		.ops = &digital_ops, .driver_data = fixture, .ngpio = 1, .base = -1,
	};
	result = gpiochip_add(&fixture->digital_gpio);
	if (result)
		return result;
	host->panel_dvdd_gpio = gpio_to_desc(&fixture->digital_gpio, 0, GPIO_ACTIVE_HIGH);
	if (!host->panel_dvdd_gpio)
		return ENODEV;
	result = gpiod_request(host->panel_dvdd_gpio, "dsi-cleanup-digital");
	if (result)
		return result;
	for (unsigned int index = 0; index < host->panel_supply_count; index++)
		host->panel_supply_configs[index].enable_load = -1;
	result = dsi_power_on_pair(host, peer, &mode);
	check(!result && host->panel_supplies_enabled == 3 && fixture->digital_value &&
		fixture->power_count == 3 && !memcmp(fixture->power_events, normal, 3 * sizeof(int)),
	      "panel power enables VDDIO then digital GPIO then VCI");
	result = dsi_power_off_pair(host, peer);
	check(!result && !host->panel_supplies_enabled && !fixture->digital_value &&
		fixture->power_count == ARRAY_SIZE(normal) &&
		!memcmp(fixture->power_events, normal, sizeof(normal)),
	      "panel power disables VCI then digital GPIO then VDDIO");
	fixture->power_count = 0;
	fixture->digital_failure = true;
	result = dsi_power_on_pair(host, peer, &mode);
	check(result == EIO && !host->panel_supplies_enabled && !fixture->digital_value &&
		!fixture->supply_data[0].enabled && !fixture->supply_data[1].enabled &&
		fixture->power_count == ARRAY_SIZE(digital_failed) &&
		!memcmp(fixture->power_events, digital_failed, sizeof(digital_failed)),
	      "digital GPIO enable failure rolls back only the enabled upstream rail");
	fixture->digital_failure = false;
	fixture->power_count = 0;
	fixture->supply_failure = 3;
	result = dsi_power_on_pair(host, peer, &mode);
	check(result == EIO && !host->panel_supplies_enabled && !fixture->digital_value &&
		!fixture->supply_data[0].enabled && !fixture->supply_data[1].enabled &&
		fixture->power_count == ARRAY_SIZE(analog_failed) &&
		!memcmp(fixture->power_events, analog_failed, sizeof(analog_failed)),
	      "VCI failure unwinds the digital GPIO before the upstream rail");
	fixture->supply_failure = 0;
	fixture->power_count = 0;
	result = dsi_power_on_pair(host, peer, &mode);
	if (!result)
		result = dsi_power_off_pair(host, peer);
	check(!result && fixture->power_count == ARRAY_SIZE(normal) &&
		!memcmp(fixture->power_events, normal, sizeof(normal)),
	      "panel power retries after failure without duplicate votes");
	return 0;
}

static int fixture_cleanup(struct cleanup_fixture *f)
{
	int r;

	f->prepare_error = f->enable_error = f->disable_error = f->unprepare_error = 0;
	f->digital_failure = false;
	f->supply_failure = 0;
	if (f->hosts[0].powered || f->hosts[0].phy_initialized ||
	    f->hosts[1].powered || f->hosts[1].phy_initialized) {
		r = dsi_bridge_cleanup(&f->hosts[0]);
		if (r)
			return r;
	}
	for (unsigned int index = 0; index < f->hosts[0].panel_supply_count; index++) {
		r = regulator_put_checked(f->hosts[0].panel_supplies[index]);
		if (r)
			return r;
		f->hosts[0].panel_supplies[index] = NULL;
	}
	f->hosts[0].panel_supply_count = 0;
	gpiod_put(f->hosts[0].panel_dvdd_gpio);
	f->hosts[0].panel_dvdd_gpio = NULL;
	if (f->digital_gpio.registered && (r = gpiochip_remove(&f->digital_gpio)))
		return r;
	for (unsigned int index = 0; index < ARRAY_SIZE(f->supply_providers); index++) {
		if (f->supply_providers[index] && (r = regulator_unregister(f->supply_providers[index])))
			return r;
		f->supply_providers[index] = NULL;
	}
	if (f->panel.registered) {
		r = display_panel_unregister(&f->panel);
		if (r)
			return r;
	}
	for (unsigned int i = ARRAY_SIZE(f->hosts); i; i--)
		if (f->hosts[i - 1].host_registered) {
			r = display_mipi_dsi_host_unregister(&f->hosts[i - 1].host);
			if (r)
				return r;
		}
	return f->provider.registered ? phy_provider_unregister(&f->provider) : 0;
}

static int qcom_dsi_cleanup_selftest(void)
{
	struct cleanup_fixture *f;
	int r, cleanup;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(f);
	if (!r) {
		cleanup_cases(f);
		r = supply_cases(f);
	}
	cleanup = fixture_cleanup(f);
	if (cleanup) {
		retained = f;
		return cleanup;
	}
	free(f);
	log_info("Qualcomm DSI cleanup self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_cleanup, "qcom-dsi-cleanup",
			 "Qualcomm DSI panel cleanup ownership", qcom_dsi_cleanup_selftest,
			 SELFTEST_DEFAULT);
