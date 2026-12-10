/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The small guest runner is a test client of /kernel/virt.  It deliberately
 * uses the same owner FD, SHM and eventfd methods as vmmgrd; there is no
 * private device or ioctl path for the fixture to hide behind.
 */
#include "ipcbus.h"
#include <aux/ipcbus-virt.h>
#include <aux/virt-guest.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ipcbus.h>

#define VIRT_PATH "/kernel/virt"
#define VIRT_STAGE_SIZE 65536U
#define VIRT_DEFAULT_NAME "virt-vmm"
#define VIRT_SERIAL_ADDRESS UINT64_C(0x09000000)
#define VIRT_DOORBELL_ADDRESS UINT64_C(0x09000008)

extern char vmm_guest_start[], vmm_guest_end[];
extern char vmm_tiny_guest_start[], vmm_tiny_guest_end[];

typedef struct virt_platform {
	uint64_t generation;
	uint64_t max_vcpus;
	uint64_t min_ipa_bits;
	uint64_t max_ipa_bits;
	uint64_t max_budget_us;
	uint64_t max_memory_size;
	uint64_t ram_base_min;
	uint64_t ram_base_max;
	uint64_t ram_base_default;
	uint64_t dtb_capacity;
	uint64_t spi_first;
	bool proxy;
} virt_platform;

typedef struct virt_cpu {
	int submit;
	int complete;
	ipcbus_shm_ref run_ref;
	aux_virt_run_page *page;
} virt_cpu;

typedef struct virt_runner {
	int bus;
	int owner;
	int stage;
	void *stage_address;
	char path[128];
	virt_platform platform;
	virt_cpu cpu;
	uint64_t memory;
	uint64_t dtb_offset;
	uint64_t dtb_size;
	uint64_t epoch;
	int notify;
	int kick;
	int irq_state_fd;
	void *irq_state_address;
	aux_virt_irq_state *irq_state;
	int64_t irq_binding;
	int64_t ioevent_binding;
	uint64_t notifications;
	bool running;
} virt_runner;

static ipcbus_value *value_map(void)
{
	return ipcbus_value_map();
}

static void value_int(ipcbus_value *map, const char *key, uint64_t value)
{
	ipcbus_value_set(map, key, ipcbus_value_int((int64_t)value));
}

static int rpc(int bus, const char *path, const char *method,
	       ipcbus_value *args, ipcbus_result *reply)
{
	ipcbus_result local = { 0 };
	ipcbus_result *out = reply ? reply : &local;
	int error;

	memset(out, 0, sizeof(*out));
	out->timeout_ms = 10000;
	if (!args)
		return ENOMEM;
	error = ipcbus_call_method(bus, path, method, args, out) < 0 ? errno :
		out->status < 0 ? -out->status : 0;
	ipcbus_value_free(args);
	if (error || !reply)
		ipcbus_result_release(bus, out);
	return error;
}

static int64_t result_int(ipcbus_view value, const char *key, bool *ok)
{
	int64_t result;

	if (!ipcbus_view_int(ipcbus_view_get(value, key), &result)) {
		*ok = false;
		return 0;
	}
	return result;
}

static bool nonnegative(ipcbus_view value, const char *key, uint64_t *out)
{
	bool ok = true;
	int64_t number = result_int(value, key, &ok);

	if (!ok || number < 0)
		return false;
	*out = (uint64_t)number;
	return true;
}

