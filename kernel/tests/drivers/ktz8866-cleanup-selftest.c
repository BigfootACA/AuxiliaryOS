// SPDX-License-Identifier: GPL-2.0-only
#define TAG "ktz8866-cleanup-test"
#include "../../drivers/interaction/display/backlight/ktz8866-private.h"
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include <kernel/task/signal.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>

struct bias_state {
	unsigned int enables, disables;
	int error;
	bool enabled;
};

struct cleanup_fixture {
	ktz8866_data chips[2];
	i2c_client clients[2];
	i2c_adapter adapter;
	device bus_dev, gpio_dev, supply_dev[4], consumer;
	regulator_desc descs[4];
	struct regulator_dev *supplies[4];
	char supply_names[4][32];
	struct bias_state bias[4];
	gpio_chip gpio;
	backlight_device *consumer_backlight;
	uint8_t regs[2][256], positions[2];
	unsigned int transfers, gpio_offs;
	int transfer_error[2], gpio_error;
	bool gpio_value, gpio_output;
	fdt tree;
	uint32_t storage[1024];
};

static struct cleanup_fixture *retained;
static unsigned int passed, failed;

static int fixture_init(struct cleanup_fixture *f);
static int fixture_cleanup(struct cleanup_fixture *f);

struct cleanup_lock_gate {
	completion entered, release;
	ktz8866_cleanup_test_point point;
};

struct cleanup_call {
	ktz8866_data *chip;
	completion done;
	int result;
};

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static void cleanup_lock_hook(void *context, ktz8866_cleanup_test_point point)
{
	struct cleanup_lock_gate *gate = context;

	if (point != gate->point)
		return;
	complete_all(&gate->entered);
	(void)wait_for_completion_uninterruptible(&gate->release);
}

static int cleanup_worker(void *context)
{
	struct cleanup_call *call = context;
	task *current = task_current();

	call->result = ktz8866_cleanup(call->chip);
	if (current && current->signals)
		current->signals->pending = 0;
	complete_all(&call->done);
	return 0;
}

static void interrupted_cleanup_case(ktz8866_cleanup_test_point point, const char *description)
{
	struct cleanup_fixture *f = zalloc(sizeof(*f));
	struct cleanup_lock_gate gate = {.point = point};
	struct cleanup_call call = {0};
	task *worker = NULL;
	backlight_device *target = NULL;
	int r, cleanup;
	bool started = false, entered = false, locked = false, signaled = false;

	if (!f) {
		check(false, description);
		return;
	}
	completion_init(&gate.entered, "ktz-cleanup-lock-entered");
	completion_init(&gate.release, "ktz-cleanup-lock-release");
	completion_init(&call.done, "ktz-cleanup-worker-done");
	r = fixture_init(f);
	if (r) {
		check(false, "set up the isolated KTZ8866 interrupted-cleanup fixture");
		goto out;
	}
	call.chip = &f->chips[0];
	f->transfer_error[0] = EIO;
	worker = task_create_kernel_ex("ktz-cleanup-worker", cleanup_worker, &call,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker || !(worker->signals = signal_state_new())) {
		check(false, "create a signalable KTZ8866 cleanup worker");
		goto out;
	}
	ktz8866_test_set_cleanup_hook(cleanup_lock_hook, &gate);
	if (task_start(worker)) {
		check(false, "start the KTZ8866 cleanup worker");
		goto out;
	}
	started = true;
	entered = !selftest_wait_completion(&gate.entered);
	if (entered)
		locked = !ktz8866_test_lock_registry();
	if (locked)
		signaled = !signal_send(worker, SIGUSR1, SI_KERNEL, 0);
	check(entered && locked && signaled,
	      "inject SIGUSR1 while a helper holds the KTZ8866 registry mutex after unregister");
	complete_all(&gate.release);
	int blocked_result = locked ? wait_for_completion_timeout(&call.done, 50) : EINVAL;
	if (locked)
		ktz8866_test_unlock_registry();
	if (started) {
		(void)selftest_wait_completion(&call.done);
		(void)task_join(worker, NULL);
		started = false;
		worker = NULL;
	}
	ktz8866_test_set_cleanup_hook(NULL, NULL);
	errno = 0;
	target = backlight_get_by_phandle(&f->consumer, "backlight");
	check(entered && locked && signaled && blocked_result == ETIMEDOUT && call.result == EIO &&
		f->chips[0].listed && f->chips[0].backlight_registered &&
		f->chips[0].backlight.registered && !f->chips[0].retiring &&
		!f->chips[0].quiesced && target == &f->chips[0].backlight,
	      description);
	if (target)
		(void)backlight_put(target);
out:
	complete_all(&gate.release);
	ktz8866_test_set_cleanup_hook(NULL, NULL);
	if (started && worker)
		(void)task_join(worker, NULL);
	else if (worker)
		task_free(worker);
	f->transfer_error[0] = 0;
	cleanup = fixture_cleanup(f);
	if (cleanup) {
		retained = f;
		check(false, "clean up the interrupted KTZ8866 fixture");
		return;
	}
	free(f);
}

