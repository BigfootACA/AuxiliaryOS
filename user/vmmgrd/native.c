// SPDX-License-Identifier: LGPL-3.0-or-later
#include "runtime.h"
#include <aux/ipcbus-virt.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/eventfd.h>
#include <unistd.h>

ipcbus_value *vmmgr_args(void)
{
	return ipcbus_value_map();
}

void vmmgr_int(ipcbus_value *map, const char *key, uint64_t value)
{
	ipcbus_value_set(map, key, ipcbus_value_int(value));
}

void vmmgr_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value_set(map, key, ipcbus_value_string(value));
}

int vmmgr_rpc(int bus, const char *path, const char *method, ipcbus_value *args,
	      ipcbus_result *result)
{
	ipcbus_result local = { 0 };
	ipcbus_result *reply = result ? result : &local;
	int error;

	memset(reply, 0, sizeof(*reply));
	reply->timeout_ms = 10000;
	if (!args)
		return ENOMEM;
	error = ipcbus_call_method(bus, path, method, args, reply) < 0 ? errno :
		reply->status < 0 ? -reply->status :
				    0;
	ipcbus_value_free(args);
	if (error || !result)
		ipcbus_result_release(bus, reply);
	return error;
}

static bool integer(ipcbus_view view, const char *key, uint64_t *out)
{
	int64_t value;

	if (!ipcbus_view_int(ipcbus_view_get(view, key), &value) || value < 0)
		return false;
	*out = value;
	return true;
}

static bool virt_service_present(int bus)
{
	ipcbus_list_cursor cursor = { 0 };

	while (!cursor.done) {
		ipcbus_result page = { 0 };
		bool found = false;

		if (ipcbus_list_page(bus, "/kernel", &cursor, &page) < 0)
			return false;
		if (page.status < 0) {
			ipcbus_result_release(bus, &page);
			return false;
		}
		for (size_t i = 0; i < ipcbus_view_count(page.value); i++) {
			ipcbus_view item = ipcbus_view_at(page.value, i);
			const char *path = ipcbus_view_string(
				ipcbus_view_get(item, "path"), NULL);

			if (path && !strcmp(path, "/kernel/virt")) {
				found = true;
				break;
			}
		}
		ipcbus_result_release(bus, &page);
		if (found)
			return true;
	}
	return false;
}

int vmmgr_platform_read(int bus, vm_platform *p)
{
	ipcbus_result result = { 0 };
	uint64_t n;
	int error = EPROTO;

	if (!virt_service_present(bus))
		return ENOTSUP;
	if (ipcbus_read_property(bus, "/kernel/virt", "Platform", &result) < 0)
		return errno;
	ipcbus_view v = result.value;
	const char *architecture =
		ipcbus_view_string(ipcbus_view_get(v, "architecture"), NULL);
	const char *provider =
		ipcbus_view_string(ipcbus_view_get(v, "provider"), NULL);
	const char *model =
		ipcbus_view_string(ipcbus_view_get(v, "run-model"), NULL);

	memset(p, 0, sizeof(*p));
	if (!architecture || strcmp(architecture, "arm64") || !provider ||
	    strlen(provider) >= sizeof(p->provider) || !model ||
	    strcmp(model, "bounded"))
		goto out;
	strcpy(p->architecture, architecture);
	strcpy(p->provider, provider);
	strcpy(p->psci_conduit, "hvc");
#define READ(field, key)                  \
	do {                              \
		if (!integer(v, key, &n)) \
			goto out;         \
		p->field = n;             \
	} while (0)
	READ(generation, "generation");
	READ(max_vcpus, "max-vcpus");
	READ(min_ipa_bits, "min-ipa-bits");
	READ(max_budget_us, "max-budget-us");
	READ(max_memory_size, "max-memory-size");
	READ(ram_base_default, "ram-base-default");
	READ(dtb_capacity, "dtb-capacity");
	READ(counter_hz, "counter-hz");
	READ(mmio_base, "mmio-base");
	READ(spi_first, "spi-first");
	v = ipcbus_view_get(result.value, "irqchip");
	READ(gic_version, "version");
	READ(dist_base, "dist-base");
	READ(dist_size, "dist-size");
	READ(redist_base, "redist-base");
	READ(redist_size, "redist-size");
	READ(redist_stride, "redist-stride");
	READ(cpuif_base, "cpuif-base");
	READ(cpuif_size, "cpuif-size");
#undef READ
	for (unsigned int i = 0; i < 4; i++) {
		if (!ipcbus_view_int(
			    ipcbus_view_at(ipcbus_view_get(result.value,
							   "timer-ppis"),
					   i),
			    &p->timer_ppis[i]) ||
		    p->timer_ppis[i] < 16)
			goto out;
		p->timer_flags[i] = 4;
	}
	if (!p->generation || !p->max_vcpus || !p->max_budget_us ||
	    p->ram_base_default != 0x40000000 || p->dtb_capacity < 65536 ||
	    p->mmio_base != 0x9000000 || p->spi_first != 32 ||
	    (p->gic_version != 2 && p->gic_version != 3))
		goto out;
	error = 0;
out:
	ipcbus_result_release(bus, &result);
	return error;
}

