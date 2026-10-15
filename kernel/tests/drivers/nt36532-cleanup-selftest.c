// SPDX-License-Identifier: GPL-2.0-only
#define TAG "nt36532-cleanup-test"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include "../../drivers/interaction/display/panel/nt36532-private.h"
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <stdio.h>

struct cleanup_follower {
	display_panel_follower follower;
	unsigned int starts, stops;
	int start_error, stop_error;
};

struct cleanup_fixture {
	nt36532 panel;
	device dev, hosts_dev[2], follower_dev[2];
	display_mipi_dsi_host hosts[2];
	regulator_desc supply_desc;
	regulator_dev *supply;
	gpio_chip gpio;
	struct cleanup_follower followers[2];
	fdt tree;
	uint32_t storage[1024];
	unsigned int enables, disables, writes;
	int supply_error, reset_error, command_error, off_error, pps_error;
	bool supply_on, reset_value, reset_output;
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

static int supply_enable(regulator_dev *rdev)
{
	struct cleanup_fixture *f = regulator_get_drvdata(rdev);

	f->enables++;
	f->supply_on = true;
	return 0;
}

static int supply_disable(regulator_dev *rdev)
{
	struct cleanup_fixture *f = regulator_get_drvdata(rdev);

	f->disables++;
	if (f->supply_error)
		return f->supply_error;
	f->supply_on = false;
	return 0;
}

static int supply_enabled(regulator_dev *rdev)
{
	struct cleanup_fixture *f = regulator_get_drvdata(rdev);

	return f->supply_on;
}

static const regulator_ops supply_ops = {
	.enable = supply_enable,
	.disable = supply_disable,
	.is_enabled = supply_enabled,
};

static int reset_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	if (!value && f->reset_error)
		return f->reset_error;
	f->reset_value = value;
	f->reset_output = true;
	return 0;
}

static int reset_get(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	return f->reset_value;
}

static int reset_input(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	f->reset_output = false;
	return 0;
}

static int reset_direction(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	return f->reset_output ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static const gpio_ops reset_ops = {
	.get_direction = reset_direction, .direction_input = reset_input,
	.direction_output = reset_set, .get = reset_get, .set = reset_set,
};

static int capture_transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
			    const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	struct cleanup_fixture *f = host->private;
	const uint8_t *data = tx;

	(void)channel;
	(void)rx;
	if (!data || !tx_len || rx_len)
		return -EINVAL;
	f->writes++;
	if (type == MIPI_DSI_PICTURE_PARAMETER_SET && f->pps_error)
		return -f->pps_error;
	if (type != MIPI_DSI_PICTURE_PARAMETER_SET && data[0] == MIPI_DCS_SET_DISPLAY_OFF &&
	    f->off_error)
		return -f->off_error;
	return f->command_error ? -f->command_error : (int)tx_len;
}

static const display_mipi_dsi_host_ops capture_ops = {.transfer = capture_transfer};

static int follower_start(display_panel_follower *follower)
{
	struct cleanup_follower *f = follower->private;

	f->starts++;
	return f->start_error;
}

static int follower_stop(display_panel_follower *follower)
{
	struct cleanup_follower *f = follower->private;

	f->stops++;
	return f->stop_error;
}

static const display_panel_follower_ops follower_ops = {
	.panel_prepared = follower_start,
	.panel_unpreparing = follower_stop,
};