static int bias_enable(regulator_dev *rdev)
{
	struct bias_state *state = regulator_get_drvdata(rdev);

	state->enables++;
	state->enabled = true;
	return 0;
}

static int bias_disable(regulator_dev *rdev)
{
	struct bias_state *state = regulator_get_drvdata(rdev);

	state->disables++;
	if (state->error)
		return state->error;
	state->enabled = false;
	return 0;
}

static int bias_enabled(regulator_dev *rdev)
{
	struct bias_state *state = regulator_get_drvdata(rdev);

	return state->enabled;
}

static const regulator_ops bias_ops = {
	.enable = bias_enable, .disable = bias_disable, .is_enabled = bias_enabled,
};

static int hwen_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	if (!value) {
		f->gpio_offs++;
		if (f->gpio_error)
			return f->gpio_error;
	}
	f->gpio_output = true;
	f->gpio_value = value;
	return 0;
}

static int hwen_get(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	return f->gpio_value;
}

static int hwen_input(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	f->gpio_output = false;
	return 0;
}

static int hwen_direction(gpio_chip *chip, unsigned int offset)
{
	struct cleanup_fixture *f = gpiochip_get_data(chip);

	(void)offset;
	return f->gpio_output ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static const gpio_ops hwen_ops = {
	.get_direction = hwen_direction, .direction_input = hwen_input,
	.direction_output = hwen_set, .get = hwen_get, .set = hwen_set,
};

static int memory_transfer(i2c_adapter *adapter, i2c_msg *messages, int count, int *done)
{
	struct cleanup_fixture *f = adapter->algo_data;

	f->transfers++;
	*done = 0;
	for (int i = 0; i < count; i++) {
		i2c_msg *m = &messages[i];
		unsigned int chip;

		if (m->addr < 0x10 || m->addr > 0x11)
			return ENXIO;
		chip = m->addr - 0x10;
		if (f->transfer_error[chip])
			return f->transfer_error[chip];
		if (m->flags & I2C_M_RD) {
			for (unsigned int j = 0; j < m->len; j++)
				m->buf[j] = f->regs[chip][f->positions[chip]++];
		} else if (m->len) {
			f->positions[chip] = m->buf[0];
			for (unsigned int j = 1; j < m->len; j++)
				f->regs[chip][f->positions[chip]++] = m->buf[j];
		}
	}
	*done = count;
	return 0;
}

static uint32_t memory_functions(i2c_adapter *adapter)
{
	(void)adapter;
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA;
}

static const i2c_algorithm memory_ops = {
	.master_xfer = memory_transfer, .functionality = memory_functions,
};

static int fixture_init(struct cleanup_fixture *f)
{
	ktz8866_data *primary = &f->chips[0];
	int node, r;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)) ||
	    fdt_add_subnode(f->tree, 0, "primary") < 0 ||
	    fdt_add_subnode(f->tree, 0, "follower") < 0 ||
	    fdt_add_subnode(f->tree, 0, "consumer") < 0)
		return EIO;
	node = of_path_offset(f->tree, "/primary");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "phandle", 1))
		return EIO;
	node = of_path_offset(f->tree, "/consumer");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "backlight", 1))
		return EIO;
	f->consumer.of = (of_node) {
		.fdt = &f->tree, .node = of_path_offset(f->tree, "/consumer"),
	};
	f->adapter = (i2c_adapter) {
		.nr = -1, .algo = &memory_ops, .algo_data = f, .dev = &f->bus_dev,
	};
	strlcpy(f->adapter.name, "ktz8866-cleanup-i2c", sizeof(f->adapter.name));
	r = i2c_add_adapter(&f->adapter);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->chips); i++) {
		ktz8866_data *ktz = &f->chips[i];
		i2c_client *client = &f->clients[i];

		client->adapter = &f->adapter;
		client->addr = 0x10 + i;
		client->of_node = (of_node) {
			.fdt = &f->tree,
			.node = of_path_offset(f->tree, i ? "/follower" : "/primary"),
		};
		snprintf(client->name, sizeof(client->name), "ktz8866-cleanup-client%u", i);
		r = i2c_register_client(client);
		if (r)
			return r;
		ktz->client = client;
		ktz->dev.of = client->of_node;
		ktz->configured = true;
		ktz->follower_mode = i;
		f->regs[i][0x08] = 0x3f;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(f->supplies); i++) {
		regulator_config config = { .dev = &f->supply_dev[i], .driver_data = &f->bias[i] };
		ktz8866_data *ktz = &f->chips[i / 2];
		regulator **supply = i & 1 ? &ktz->vddneg : &ktz->vddpos;

		snprintf(f->supply_names[i], sizeof(f->supply_names[i]),
			 "ktz8866-cleanup-supply%u", i);
		f->descs[i] = (regulator_desc) {
			.name = f->supply_names[i], .ops = &bias_ops, .fixed_uV = 5800000,
		};
		f->supplies[i] = regulator_register(&f->descs[i], &config);
		if (!f->supplies[i])
			return errno ?: EIO;
		*supply = regulator_get(NULL, f->descs[i].name);
		if (!*supply)
			return errno ?: EIO;
		r = regulator_enable(*supply);
		if (r)
			return r;
		if (i & 1)
			ktz->vddneg_enabled = true;
		else
			ktz->vddpos_enabled = true;
	}
	f->gpio = (gpio_chip) {
		.label = "ktz8866-cleanup-hwen", .dev = &f->gpio_dev, .ops = &hwen_ops,
		.driver_data = f, .ngpio = 1, .base = -1,
	};
	r = gpiochip_add(&f->gpio);
	if (r)
		return r;
	primary->enable_gpio = gpio_to_desc(&f->gpio, 0, GPIO_ACTIVE_HIGH);
	if (!primary->enable_gpio)
		return errno ?: EIO;
	r = gpiod_request(primary->enable_gpio, "ktz8866-cleanup-hwen");
	if (r)
		return r;
	primary->gpio_requested = primary->hw_enabled = true;
	r = gpiod_direction_output(primary->enable_gpio, true);
	if (r)
		return r;
	r = ktz8866_publish(&f->chips[1]);
	if (r)
		return r;
	primary->has_follower = true;
	primary->follower_node = f->clients[1].of_node;
	r = ktz8866_publish(primary);
	if (r)
		return r;
	primary->backlight = (backlight_device) {
		.name = "ktz8866-cleanup-backlight", .dev = &primary->dev,
		.ops = &ktz_backlight_ops, .private = primary,
		.brightness = 1500, .max_brightness = 2047,
	};
	r = backlight_device_register(&primary->backlight);
	if (!r)
		primary->backlight_registered = true;
	return r;
}