static ipcbus_value *owner_args(struct vmmgr_native *n)
{
	ipcbus_value *args = vmmgr_args();

	ipcbus_value_set(args, "vm", ipcbus_value_fd(n->owner));
	return args;
}

static int command(struct vmmgr_native *n, const char *name, ipcbus_value *args)
{
	return vmmgr_rpc(n->bus, n->path, name, args, NULL);
}

static int write_memory(struct vmmgr_native *n, uint64_t address,
			const void *data, size_t size)
{
	while (size) {
		size_t bytes = size > 65536 ? 65536 : size;
		ipcbus_value *args = owner_args(n);

		memcpy(n->stage_addr, data, bytes);
		vmmgr_int(args, "address", address);
		ipcbus_value_set(args, "data",
				 ipcbus_value_shm(n->stage, 0, bytes, false));
		int error = command(n, "MemoryWrite", args);

		if (error)
			return error;
		address += bytes;
		data = (const unsigned char *)data + bytes;
		size -= bytes;
	}
	return 0;
}

int vmmgr_native_stop(struct vmmgr_native *n, unsigned int timeout)
{
	int error = 0;

	if (n->owner >= 0) {
		ipcbus_value *args = owner_args(n);

		vmmgr_int(args, "timeout-ms", timeout);
		error = command(n, "Stop", args);
		if (!error)
			error = command(n, "Reclaim", owner_args(n));
		if (!error)
			error = command(n, "Destroy", owner_args(n));
		if (error)
			return error;
		close(n->owner);
		n->owner = -1;
	}
	for (unsigned int i = 0; i < n->count; i++) {
		struct vmmgr_native_cpu *cpu = &n->cpus[i];

		ipcbus_shm_unmap(&cpu->mapping, cpu->page);
		close(cpu->mapping.fd);
		close(cpu->submit);
		close(cpu->complete);
	}
	n->count = 0;
	if (n->stage >= 0) {
		munmap(n->stage_addr, 65536);
		close(n->stage);
		n->stage = -1;
	}
	return 0;
}