static int fixture_init(struct cleanup_fixture *f)
{
	nt36532 *p = &f->panel;
	regulator_config config = {.dev = &f->dev, .driver_data = f};
	int r;

	f->tree = f->storage;
	r = fdt_create_empty_tree(f->tree, sizeof(f->storage));
	if (r)
		return EIO;
	if (fdt_setprop_u32(f->tree, 0, "phandle", 1))
		return EIO;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->followers); i++) {
		char name[24];
		int node;

		snprintf(name, sizeof(name), "follower%u", i);
		node = fdt_add_subnode(f->tree, 0, name);
		if (node < 0 || fdt_setprop_u32(f->tree, node, "panel", 1))
			return EIO;
	}
	f->dev.of = (of_node) { .fdt = &f->tree, .node = 0 };
	strlcpy(f->dev.id, "nt36532-cleanup-test", sizeof(f->dev.id));
	f->supply_desc = (regulator_desc){
	    .name = "nt36532-cleanup-supply",
	    .ops = &supply_ops,
	    .fixed_uV = 1800000,
	};
	f->supply = regulator_register(&f->supply_desc, &config);
	if (!f->supply)
		return errno ?: EIO;
	p->vddi = regulator_get(NULL, f->supply_desc.name);
	if (!p->vddi)
		return errno ?: EIO;
	f->gpio = (gpio_chip){
	    .label = "nt36532-cleanup-reset",
	    .dev = &f->dev,
	    .ops = &reset_ops,
	    .driver_data = f,
	    .ngpio = 1,
	    .base = -1,
	};
	r = gpiochip_add(&f->gpio);
	if (r)
		return r;
	p->reset_gpio = gpio_to_desc(&f->gpio, 0, GPIO_ACTIVE_LOW);
	if (!p->reset_gpio)
		return errno ?: EIO;
	r = gpiod_request(p->reset_gpio, "nt36532-cleanup-reset");
	if (r)
		return r;
	p->reset_requested = true;
	r = gpiod_direction_output(p->reset_gpio, true);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->hosts); i++) {
		snprintf(f->hosts_dev[i].id, sizeof(f->hosts_dev[i].id), "nt36532-test-host%u", i);
		f->hosts[i] = (display_mipi_dsi_host){
		    .dev = &f->hosts_dev[i],
		    .ops = &capture_ops,
		    .private = f,
		};
		r = display_mipi_dsi_host_register(&f->hosts[i]);
		if (r)
			return r;
		r = display_mipi_dsi_device_init(&p->dsi[i], &f->dev, &f->hosts[i], 0, 4,
						 MIPI_DSI_FMT_RGB101010, MIPI_DSI_MODE_LPM);
		if (!r)
			r = display_mipi_dsi_attach(&p->dsi[i]);
		if (r)
			return r;
	}
	p->desc = &nt36532_boe_desc;
	p->panel = (display_panel){
	    .dev = &f->dev,
	    .ops = &nt36532_panel_ops,
	    .private = p,
	};
	return display_panel_register(&p->panel);
}

static void cleanup_cases(struct cleanup_fixture *f)
{
	nt36532 *p = &f->panel;
	display_panel *panel = &p->panel;
	int r;

	f->command_error = EIO;
	f->supply_error = EREMOTEIO;
	r = display_panel_prepare(panel);
	check(r == EREMOTEIO && p->vddi_enabled && f->supply_on && !panel->prepared &&
		  panel->cleanup_pending == DISPLAY_PANEL_CLEANUP_PREPARE && f->enables == 1,
	      "failed prepare retains the actual NT36532 regulator lease and pending unprepare");
	check(display_panel_prepare(panel) == EBUSY && f->enables == 1 &&
		  display_panel_unregister(panel) == EBUSY,
	      "pending cleanup blocks duplicate supply enables and panel removal");
	f->command_error = f->supply_error = 0;
	r = display_panel_unprepare(panel);
	check(!r && !p->vddi_enabled && !f->supply_on && !panel->cleanup_pending &&
		  f->enables == 1 && f->disables == 3,
	      "unprepare retry retires the original supply reference exactly once");
	check(!display_panel_prepare(panel) && panel->prepared && f->enables == 2,
	      "a new prepare starts only after the previous supply ownership retires");
	f->pps_error = EIO;
	f->off_error = EREMOTEIO;
	r = display_panel_enable(panel);
	check(r == EREMOTEIO && !panel->enabled && p->vddi_enabled &&
		  panel->cleanup_pending == DISPLAY_PANEL_CLEANUP_ENABLE,
	      "PPS failure followed by display-off failure retains pending panel disable");
	check(display_panel_enable(panel) == EBUSY && display_panel_unprepare(panel) == EBUSY,
	      "a partial display-on cannot be enabled again or bypass disable during teardown");
	f->pps_error = f->off_error = 0;
	check(!display_panel_disable(panel) && !panel->cleanup_pending &&
		  !display_panel_unprepare(panel) && !p->vddi_enabled && !f->supply_on,
	      "disable and unprepare retries finish partial display activation");
	f->reset_error = EBUSY;
	r = display_panel_prepare(panel);
	check(r == EBUSY && p->vddi_enabled && f->supply_on && panel->cleanup_pending &&
		  f->enables == 3,
	      "reset assertion failure retains panel power and its cleanup owner");
	f->reset_error = 0;
	check(!display_panel_unprepare(panel) && !f->supply_on && !panel->cleanup_pending,
	      "retry asserts reset before releasing the retained supply");
	for (unsigned int index = ARRAY_SIZE(f->followers); index; index--) {
		unsigned int i = index - 1;
		struct cleanup_follower *follower = &f->followers[i];
		char path[24];

		snprintf(path, sizeof(path), "/follower%u", i);
		f->follower_dev[i].of = (of_node) {
			.fdt = &f->tree, .node = fdt_path_offset(f->tree, path),
		};
		follower->follower = (display_panel_follower) {
			.dev = &f->follower_dev[i], .ops = &follower_ops, .private = follower,
		};
		r = display_panel_follower_register(&follower->follower);
		if (r) {
			check(false, "register the native follower notification fixture");
			return;
		}
	}
	check(!display_panel_prepare(panel) && f->followers[0].starts == 1 &&
		f->followers[1].starts == 1,
	      "successful prepare acquires both follower stages once");
	f->followers[1].stop_error = EIO;
	check(!display_panel_unprepare(panel) && !panel->cleanup_pending &&
		!f->followers[0].follower.active && f->followers[1].follower.active &&
		!f->supply_on &&
		f->followers[1].follower.cleanup_error == EIO,
	      "a follower notification error retains its owner while LCD power still turns off");
	f->followers[1].stop_error = 0;
	check(!display_panel_follower_unregister(&f->followers[1].follower) &&
		!f->supply_on && !panel->cleanup_pending &&
		f->followers[0].stops == 1 && f->followers[1].stops == 2,
	      "follower cleanup retries skip the already retired supplier stage");
	f->followers[0].start_error = ENOENT;
	check(!display_panel_prepare(panel) && panel->prepared && f->supply_on &&
		!panel->cleanup_pending && f->followers[0].follower.prepare_error == ENOENT,
	      "a missing follower firmware notification does not veto LCD preparation");
	check(!display_panel_enable(panel) && panel->enabled,
	      "LCD enable succeeds after a follower prepare notification error");
	check(!display_panel_disable(panel) && !display_panel_unprepare(panel) &&
		!f->supply_on && !f->followers[0].follower.active,
	      "LCD teardown still notifies a follower whose prepare callback failed");
	f->followers[0].start_error = 0;
	f->followers[1].start_error = EIO;
	check(!display_panel_prepare(panel) &&
		!display_panel_follower_register(&f->followers[1].follower) &&
		f->followers[1].follower.panel == panel &&
		f->followers[1].follower.prepare_error == EIO && panel->prepared && f->supply_on,
	      "late follower attachment reports its error without unwinding the active LCD");
	f->followers[1].stop_error = EREMOTEIO;
	check(display_panel_follower_unregister(&f->followers[1].follower) == EREMOTEIO &&
		f->followers[1].follower.registered && f->followers[1].follower.active,
	      "failed follower removal retains its registry and cleanup owner");
	check(!display_panel_unprepare(panel) && !panel->prepared && !f->supply_on &&
		!panel->cleanup_pending && f->followers[1].follower.registered &&
		f->followers[1].follower.cleanup_error == EREMOTEIO,
	      "a pending follower removal cannot prevent LCD reset and power cleanup");
	f->followers[1].stop_error = 0;
	check(!display_panel_follower_unregister(&f->followers[1].follower) &&
		!display_panel_follower_unregister(&f->followers[0].follower) && !panel->followers,
	      "follower removal retries retire notification owners without touching LCD power");
}