static void cleanup_cases(struct cleanup_fixture *f)
{
	ktz8866_data *p = &f->chips[0], *follower = &f->chips[1];
	backlight_device *target;
	unsigned int transfers;
	int r;

	check(p->listed && follower->listed && p->follower == follower && follower->users == 1,
	      "publishing the primary pins its native follower until complete retirement");
	f->consumer_backlight = backlight_get_by_phandle(&f->consumer, "backlight");
	r = f->consumer_backlight ? backlight_enable(f->consumer_backlight) : EIO;
	check(!r && f->regs[0][0x04] == 4 && f->regs[0][0x05] == 187 &&
		f->regs[1][0x04] == 4 && f->regs[1][0x05] == 187 &&
		(f->regs[0][0x08] & BIT(6)) && (f->regs[1][0x08] & BIT(6)),
	      "the real backlight callback programs matching brightness over native SMBus");
	check(ktz8866_cleanup(follower) == EBUSY && follower->listed && follower->vddneg_enabled,
	      "a primary follower lease blocks premature follower supply removal");
	transfers = f->transfers;
	check(ktz8866_cleanup(p) == EBUSY && p->listed && p->backlight_registered &&
		p->backlight.registered && p->vddpos_enabled && f->transfers == transfers,
	      "an active panel consumer rejects removal before unlink or hardware writes");
	if (f->consumer_backlight) {
		r = backlight_disable(f->consumer_backlight);
		check(!r, "disable the backlight before testing a stop-write failure");
		r = backlight_put(f->consumer_backlight);
		if (r) {
			check(false, "release the native backlight consumer");
			return;
		}
		f->consumer_backlight = NULL;
	}
	f->transfer_error[0] = EIO;
	check(ktz8866_cleanup(p) == EIO && p->listed && p->backlight_registered &&
		p->backlight.registered && p->hw_enabled && p->vddpos_enabled &&
		p->vddneg_enabled && p->vddpos && p->vddneg && follower->users == 1,
	      "an SMBus stop failure retains the registry, backlight and power owners");
	target = backlight_get_by_phandle(&f->consumer, "backlight");
	check(target == &p->backlight,
	      "a failed stop keeps the existing backlight target discoverable");
	if (target)
		(void)backlight_put(target);
	f->transfer_error[0] = 0;
	f->gpio_error = EREMOTEIO;
	check(ktz8866_cleanup(p) == EREMOTEIO && p->listed && !p->backlight_registered &&
		p->quiesced && p->hw_enabled && p->gpio_requested && f->gpio_value &&
		p->vddneg_enabled && p->vddpos_enabled,
	      "HWEN failure retains its descriptor and both bias supply references");
	f->gpio_error = 0;
	f->bias[1].error = EREMOTEIO;
	transfers = f->transfers;
	check(ktz8866_cleanup(p) == EREMOTEIO && p->listed && !p->hw_enabled &&
		p->gpio_requested && p->vddneg_enabled && p->vddpos_enabled &&
		p->vddneg && p->vddpos && f->transfers == transfers,
	      "negative bias failure keeps handles and skips SMBus after HWEN has stopped");
	check(ktz8866_cleanup(follower) == EBUSY && follower->users == 1 && follower->listed,
	      "partial primary teardown continues to pin the follower");
	f->bias[1].error = 0;
	f->bias[0].error = EIO;
	check(ktz8866_cleanup(p) == EIO && p->listed && !p->vddneg_enabled &&
		p->vddpos_enabled && p->vddneg && p->vddpos && f->bias[1].disables == 2 &&
		f->gpio_offs == 2 && f->transfers == transfers,
	      "positive bias failure preserves the completed negative and HWEN cleanup stages");
	f->bias[0].error = 0;
	check(!ktz8866_cleanup(p) && !p->listed && !p->vddneg && !p->vddpos &&
		!p->enable_gpio && !p->follower && !follower->users && follower->listed &&
		f->bias[1].disables == 2 && f->bias[0].disables == 2 && f->gpio_offs == 2,
	      "the last retry unlinks the primary only after releasing each owned stage once");
	errno = 0;
	target = backlight_get_by_phandle(&f->consumer, "backlight");
	check(!target && errno == EPROBE_DEFER,
	      "a retired primary no longer publishes a backlight consumer target");
	if (target)
		(void)backlight_put(target);
	f->bias[3].error = EIO;
	check(ktz8866_cleanup(follower) == EIO && follower->listed && follower->vddneg_enabled &&
		follower->vddpos_enabled && follower->vddneg && follower->vddpos,
	      "a follower supply failure retains its independent cleanup owner");
	f->bias[3].error = 0;
	check(!ktz8866_cleanup(follower) && !follower->listed && !follower->vddneg &&
		!follower->vddpos && !f->bias[2].enabled && !f->bias[3].enabled,
	      "follower retry releases its bias suppliers after the primary lease retires");
}