int vmmgr_native_start(struct vmmgr_native *n, const struct vmmgr_request *r,
		       const vm_platform *p, const void *image,
		       size_t image_size, const void *dtb, size_t dtb_size,
		       uint64_t entry_offset, bool inject_oom)
{
	ipcbus_result reply = { 0 };
	ipcbus_value *args = vmmgr_args();
	int error;

	vmmgr_int(args, "version", 1);
	vmmgr_int(args, "platform-generation", p->generation);
	vmmgr_string(args, "name", r->name);
	error = vmmgr_rpc(n->bus, "/kernel/virt", "Create", args, &reply);
	if (error)
		return error;
	const char *path =
		ipcbus_view_string(ipcbus_view_get(reply.value, "path"), NULL);

	if (!path || strlen(path) >= sizeof(n->path))
		error = EPROTO;
	else {
		strcpy(n->path, path);
		n->owner =
			ipcbus_view_take_fd(ipcbus_view_get(reply.value, "vm"));
		if (n->owner < 0)
			error = EPROTO;
	}
	ipcbus_result_release(n->bus, &reply);
	if (error)
		return error;
	args = owner_args(n);
	vmmgr_int(args, "cpus", r->cpus);
	vmmgr_string(args, "memory-model", "host");
	vmmgr_int(args, "ram-base", p->ram_base_default);
	vmmgr_int(args, "ram-size", r->ram);
	vmmgr_int(args, "shared-base", 0);
	vmmgr_int(args, "shared-size", 0);
	vmmgr_int(args, "ipa-bits", p->min_ipa_bits);
	error = command(n, "Configure", args);
	if (!error)
		error = command(n, "MemoryAllocate", owner_args(n));
	if (error)
		return error;
	n->stage = ipcbus_shm_create("vmmgr-stage", 65536, &n->stage_addr);
	if (n->stage < 0)
		return errno;
	error = write_memory(n, p->ram_base_default, image, image_size);
	if (!error)
		error = write_memory(n, p->ram_base_default + r->ram - 65536, dtb, dtb_size);
	if (error)
		return error;
	if (r->serial) {
		args = owner_args(n);
		vmmgr_string(args, "id", "serial0");
		vmmgr_string(args, "type",
			     r->serial == 1 ? "pl011" : "ns16550");
		vmmgr_int(args, "mmio-base", p->mmio_base);
		vmmgr_int(args, "mmio-size", 4096);
		vmmgr_int(args, "irq", p->spi_first);
		vmmgr_int(args, "irq-flags", 4);
		ipcbus_value *backend = vmmgr_args();

		if (r->console)
			ipcbus_value_set(backend, "stream",
					 ipcbus_value_fd(n->stream));
		else
			ipcbus_value_set(backend, "null",
					 ipcbus_value_bool(true));
		ipcbus_value_set(args, "backend", backend);
		ipcbus_value_set(args, "options", vmmgr_args());
		error = command(n, "DeviceAdd", args);
		if (error)
			return error;
	}
	for (unsigned int i = 0; i < r->cpus; i++) {
		struct vmmgr_native_cpu *cpu = &n->cpus[i];

		args = owner_args(n);
		vmmgr_int(args, "id", i);
		error = vmmgr_rpc(n->bus, n->path, "CreateCPU", args, &reply);
		if (error)
			return error;
		cpu->submit = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "submit"));
		cpu->complete = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "complete"));
		int got = ipcbus_view_take_shm(
			ipcbus_view_get(reply.value, "run"), &cpu->mapping);

		ipcbus_result_release(n->bus, &reply);
		if (got < 0 || cpu->submit < 0 || cpu->complete < 0 ||
		    ipcbus_shm_map(&cpu->mapping, true, &cpu->page) < 0) {
			if (got >= 0)
				close(cpu->mapping.fd);
			if (cpu->submit >= 0)
				close(cpu->submit);
			if (cpu->complete >= 0)
				close(cpu->complete);
			return EPROTO;
		}
		n->count++;
	}
	args = owner_args(n);
	vmmgr_int(args, "entry", p->ram_base_default + entry_offset);
	vmmgr_int(args, "dtb-address", p->ram_base_default + r->ram - 65536);
	vmmgr_int(args, "dtb-size", dtb_size);
	error = vmmgr_rpc(n->bus, n->path, "Boot", args, &reply);
	if (error)
		return error;
	int64_t epoch;

	bool valid = ipcbus_view_int(ipcbus_view_get(reply.value, "epoch"),
				     &epoch) &&
		     epoch > 0;
	n->epoch = valid ? epoch : 0;
	ipcbus_result_release(n->bus, &reply);
	if (!valid)
		return EPROTO;
	for (unsigned int i = 0; i < n->count; i++) {
		aux_virt_run_page *page = n->cpus[i].page;

		page->operation = AUX_VIRT_RUN_RUN;
		page->request_flags = AUX_VIRT_RUN_CONTINUOUS;
		page->budget_us = p->max_budget_us < 1000 ? p->max_budget_us :
							    1000;
		page->expected_epoch = n->epoch;
		__atomic_store_n(&page->request_seq, 1, __ATOMIC_RELEASE);
		if (inject_oom) {
			/* Test only: exercise the worker's real run-page error path. */
			__atomic_store_n(&page->reason, AUX_VIRT_RUN_REASON_ERROR,
					 __ATOMIC_RELAXED);
			__atomic_store_n(&page->error, ENOMEM, __ATOMIC_RELAXED);
			__atomic_store_n(&page->complete_seq, 1,
					 __ATOMIC_RELEASE);
			if (eventfd_write(n->cpus[i].complete, 1))
				return errno;
		} else if (eventfd_write(n->cpus[i].submit, 1))
			return errno;
	}
	return 0;
}