static int read_platform(virt_runner *runner)
{
	ipcbus_result result = { 0 };
	ipcbus_view value;
	const char *architecture, *model;
	virt_platform *platform = &runner->platform;
	bool ok = true;

	if (ipcbus_read_property(runner->bus, VIRT_PATH, "Platform", &result) < 0)
		return errno;
	value = result.value;
	architecture = ipcbus_view_string(
		ipcbus_view_get(value, "architecture"), NULL);
	model = ipcbus_view_string(ipcbus_view_get(value, "run-model"), NULL);
	if (!architecture || strcmp(architecture, "arm64") || !model)
		ok = false;
	platform->proxy = model && !strcmp(model, "proxy");
#define READ(field, key) \
	do { \
		if (!nonnegative(value, key, &platform->field)) \
			ok = false; \
	} while (0)
	READ(generation, "generation");
	READ(max_vcpus, "max-vcpus");
	READ(min_ipa_bits, "min-ipa-bits");
	READ(max_ipa_bits, "max-ipa-bits");
	READ(max_budget_us, "max-budget-us");
	READ(max_memory_size, "max-memory-size");
	READ(ram_base_min, "ram-base-min");
	READ(ram_base_max, "ram-base-max");
	READ(ram_base_default, "ram-base-default");
	READ(dtb_capacity, "dtb-capacity");
	READ(spi_first, "spi-first");
#undef READ
	if (!platform->generation || !platform->max_vcpus ||
	    !platform->min_ipa_bits || !platform->max_memory_size ||
	    !platform->dtb_capacity || platform->max_vcpus < 1 ||
	    platform->min_ipa_bits > platform->max_ipa_bits ||
	    platform->ram_base_default < platform->ram_base_min ||
	    platform->ram_base_default > platform->ram_base_max)
		ok = false;
	ipcbus_result_release(runner->bus, &result);
	return ok ? 0 : EPROTO;
}

static ipcbus_value *owner_args(const virt_runner *runner)
{
	ipcbus_value *args = value_map();

	ipcbus_value_set(args, "vm", ipcbus_value_fd(runner->owner));
	return args;
}

static int owner_call(virt_runner *runner, const char *method,
		      ipcbus_value *args, ipcbus_result *reply)
{
	return rpc(runner->bus, runner->path, method, args, reply);
}

static int create_vm(virt_runner *runner)
{
	ipcbus_value *args = value_map();
	ipcbus_result reply = { 0 };
	const char *path;
	int error;

	value_int(args, "version", 1);
	value_int(args, "platform-generation", runner->platform.generation);
	ipcbus_value_set(args, "name", ipcbus_value_string(VIRT_DEFAULT_NAME));
	error = rpc(runner->bus, VIRT_PATH, "Create", args, &reply);
	if (error)
		return error;
	path = ipcbus_view_string(ipcbus_view_get(reply.value, "path"), NULL);
	if (!path || strlen(path) >= sizeof(runner->path))
		error = EPROTO;
	else {
		strcpy(runner->path, path);
		runner->owner = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "vm"));
		if (runner->owner < 0)
			error = EPROTO;
	}
	ipcbus_result_release(runner->bus, &reply);
	return error;
}

static int configure_vm(virt_runner *runner)
{
	ipcbus_value *args = owner_args(runner);

	value_int(args, "cpus", 1);
	ipcbus_value_set(args, "memory-model", ipcbus_value_string("host"));
	value_int(args, "ram-base", runner->platform.ram_base_default);
	value_int(args, "ram-size", runner->memory);
	value_int(args, "shared-base", 0);
	value_int(args, "shared-size", 0);
	value_int(args, "ipa-bits", runner->platform.min_ipa_bits);
	return owner_call(runner, "Configure", args, NULL);
}

static int allocate_memory(virt_runner *runner)
{
	return owner_call(runner, "MemoryAllocate", owner_args(runner), NULL);
}

static int write_memory(virt_runner *runner, uint64_t address,
			const void *data, size_t size)
{
	while (size) {
		size_t bytes = size > VIRT_STAGE_SIZE ? VIRT_STAGE_SIZE : size;
		ipcbus_value *args = owner_args(runner);

		memcpy(runner->stage_address, data, bytes);
		value_int(args, "address", address);
		ipcbus_value_set(args, "data",
				 ipcbus_value_shm(runner->stage, 0, bytes, false));
		{
			int error = owner_call(runner, "MemoryWrite", args, NULL);

			if (error)
				return error;
		}
		address += bytes;
		data = (const unsigned char *)data + bytes;
		size -= bytes;
	}
	return 0;
}

