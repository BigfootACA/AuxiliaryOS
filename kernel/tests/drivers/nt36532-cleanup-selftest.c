// SPDX-License-Identifier: GPL-2.0-only
#define TAG "nt36532-cleanup-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include "../../drivers/interaction/display/panel/nt36532-private.h"
#include <kernel/task/signal.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdio.h>

struct cleanup_follower {
	display_panel_follower follower;
	display_panel_follower *start_register;
	completion entered, release;
	unsigned int starts, stops;
	int start_error, stop_error, start_register_error;
	bool hold_start;
};

struct follower_call;

struct cleanup_fixture {
	nt36532 panel;
	device dev, hosts_dev[2], follower_dev[2];
	display_mipi_dsi_host hosts[2];
	regulator_desc supply_desc;
	regulator_dev *supply;
	gpio_chip gpio;
	struct cleanup_follower followers[2];
	struct cleanup_follower downstream, fanout[3];
	struct cleanup_follower nested, blocked;
	struct follower_call *late_replay_call;
	device downstream_dev, fanout_dev[3], nested_dev, blocked_dev;
	of_node downstream_panel;
	fdt tree;
	uint32_t storage[1024];
	unsigned int enables, disables, writes;
	int supply_error, reset_error, command_error, off_error, pps_error;
	bool supply_on, reset_value, reset_output, late_replay_stuck;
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
	if (f->hold_start) {
		complete(&f->entered);
		(void)wait_for_completion_uninterruptible(&f->release);
	}
	if (f->start_register && !f->start_register->registered)
		f->start_register_error = display_panel_follower_register(f->start_register);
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

struct follower_call {
	display_panel_follower *follower;
	display_panel *owner;
	of_node panel;
	completion started, done;
	bool unregister;
	bool register_follower;
	int result;
};

static int follower_call_task(void *argument)
{
	struct follower_call *call = argument;

	complete(&call->started);
	if (call->unregister)
		call->result = display_panel_follower_unregister(call->follower);
	else if (call->register_follower)
		call->result = display_panel_follower_register(call->follower);
	else if (call->owner)
		call->result = display_panel_prepare(call->owner);
	else
		call->result = display_panel_follower_notify_prepared(&call->panel);
	complete(&call->done);
	return 0;
}

struct panel_lock_call {
	display_panel *panel;
	completion entered, release;
	int result;
};

static int panel_lock_task(void *argument)
{
	struct panel_lock_call *call = argument;

	call->result = mutex_lock(&call->panel->lock);
	complete(&call->entered);
	if (!call->result) {
		(void)wait_for_completion_uninterruptible(&call->release);
		mutex_unlock(&call->panel->lock);
	}
	return 0;
}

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
	int downstream = fdt_add_subnode(f->tree, 0, "downstream");
	if (downstream < 0 || fdt_setprop_u32(f->tree, downstream, "phandle", 2))
		return EIO;
	int downstream_follower = fdt_add_subnode(f->tree, 0, "follower-downstream");
	if (downstream_follower < 0 ||
	    fdt_setprop_u32(f->tree, downstream_follower, "panel", 2))
		return EIO;
	int nested_follower = fdt_add_subnode(f->tree, 0, "follower-nested");
	if (nested_follower < 0 || fdt_setprop_u32(f->tree, nested_follower, "panel", 2))
		return EIO;
	int blocked_follower = fdt_add_subnode(f->tree, 0, "follower-blocked");
	if (blocked_follower < 0 || fdt_setprop_u32(f->tree, blocked_follower, "panel", 2))
		return EIO;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->fanout); i++) {
		char name[24];
		int node;

		snprintf(name, sizeof(name), "follower-fanout%u", i);
		node = fdt_add_subnode(f->tree, 0, name);
		if (node < 0 || fdt_setprop_u32(f->tree, node, "panel", 2))
			return EIO;
	}
	f->dev.of = (of_node) { .fdt = &f->tree, .node = 0 };
	if (of_find_node_by_phandle(&f->dev.of, 2, &f->downstream_panel))
		return EIO;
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
			.fdt = &f->tree, .node = of_path_offset(f->tree, path),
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
		!f->followers[0].follower.prepared && f->followers[1].follower.prepared &&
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
		!f->supply_on && !f->followers[0].follower.prepared,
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
		f->followers[1].follower.registered && f->followers[1].follower.prepared,
	      "failed follower removal retains its registry and cleanup owner");
	check(!display_panel_unprepare(panel) && !panel->prepared && !f->supply_on &&
		!panel->cleanup_pending && f->followers[1].follower.registered &&
		f->followers[1].follower.cleanup_error == EREMOTEIO,
	      "a pending follower removal cannot prevent LCD reset and power cleanup");
	f->followers[1].stop_error = 0;
	check(!display_panel_follower_unregister(&f->followers[1].follower) &&
		!display_panel_follower_unregister(&f->followers[0].follower) && !panel->followers,
	      "follower removal retries retire notification owners without touching LCD power");
	{
		struct cleanup_follower *fc = &f->followers[0];
		struct follower_call prepare = {.owner = panel};
		struct follower_call remove = {
			.follower = &fc->follower, .unregister = true,
		};
		unsigned int starts = fc->starts, stops = fc->stops;
		task *prepare_task = NULL, *remove_task = NULL;
		bool prepare_started = false, remove_started = false;

		completion_init(&fc->entered, "follower-prepare-entered");
		completion_init(&fc->release, "follower-prepare-release");
		fc->hold_start = true;
		fc->follower = (display_panel_follower) {
			.dev = &f->follower_dev[0], .ops = &follower_ops, .private = fc,
		};
		check(!display_panel_follower_register(&fc->follower),
		      "register a follower for concurrent prepare and unregister");
		completion_init(&prepare.started, "follower-prepare-started");
		completion_init(&prepare.done, "follower-prepare-done");
		prepare_task = task_create_kernel_ex("follower-prepare", follower_call_task,
						     &prepare, TASK_PRIORITY_DEFAULT, false);
		if (prepare_task) {
			if (!task_start(prepare_task))
				prepare_started = true;
			else {
				task_free(prepare_task);
				prepare_task = NULL;
			}
		}
		bool entered = prepare_started &&
			!selftest_wait_completion(&prepare.started) &&
			!selftest_wait_completion(&fc->entered);
		bool stayed = false;
		if (entered) {
			completion_init(&remove.started, "follower-remove-started");
			completion_init(&remove.done, "follower-remove-done");
			remove_task = task_create_kernel_ex("follower-remove", follower_call_task,
							    &remove, TASK_PRIORITY_DEFAULT, false);
			if (remove_task) {
				if (!task_start(remove_task))
					remove_started = true;
				else {
					task_free(remove_task);
					remove_task = NULL;
				}
			}
			if (remove_started)
				stayed = !selftest_wait_completion(&remove.started) &&
					wait_for_completion_timeout(&remove.done, 20) == ETIMEDOUT;
		}
		complete_all(&fc->release);
		int prepare_join = prepare_started ? task_join(prepare_task, NULL) : EIO;
		int remove_join = remove_started ? task_join(remove_task, NULL) : EIO;
		check(entered && stayed && !prepare_join && !remove_join &&
			!prepare.result && !remove.result && !fc->follower.registered &&
			fc->starts == starts + 1 && fc->stops == stops + 1 && panel->prepared,
		      "unregister waits for a concurrent prepare callback and pairs its unprepare");
		fc->hold_start = false;
		check(!display_panel_unprepare(panel),
		      "tear down the panel after concurrent prepare and unregister");
	}
	{
		struct cleanup_follower *fc = &f->followers[0];
		struct follower_call prepare = {.owner = panel};
		unsigned int starts = fc->starts, stops = fc->stops;
		task *prepare_task = NULL;
		bool prepare_started = false;
		int r = EIO;

		completion_init(&fc->entered, "follower-wait-entered");
		completion_init(&fc->release, "follower-wait-release");
		fc->hold_start = true;
		fc->follower = (display_panel_follower) {
			.dev = &f->follower_dev[0], .ops = &follower_ops, .private = fc,
		};
		check(!display_panel_follower_register(&fc->follower),
		      "register a follower for the interrupted drain test");
		completion_init(&prepare.started, "follower-wait-started");
		completion_init(&prepare.done, "follower-wait-done");
		prepare_task = task_create_kernel_ex("follower-wait-prepare", follower_call_task,
						     &prepare, TASK_PRIORITY_DEFAULT, false);
		if (prepare_task) {
			if (!task_start(prepare_task))
				prepare_started = true;
			else {
				task_free(prepare_task);
				prepare_task = NULL;
			}
		}
		bool entered = prepare_started &&
			!selftest_wait_completion(&prepare.started) &&
			!selftest_wait_completion(&fc->entered);
		task *current = task_current();
		signal_state *saved = current ? current->signals : NULL;
		signal_state *signals = entered ? signal_state_new() : NULL;
		if (signals) {
			signals->pending = sigmask(SIGUSR1);
			current->signals = signals;
			r = display_panel_follower_unregister(&fc->follower);
			current->signals = saved;
			signal_state_free(signals);
		}
		check(entered && r == EINTR && fc->follower.registered &&
			!fc->follower.removing && fc->follower.prepared &&
			fc->follower.callbacks == 1,
		      "a failed callback wait clears removal state and leaves the follower retryable");
		complete_all(&fc->release);
		int prepare_join = prepare_started ? task_join(prepare_task, NULL) : EIO;
		check(!prepare_join && !prepare.result &&
			!display_panel_follower_unregister(&fc->follower) &&
			fc->starts == starts + 1 && fc->stops == stops + 1,
		      "retry unregister succeeds after the interrupted drain");
		fc->hold_start = false;
	}
	{
		struct cleanup_follower *fc = &f->followers[0];
		struct panel_lock_call lock = {.panel = panel};
		unsigned int starts = fc->starts, stops = fc->stops;
		task *lock_task = NULL;
		bool lock_started = false;
		int r = EIO;

		fc->follower = (display_panel_follower) {
			.dev = &f->follower_dev[0], .ops = &follower_ops, .private = fc,
		};
		check(panel->prepared && !display_panel_follower_register(&fc->follower) &&
			fc->follower.prepared && fc->starts == starts + 1,
		      "a follower registered after prepare owns that prepare callback");
		completion_init(&lock.entered, "panel-lock-entered");
		completion_init(&lock.release, "panel-lock-release");
		lock_task = task_create_kernel_ex("panel-lock-holder", panel_lock_task,
						  &lock, TASK_PRIORITY_DEFAULT, false);
		if (lock_task) {
			if (!task_start(lock_task))
				lock_started = true;
			else {
				task_free(lock_task);
				lock_task = NULL;
			}
		}
		bool entered = lock_started &&
			!selftest_wait_completion(&lock.entered) && !lock.result;
		task *current = task_current();
		signal_state *saved = current ? current->signals : NULL;
		signal_state *signals = entered ? signal_state_new() : NULL;
		if (signals) {
			signals->pending = sigmask(SIGUSR1);
			current->signals = signals;
			r = display_panel_follower_unregister(&fc->follower);
			current->signals = saved;
			signal_state_free(signals);
		}
		check(entered && r == EINTR && fc->follower.registered &&
			!fc->follower.removing && fc->follower.prepared &&
			panel->followers == &fc->follower && fc->stops == stops,
		      "a failed panel lock clears removal state without unlinking the follower");
		complete_all(&lock.release);
		int lock_join = lock_started ? task_join(lock_task, NULL) : EIO;
		check(!lock_join && !display_panel_follower_unregister(&fc->follower) &&
			fc->stops == stops + 1 && !panel->followers,
		      "unregister retries after the panel lock becomes available");
		check(!display_panel_unprepare(panel),
		      "tear down the panel after the lock failure test");
	}
	f->downstream_dev.of = (of_node) {
		.fdt = &f->tree, .node = of_path_offset(f->tree, "/follower-downstream"),
	};
	f->downstream.follower = (display_panel_follower) {
		.dev = &f->downstream_dev, .ops = &follower_ops, .private = &f->downstream,
	};
	f->nested_dev.of = (of_node) {
		.fdt = &f->tree, .node = of_path_offset(f->tree, "/follower-nested"),
	};
	f->nested.follower = (display_panel_follower) {
		.dev = &f->nested_dev, .ops = &follower_ops, .private = &f->nested,
	};
	f->blocked_dev.of = (of_node) {
		.fdt = &f->tree, .node = of_path_offset(f->tree, "/follower-blocked"),
	};
	f->blocked.follower = (display_panel_follower) {
		.dev = &f->blocked_dev, .ops = &follower_ops, .private = &f->blocked,
	};
	completion_init(&f->blocked.entered, "follower-blocked-entered");
	completion_init(&f->blocked.release, "follower-blocked-release");
	for (unsigned int i = 0; i < ARRAY_SIZE(f->fanout); i++) {
		char path[24];

		snprintf(path, sizeof(path), "/follower-fanout%u", i);
		f->fanout_dev[i].of = (of_node) {
			.fdt = &f->tree, .node = of_path_offset(f->tree, path),
		};
		f->fanout[i].follower = (display_panel_follower) {
			.dev = &f->fanout_dev[i], .ops = &follower_ops, .private = &f->fanout[i],
		};
		if (display_panel_follower_register(&f->fanout[i].follower)) {
			check(false, "register a downstream fanout follower");
			return;
		}
	}
	if (display_panel_follower_register(&f->blocked.follower)) {
		check(false, "register the downstream follower notification fixture");
		return;
	}
	f->downstream.start_register = &f->nested.follower;
	check(!display_panel_follower_register(&f->downstream.follower) &&
		!f->downstream.follower.panel && !f->downstream.follower.prepared,
	      "register a follower for a downstream-only panel node");
	check(!display_panel_follower_notify_prepared(&f->downstream_panel) &&
		f->downstream.starts == 1 && f->downstream.follower.prepared &&
		!f->downstream.follower.panel && !f->downstream.start_register_error &&
		f->nested.follower.registered && f->nested.starts == 1 &&
		f->nested.follower.prepared,
	      "a downstream notification prepares a registration made during the callback outside the registry lock");
	check(!display_panel_follower_notify_prepared(&f->downstream_panel) &&
		f->downstream.starts == 1 && f->nested.starts == 1,
	      "a repeated downstream prepare does not restart the followers");
	check(f->nested.starts == 1 && f->nested.follower.prepared,
	      "a registration made during prepare stays prepared");
	check(!display_panel_follower_notify_unpreparing(&f->downstream_panel) &&
		f->downstream.stops == 1 && !f->downstream.follower.prepared,
	      "a downstream unprepare stops the active follower");
	check(!display_panel_follower_notify_unpreparing(&f->downstream_panel) &&
		f->downstream.stops == 1,
	      "a repeated downstream unprepare is idempotent");
	check(f->downstream.starts == 1 && f->blocked.starts == 1 &&
		f->fanout[0].starts == 1 && f->fanout[1].starts == 1 && f->fanout[2].starts == 1 &&
		f->nested.starts == 1 && !f->nested.follower.prepared,
	      "notify every matching follower without an allocation");
	check(f->downstream.stops == 1 && f->blocked.stops == 1 &&
		f->fanout[0].stops == 1 && f->fanout[1].stops == 1 && f->fanout[2].stops == 1 &&
		f->nested.stops == 1 && !f->nested.follower.prepared,
	      "unprepare every matching downstream follower");
	for (unsigned int i = 0; i < ARRAY_SIZE(f->fanout); i++)
		check(!display_panel_follower_unregister(&f->fanout[i].follower),
		      "remove a downstream fanout follower");
	check(!display_panel_follower_unregister(&f->blocked.follower),
	      "remove the notification fixture without an unmatched unprepare");
	check(f->blocked.stops == 1 && !f->blocked.follower.prepared,
	      "an already unprepared notification follower is not stopped twice");
	of_node other_panel = (of_node) {
		.fdt = &f->tree, .node = of_path_offset(f->tree, "/downstream"),
	};
	other_panel.node = of_path_offset(f->tree, "/follower0");
	check(!display_panel_follower_notify_prepared(&other_panel) &&
		f->downstream.starts == 1,
	      "a notification for another panel leaves the follower idle");
	check(!display_panel_follower_notify_prepared(&f->downstream_panel) &&
		f->downstream.starts == 2 &&
		!display_panel_follower_unregister(&f->downstream.follower) &&
		f->downstream.stops == 2 && !f->downstream.follower.registered,
	      "removing an active downstream follower releases its notification owner");
	f->downstream.start_register = NULL;
	f->downstream.start_register_error = 0;
	check(!display_panel_follower_unregister(&f->nested.follower),
	      "remove the follower registered from a notification callback");
	check(!display_panel_follower_notify_unpreparing(&f->downstream_panel),
	      "record the downstream panel's idle state before a late follower registers");
	unsigned int late_starts = f->nested.starts;
	unsigned int late_stops = f->nested.stops;
	unsigned int second_starts = f->blocked.starts;
	unsigned int second_stops = f->blocked.stops;
	check(!display_panel_follower_notify_prepared(&f->downstream_panel),
	      "prepare a downstream panel before registering its late follower");
	f->nested.start_register = &f->blocked.follower;
	struct follower_call *late=zalloc(sizeof(*late));
	if(!late){
		check(false,"allocate the late replay registration call");
		return;
	}
	f->late_replay_call=late;
	*late=(struct follower_call){
		.follower = &f->nested.follower, .register_follower = true,
	};
	completion_init(&late->started, "late-replay-register-started");
	completion_init(&late->done, "late-replay-register-done");
	task *late_task = task_create_kernel_ex("late-replay-register",
		follower_call_task, late, TASK_PRIORITY_DEFAULT, true);
	bool late_started = late_task && !task_start(late_task);
	if(!late_started&&late_task)task_free(late_task);
	check(late_started&&!selftest_wait_completion(&late->started),
	      "start the late replay registration worker");
	int late_wait = late_started ? wait_for_completion_timeout(&late->done, 1000) : EIO;
	if(late_wait==ETIMEDOUT){
		f->late_replay_stuck=true;
		check(false,"late replay callback registers a second follower without deadlock");
		return;
	}
	check(!late_wait&&!late->result &&
		f->nested.starts == late_starts + 1 && f->nested.follower.prepared,
	      "late replay prepares the callback follower exactly once");
	check(f->blocked.follower.registered && f->blocked.starts == second_starts + 1 &&
		f->blocked.follower.prepared,
	      "late replay drains a follower registered by its callback");
	check(!display_panel_follower_notify_unpreparing(&f->downstream_panel) &&
		f->nested.stops == late_stops + 1 && f->blocked.stops == second_stops + 1 &&
		!f->nested.follower.prepared && !f->blocked.follower.prepared,
	      "downstream unprepare pairs a follower registered after prepare");
	f->nested.start_register=NULL;
	check(!display_panel_follower_unregister(&f->nested.follower),
	      "remove the late downstream follower");
	check(!display_panel_follower_unregister(&f->blocked.follower),
	      "remove the follower drained from late replay");
	f->late_replay_call=NULL;
	free(late);

	unsigned int blocked_starts = f->blocked.starts;
	unsigned int blocked_stops = f->blocked.stops;
	check(!display_panel_follower_register(&f->blocked.follower),
	      "register a follower for the in-flight callback test");
	f->blocked.hold_start = true;
	struct follower_call notify = {
		.follower = &f->blocked.follower, .panel = f->downstream_panel,
	};
	struct follower_call remove = {
		.follower = &f->blocked.follower, .unregister = true,
	};
	completion_init(&notify.started, "follower-notify-started");
	completion_init(&notify.done, "follower-notify-done");
	completion_init(&remove.started, "follower-remove-started");
	completion_init(&remove.done, "follower-remove-done");
	task *notifier = task_create_kernel_ex("follower-notify", follower_call_task,
					       &notify, TASK_PRIORITY_DEFAULT, false);
	task *remover = NULL;
	bool notifier_started = false, remover_started = false;
	bool entered = false, stayed = false;
	if (notifier) {
		if (!task_start(notifier))
			notifier_started = true;
		else {
			task_free(notifier);
			notifier = NULL;
		}
	}
	if (notifier_started) {
		entered = !selftest_wait_completion(&notify.started) &&
			!selftest_wait_completion(&f->blocked.entered);
		if (entered) {
			remover = task_create_kernel_ex("follower-remove", follower_call_task,
						       &remove, TASK_PRIORITY_DEFAULT, false);
			if (remover) {
				if (!task_start(remover))
					remover_started = true;
				else {
					task_free(remover);
					remover = NULL;
				}
			}
			if (remover_started)
				stayed = !selftest_wait_completion(&remove.started) &&
					wait_for_completion_timeout(&remove.done, 20) == ETIMEDOUT;
		}
	}
	complete_all(&f->blocked.release);
	int notify_join = notifier_started ? task_join(notifier, NULL) : EIO;
	int remove_join = remover_started ? task_join(remover, NULL) : EIO;
	check(entered && stayed && !notify_join && !remove_join &&
		!notify.result && !remove.result && !f->blocked.follower.registered &&
		f->blocked.starts == blocked_starts + 1 && f->blocked.stops == blocked_stops + 1,
	      "unregister waits for an in-flight follower callback and then unpairs it");
	f->blocked.hold_start = false;
}