static int fixture_cleanup(struct cleanup_fixture *f)
{
	nt36532 *p = &f->panel;
	int r;

	f->supply_error = f->reset_error = f->command_error = f->off_error = f->pps_error = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->followers); i++)
		f->followers[i].start_error = f->followers[i].stop_error = 0;
	if (p->panel.registered) {
		r = display_panel_disable(&p->panel);
		if (!r)
			r = display_panel_unprepare(&p->panel);
		if (r)
			return r;
		for (unsigned int i = 0; i < ARRAY_SIZE(f->followers); i++)
			if (f->followers[i].follower.registered) {
				r = display_panel_follower_unregister(&f->followers[i].follower);
				if (r)
					return r;
			}
		r = display_panel_unregister(&p->panel);
		if (r)
			return r;
	}
	for (unsigned int i = ARRAY_SIZE(f->hosts); i; i--) {
		if (p->dsi[i - 1].host)
			display_mipi_dsi_detach(&p->dsi[i - 1]);
		if (f->hosts[i - 1].registered) {
			r = display_mipi_dsi_host_unregister(&f->hosts[i - 1]);
			if (r)
				return r;
		}
	}
	if (p->reset_gpio) {
		if (p->reset_requested)
			gpiod_free(p->reset_gpio);
		gpiod_put(p->reset_gpio);
		p->reset_gpio = NULL;
	}
	if (f->gpio.registered) {
		r = gpiochip_remove(&f->gpio);
		if (r)
			return r;
	}
	if (p->vddi) {
		r = regulator_put_checked(p->vddi);
		if (r)
			return r;
		p->vddi = NULL;
	}
	return f->supply ? regulator_unregister(f->supply) : 0;
}

static int nt36532_cleanup_selftest(void)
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
	if (!r)
		cleanup_cases(f);
	else
		log_error("NT36532 fixture setup returned %s", strerror(r));
	cleanup = fixture_cleanup(f);
	if (cleanup) {
		retained = f;
		return cleanup;
	}
	free(f);
	log_info("NT36532 cleanup self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(nt36532_cleanup, "nt36532-cleanup",
			 "NT36532 power and panel cleanup ownership", nt36532_cleanup_selftest,
			 SELFTEST_DEFAULT);