static int read_memory(virt_runner *runner, uint64_t address, void *data,
		       size_t size)
{
	ipcbus_value *args = owner_args(runner);
	ipcbus_result reply = { 0 };
	ipcbus_shm_ref ref = { .fd = -1 };
	void *mapped = NULL;
	int error;

	value_int(args, "address", address);
	value_int(args, "size", size);
	error = owner_call(runner, "MemoryRead", args, &reply);
	if (!error && ipcbus_view_take_shm(
		ipcbus_view_get(reply.value, "data"), &ref) < 0)
		error = EPROTO;
	if (!error && (ref.size < size || ipcbus_shm_map(&ref, false, &mapped) < 0))
		error = error ?: errno;
	if (!error)
		memcpy(data, mapped, size);
	if (mapped)
		ipcbus_shm_unmap(&ref, mapped);
	if (ref.fd >= 0)
		close(ref.fd);
	ipcbus_result_release(runner->bus, &reply);
	return error;
}

static int create_cpu(virt_runner *runner)
{
	ipcbus_value *args = owner_args(runner);
	ipcbus_result reply = { 0 };
	int error;

	value_int(args, "id", 0);
	error = owner_call(runner, "CreateCPU", args, &reply);
	if (!error) {
		runner->cpu.submit = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "submit"));
		runner->cpu.complete = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "complete"));
		if (ipcbus_view_take_shm(ipcbus_view_get(reply.value, "run"),
					 &runner->cpu.run_ref) < 0 ||
		    runner->cpu.submit < 0 || runner->cpu.complete < 0 ||
		    ipcbus_shm_map(&runner->cpu.run_ref, true,
				   (void **)&runner->cpu.page) < 0)
			error = EPROTO;
	}
	ipcbus_result_release(runner->bus, &reply);
	return error;
}

static int boot_vm(virt_runner *runner)
{
	ipcbus_value *args = owner_args(runner);
	ipcbus_result reply = { 0 };
	bool ok = true;
	int64_t epoch;
	int error;

	value_int(args, "entry", runner->platform.ram_base_default);
	value_int(args, "dtb-address",
		  runner->platform.ram_base_default + runner->dtb_offset);
	value_int(args, "dtb-size", runner->dtb_size);
	error = owner_call(runner, "Boot", args, &reply);
	if (!error) {
		epoch = result_int(reply.value, "epoch", &ok);
		if (!ok || epoch <= 0)
			error = EPROTO;
		else
			runner->epoch = (uint64_t)epoch;
	}
	ipcbus_result_release(runner->bus, &reply);
	return error;
}

static int bind_events(virt_runner *runner)
{
	ipcbus_value *args;
	ipcbus_result reply = { 0 };
	int error;

	runner->notify = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	runner->kick = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (runner->notify < 0 || runner->kick < 0)
		return errno;
	args = owner_args(runner);
	value_int(args, "address", VIRT_DOORBELL_ADDRESS);
	value_int(args, "width", 4);
	ipcbus_value_set(args, "match", ipcbus_value_int(1));
	ipcbus_value_set(args, "event", ipcbus_value_fd(runner->notify));
	error = owner_call(runner, "IoEventBind", args, &reply);
	if (!error) {
		bool ok = true;
		int64_t binding = result_int(reply.value, "binding", &ok);
		if (!ok || binding <= 0)
			error = EPROTO;
		else
			runner->ioevent_binding = binding;
	}
	ipcbus_result_release(runner->bus, &reply);
	if (error)
		return error;
	runner->irq_state_fd = ipcbus_shm_create("virt-vmm-irq",
						  4096, &runner->irq_state_address);
	if (runner->irq_state_fd < 0)
		return errno;
	runner->irq_state = runner->irq_state_address;
	memset(runner->irq_state, 0, sizeof(*runner->irq_state));
	runner->irq_state->version = AUX_VIRT_IRQ_STATE_VERSION;
	runner->irq_state->size = AUX_VIRT_IRQ_STATE_SIZE;
	args = owner_args(runner);
	value_int(args, "irq", runner->platform.spi_first);
	ipcbus_value_set(args, "event", ipcbus_value_fd(runner->kick));
	ipcbus_value_set(args, "state",
			ipcbus_value_shm(runner->irq_state_fd, 0,
					 AUX_VIRT_IRQ_STATE_SIZE, true));
	error = owner_call(runner, "IrqBind", args, &reply);
	if (!error) {
		bool ok = true;
		int64_t binding = result_int(reply.value, "binding", &ok);
		if (!ok || binding <= 0)
			error = EPROTO;
		else
			runner->irq_binding = binding;
	}
	ipcbus_result_release(runner->bus, &reply);
	return error;
}