static int fixture_cleanup(struct cleanup_fixture *f)
{
	nt36532 *p = &f->panel;
	int r;

	if(f->late_replay_stuck)
		return EIO;

	f->supply_error = f->reset_error = f->command_error = f->off_error = f->pps_error = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->followers); i++)
		f->followers[i].start_error = f->followers[i].stop_error = 0;
	f->downstream.start_error = f->downstream.stop_error = 0;
	f->downstream.start_register = NULL;
	f->downstream.start_register_error = 0;
	f->nested.start_error = f->nested.stop_error = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->fanout); i++)
		f->fanout[i].start_error = f->fanout[i].stop_error = 0;
	f->blocked.start_error = f->blocked.stop_error = 0;
	f->blocked.hold_start = false;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->fanout); i++)
		if (f->fanout[i].follower.registered) {
			r = display_panel_follower_unregister(&f->fanout[i].follower);
			if (r)
				return r;
		}
	if (f->blocked.follower.registered) {
		r = display_panel_follower_unregister(&f->blocked.follower);
		if (r)
			return r;
	}
	if (f->nested.follower.registered) {
		r = display_panel_follower_unregister(&f->nested.follower);
		if (r)
			return r;
	}
	if (f->downstream.follower.registered) {
		r = display_panel_follower_unregister(&f->downstream.follower);
		if (r)
			return r;
	}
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