static int fixture_cleanup(struct cleanup_fixture *f)
{
	int r;

	f->gpio_error = f->transfer_error[0] = f->transfer_error[1] = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->bias); i++)
		f->bias[i].error = 0;
	if (f->consumer_backlight) {
		r = backlight_put(f->consumer_backlight);
		if (r)
			return r;
		f->consumer_backlight = NULL;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(f->chips); i++) {
		r = ktz8866_cleanup(&f->chips[i]);
		if (r)
			return r;
	}
	if (f->gpio.registered) {
		r = gpiochip_remove(&f->gpio);
		if (r)
			return r;
	}
	for (unsigned int i = ARRAY_SIZE(f->supplies); i; i--)
		if (f->supplies[i - 1]) {
			r = regulator_unregister(f->supplies[i - 1]);
			if (r)
				return r;
			f->supplies[i - 1] = NULL;
		}
	for (unsigned int i = ARRAY_SIZE(f->clients); i; i--)
		if (f->clients[i - 1].registered) {
			r = i2c_unregister_client(&f->clients[i - 1]);
			if (r)
				return r;
		}
	return f->adapter.registered ? i2c_del_adapter(&f->adapter) : 0;
}

static int ktz8866_cleanup_selftest(void)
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
		log_error("KTZ8866 fixture setup returned %s", strerror(r));
	cleanup = fixture_cleanup(f);
	if (cleanup) {
		retained = f;
		return cleanup;
	}
	free(f);
	if (!r) {
		interrupted_cleanup_case(KTZ8866_CLEANUP_TEST_QUIESCE,
			"a signaled quiesce-lock wait restores the unregistered backlight");
		interrupted_cleanup_case(KTZ8866_CLEANUP_TEST_RESTORE,
			"a signaled restore-lock wait clears retiring after republishing");
	}
	log_info("KTZ8866 cleanup self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(ktz8866_cleanup, "ktz8866-cleanup", "KTZ8866 checked supplier ownership",
			 ktz8866_cleanup_selftest, SELFTEST_DEFAULT);