static void pulse_irq(virt_runner *runner)
{
	uint64_t seq;

	if (!runner->irq_state)
		return;
	seq = __atomic_load_n(&runner->irq_state->seq, __ATOMIC_RELAXED);
	if (seq & 1)
		seq++;
	__atomic_store_n(&runner->irq_state->seq, seq + 1, __ATOMIC_RELEASE);
	__atomic_store_n(&runner->irq_state->level, 1, __ATOMIC_RELAXED);
	__atomic_store_n(&runner->irq_state->seq, seq + 2, __ATOMIC_RELEASE);
	(void)eventfd_write(runner->kick, 1);
}

static int submit_run(virt_runner *runner, uint32_t operation,
		      uint64_t completion_data, uint64_t sequence)
{
	aux_virt_run_page *page = runner->cpu.page;

	page->operation = operation;
	page->completion_data = completion_data;
	page->expected_epoch = runner->epoch;
	__atomic_store_n(&page->request_seq, sequence, __ATOMIC_RELEASE);
	return eventfd_write(runner->cpu.submit, 1) ? errno : 0;
}

static int run_guest(virt_runner *runner, bool mmio_guest)
{
	aux_virt_run_page *page = runner->cpu.page;
	struct pollfd fds[2];
	uint64_t start;
	int error;

	page->request_flags = AUX_VIRT_RUN_CONTINUOUS;
	page->budget_us = runner->platform.proxy ? 0 :
		runner->platform.max_budget_us < 1000 ?
			runner->platform.max_budget_us : 1000;
	page->expected_epoch = runner->epoch;
	start = (uint64_t)time(NULL);
	error = submit_run(runner, AUX_VIRT_RUN_RUN, 0, 1);
	if (error)
		return error;
	for (;;) {
		fds[0] = (struct pollfd){ runner->cpu.complete, POLLIN, 0 };
		fds[1] = (struct pollfd){ runner->notify, POLLIN, 0 };
		if (poll(fds, 2, 1000) < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if ((uint64_t)time(NULL) - start > 10)
			return ETIMEDOUT;
		if (fds[1].revents & POLLIN) {
			eventfd_t count;
			if (!eventfd_read(runner->notify, &count)) {
				runner->notifications += count;
				pulse_irq(runner);
			}
		}
		if (!(fds[0].revents & POLLIN))
			continue;
		{
			eventfd_t count;
			uint64_t sequence;

			(void)eventfd_read(runner->cpu.complete, &count);
			sequence = __atomic_load_n(&page->complete_seq,
						   __ATOMIC_ACQUIRE);
			if (!sequence)
				continue;
			if (page->error)
				return page->error;
			if (page->reason == AUX_VIRT_RUN_REASON_SHUTDOWN) {
				if (!mmio_guest) {
					uint64_t response = 0;

					error = read_memory(runner,
							   runner->platform.ram_base_default + 0x4000,
							   &response,
							   sizeof(response));
					if (error || response !=
						(UINT64_C(0x47554e5941480001) ^ UINT64_C(0x5a)))
						return error ?: EIO;
				}
				return 0;
			}
			if (page->reason == AUX_VIRT_RUN_REASON_MMIO) {
				if (!page->write)
					return ENOTSUP;
				if (page->address == VIRT_SERIAL_ADDRESS &&
				    page->width == 1)
					putchar((int)(page->data & 0xff));
				else if (page->address == VIRT_DOORBELL_ADDRESS &&
					 page->width == 4)
					pulse_irq(runner);
				else if (mmio_guest)
					return ENOTSUP;
				error = submit_run(runner, AUX_VIRT_RUN_COMPLETE_MMIO,
						   0, sequence + 1);
				if (error)
					return error;
				continue;
			}
			if (page->reason == AUX_VIRT_RUN_REASON_CANCELLED)
				return ECANCELED;
			if (page->reason == AUX_VIRT_RUN_REASON_FAULT)
				return EIO;
			error = submit_run(runner, AUX_VIRT_RUN_RUN, 0,
					   sequence + 1);
			if (error)
				return error;
		}
	}
}

static int call_binding(virt_runner *runner, const char *method,
			const char *key, int64_t binding)
{
	ipcbus_value *args = owner_args(runner);

	value_int(args, key, (uint64_t)binding);
	return owner_call(runner, method, args, NULL);
}

static void cleanup(virt_runner *runner)
{
	if (runner->owner >= 0) {
		if (runner->ioevent_binding > 0)
			(void)call_binding(runner, "IoEventUnbind", "binding",
					   runner->ioevent_binding);
		if (runner->irq_binding > 0)
			(void)call_binding(runner, "IrqUnbind", "binding",
					   runner->irq_binding);
		if (runner->running) {
			ipcbus_value *args = owner_args(runner);

			value_int(args, "timeout-ms", 5000);
			(void)owner_call(runner, "Stop", args, NULL);
			runner->running = false;
		}
		(void)owner_call(runner, "Reset", owner_args(runner), NULL);
		(void)owner_call(runner, "Reclaim", owner_args(runner), NULL);
		(void)owner_call(runner, "Destroy", owner_args(runner), NULL);
		close(runner->owner);
		runner->owner = -1;
	}
	if (runner->cpu.page)
		ipcbus_shm_unmap(&runner->cpu.run_ref, runner->cpu.page);
	if (runner->cpu.run_ref.fd >= 0)
		close(runner->cpu.run_ref.fd);
	if (runner->cpu.submit >= 0)
		close(runner->cpu.submit);
	if (runner->cpu.complete >= 0)
		close(runner->cpu.complete);
	if (runner->stage_address)
		munmap(runner->stage_address, VIRT_STAGE_SIZE);
	if (runner->stage >= 0)
		close(runner->stage);
	if (runner->irq_state_address)
		munmap(runner->irq_state_address, 4096);
	if (runner->irq_state_fd >= 0)
		close(runner->irq_state_fd);
	if (runner->notify >= 0)
		close(runner->notify);
	if (runner->kick >= 0)
		close(runner->kick);
	if (runner->bus >= 0)
		ipcbus_destroy(runner->bus);
}

static int load_file(virt_runner *runner, const char *path, uint64_t address,
		     uint64_t maximum)
{
	FILE *file = fopen(path, "rb");
	unsigned char buffer[1024];
	size_t total = 0, bytes;

	if (!file)
		return errno;
	while ((bytes = fread(buffer, 1, sizeof(buffer), file))) {
		if (bytes > maximum - total) {
			fclose(file);
			return EFBIG;
		}
		{
			int error = write_memory(runner, address + total, buffer, bytes);

			if (error) {
				fclose(file);
				return error;
			}
		}
		total += bytes;
	}
	if (ferror(file) || !total) {
		fclose(file);
		return EIO;
	}
	fclose(file);
	return 0;
}

int virt_vmm_run(int argc, char **argv)
{
	const char *image = NULL, *dtb = NULL;
	uint64_t memory = AUX_VIRT_TINY_MEMORY;
	bool memory_set = false, tiny = false, lend = false;
	bool mmio_guest;
	virt_runner runner = {
		.bus = -1, .owner = -1, .stage = -1,
		.cpu = { .submit = -1, .complete = -1, .run_ref = { .fd = -1 } },
		.notify = -1, .kick = -1, .irq_state_fd = -1,
		.irq_binding = -1, .ioevent_binding = -1,
	};
	void *tree = NULL;
	int error = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--tiny") || !strcmp(argv[i], "--test")) {
			tiny = true;
			continue;
		}
		if (!strcmp(argv[i], "--lend")) {
			lend = true;
			continue;
		}
		if (!strcmp(argv[i], "--image") && i + 1 < argc) {
			image = argv[++i];
			continue;
		}
		if (!strcmp(argv[i], "--dtb") && i + 1 < argc) {
			dtb = argv[++i];
			continue;
		}
		if (!strcmp(argv[i], "--memory") && i + 1 < argc) {
			memory = strtoull(argv[++i], NULL, 0);
			memory_set = true;
			continue;
		}
		if (!strcmp(argv[i], "--engine") && i + 1 < argc) {
			if (strtoul(argv[++i], NULL, 0))
				error = ENOTSUP;
			continue;
		}
		fprintf(stderr, "Usage: virt-vmm [--tiny] [--lend] "
			"[--engine ID] [--memory BYTES]\n"
			"                [--image RAW-EL1-IMAGE --dtb VM-CONFIG-DTB]\n");
		return 2;
	}
	if (error || (!!image != !!dtb) || !memory || (memory & 4095) || lend)
		return error ?: 2;
	mmio_guest = image || !tiny;
	runner.memory = memory;
	runner.bus = ipcbus_create();
	if (runner.bus < 0) {
		error = errno;
		goto out;
	}
	if ((error = read_platform(&runner)))
		goto out;
	if (!memory_set && !image)
		runner.memory = memory = AUX_VIRT_TINY_MEMORY;
	if (runner.platform.max_memory_size &&
	    memory > runner.platform.max_memory_size) {
		error = ERANGE;
		goto out;
	}
	if (memory < 4 * 1024 * 1024 ||
	    runner.platform.ram_base_default + memory <
	    runner.platform.ram_base_default) {
		error = EINVAL;
		goto out;
	}
	runner.dtb_size = image ? 1024 * 1024 : runner.platform.dtb_capacity;
	runner.dtb_offset = image ? memory - runner.dtb_size : 2 * 1024 * 1024;
	if (runner.dtb_offset + runner.dtb_size > memory ||
	    runner.dtb_size > runner.platform.dtb_capacity) {
		error = EINVAL;
		goto out;
	}
	if ((error = create_vm(&runner)) || (error = configure_vm(&runner)) ||
	    (error = allocate_memory(&runner)))
		goto out;
	runner.stage = ipcbus_shm_create("virt-vmm-stage", VIRT_STAGE_SIZE,
						 &runner.stage_address);
	if (runner.stage < 0) {
		error = errno;
		goto out;
	}
	if (image) {
		if ((error = load_file(&runner, image, runner.platform.ram_base_default,
					 runner.dtb_offset)) ||
		    (error = load_file(&runner, dtb,
				       runner.platform.ram_base_default + runner.dtb_offset,
				       runner.dtb_size)))
			goto out;
	} else {
		tree = malloc(runner.dtb_size);
		if (!tree) {
			error = ENOMEM;
			goto out;
		}
		error = aux_virt_guest_fdt(tree, runner.dtb_size,
					   runner.platform.ram_base_default, memory, 1);
		if (error || (error = write_memory(&runner,
				       runner.platform.ram_base_default,
				       tiny ? vmm_tiny_guest_start : vmm_guest_start,
				       tiny ? (size_t)(vmm_tiny_guest_end -
								 vmm_tiny_guest_start) :
						      (size_t)(vmm_guest_end - vmm_guest_start))))
			goto out;
		if (tiny) {
			uint64_t nonce = UINT64_C(0x47554e5941480001);

			error = write_memory(&runner,
						runner.platform.ram_base_default + 0x3000,
						&nonce,
						 sizeof(nonce));
			if (error)
				goto out;
		}
		if ((error = write_memory(&runner,
					  runner.platform.ram_base_default + runner.dtb_offset,
					  tree,
					  runner.dtb_size)))
			goto out;
	}
	if ((error = create_cpu(&runner)) || (error = boot_vm(&runner)))
		goto out;
	runner.running = true;
	if (mmio_guest && (error = bind_events(&runner)))
		goto out;
	printf("virt-vmm: ipcbus VM %s, run model %s\n", runner.path,
	       runner.platform.proxy ? "proxy" : "bounded");
	if ((error = run_guest(&runner, mmio_guest)))
		goto out;
	puts("VIRT_VMM_EXIT: shutdown");
	printf("VIRT_VMM_DONE: stopped, memory reclaimed, VM destroyed; "
	       "ioeventfd/irqfd %llu\n",
	       (unsigned long long)runner.notifications);
out:
	if (error)
		fprintf(stderr, "virt-vmm: %s\n", strerror(error));
	free(tree);
	cleanup(&runner);
	return error ? (error == ENODEV || error == ENOTSUP ? 77 : 1) : 0;
}
