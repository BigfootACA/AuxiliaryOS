/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VM_HOST_H
#define VM_HOST_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<sys/types.h>

#define VM_HOST_MAX_CPUS 512U
#define VM_HOST_MAX_DEVICES 64U
#define VM_HOST_PATH_MAX 1024U
#define VM_HOST_CMDLINE_MAX 4096U
#define VM_HOST_DTB_CAPACITY (1U<<20)
#define VM_HOST_PAGE_SIZE 4096U
#define VM_HOST_ERROR_MAX 256U

typedef enum vm_device_kind{
	VM_DEVICE_PL011,
	VM_DEVICE_NS16550,
	VM_DEVICE_VIRTIO_CONSOLE,
	VM_DEVICE_VIRTIO_BLK,
	VM_DEVICE_VIRTIO_RNG,
	VM_DEVICE_VIRTIO_NET,
}vm_device_kind;

typedef enum vm_backend_kind{
	VM_BACKEND_STDIO,
	VM_BACKEND_PTY,
	VM_BACKEND_NULL,
	VM_BACKEND_FD,
	VM_BACKEND_FILE,
	VM_BACKEND_BLOCK,
	VM_BACKEND_NETDEV,
	VM_BACKEND_NONE,
}vm_backend_kind;

typedef struct vm_device{
	char id[64];
	vm_device_kind type;
	bool mmio_set;
	uint64_t mmio;
	bool irq_set;
	uint64_t irq;
	unsigned queue_size;
	uint64_t clock_hz;
	uint64_t baud;
	unsigned reg_shift;
	unsigned io_width;
	vm_backend_kind backend;
	int input_fd;
	int output_fd;
	char path[VM_HOST_PATH_MAX];
	char object[VM_HOST_PATH_MAX];
	bool readonly;
	char serial[21];
	uint64_t rate_bytes;
	uint64_t burst_bytes;
	char netdev[16];
	bool mac_set;
	uint8_t mac[6];
	unsigned mtu;
}vm_device;

typedef struct vm_config{
	uint64_t version;
	char name[64];
	unsigned cpus;
	uint32_t affinity[VM_HOST_MAX_CPUS];
	unsigned n_affinity;
	uint64_t memory_size;
	bool memory_base_set;
	uint64_t memory_base;
	char memory_model[16];
	uint64_t shared_size;
	bool shared_base_set;
	uint64_t shared_base;
	char kernel[VM_HOST_PATH_MAX];
	char format[16];
	bool initrd_set;
	char initrd[VM_HOST_PATH_MAX];
	char dtb[VM_HOST_PATH_MAX];
	char cmdline[VM_HOST_CMDLINE_MAX];
	bool kernel_address_set,initrd_address_set,dtb_address_set,entry_set;
	uint64_t kernel_address,initrd_address,dtb_address,entry;
	vm_device devices[VM_HOST_MAX_DEVICES];
	unsigned n_devices;
	bool autostart;
	char on_exit[16];
	uint64_t timeout_ms;
	uint64_t stop_timeout_ms;
	uint64_t restart_limit;
	uint64_t restart_delay_ms;
}vm_config;

static inline bool uart_kind(vm_device_kind k){
	return k==VM_DEVICE_PL011||k==VM_DEVICE_NS16550;
}

static inline bool virtio_kind(vm_device_kind k){
	return k==VM_DEVICE_VIRTIO_CONSOLE||k==VM_DEVICE_VIRTIO_BLK||
		k==VM_DEVICE_VIRTIO_RNG||k==VM_DEVICE_VIRTIO_NET;
}

typedef struct vm_platform{
	uint64_t generation;
	char provider[64];
	char architecture[16];
	unsigned max_vcpus;
	unsigned min_ipa_bits,max_ipa_bits;
	uint64_t max_memory_size;
	char run_model[16];
	uint64_t max_budget_us;
	char memory_models[4][32];
	unsigned n_memory_models;
	char default_memory_model[16];
	uint64_t page_size,allocation_alignment;
	uint64_t ram_base_min,ram_base_max,ram_base_default;
	uint64_t ram_alignment;
	uint64_t shared_alignment,shared_min_size,shared_max_size;
	bool strict_shared_dma,dma_coherent;
	char device_types[8][32];
	unsigned n_device_types;
	unsigned max_devices;
	uint64_t mmio_base,mmio_size,mmio_alignment;
	unsigned gic_version;
	uint64_t dist_base,dist_size,redist_base,redist_size,redist_stride;
	uint64_t cpuif_base,cpuif_size;
	uint64_t spi_first,spi_count;
	uint64_t irq_flags[4];
	unsigned n_irq_flags;
	char psci_conduit[8];
	int64_t timer_ppis[4];
	uint64_t timer_flags[4];
	uint64_t counter_hz;
	char cpu_id_scheme[32];
	char boot_formats[4][16];
	unsigned n_boot_formats;
	uint64_t image_alignment,dtb_capacity;
	char features[8][32];
	unsigned n_features;
	bool gunyah_config;
	uint64_t gunyah_ipa_base;
	uint64_t gunyah_memory_size;
	uint64_t gunyah_dt_reserve;
	uint64_t gunyah_doorbell_label;
}vm_platform;

typedef struct vm_layout{
	uint64_t ram_base,ram_size;
	uint64_t ipa_bits;
	char memory_model[16];
	uint64_t shared_base,shared_size;
	uint64_t image_address,image_size,entry;
	uint64_t initrd_address,initrd_size;
	uint64_t dtb_address,dtb_size;
	uint64_t device_mmio[VM_HOST_MAX_DEVICES];
	uint64_t device_irq[VM_HOST_MAX_DEVICES];
}vm_layout;

/* json.c */
void vm_error(char*err,size_t size,const char*fmt,...);
int vm_read_file(const char*path,size_t limit,void**data,size_t*len,char*err,size_t errsize);
int vm_json_load(const char*path,void**tree,char*err,size_t errsize);
void vm_json_free(void*tree);
int vm_json_merge(void*into,void*from,char*err,size_t errsize);
int vm_config_from_tree(const void*tree,vm_config*cfg,char*err,size_t errsize);
int vm_config_dump(const vm_config*cfg,FILE*out);

/* cli.c */
int vm_cli_main(int argc,char**argv);

/* layout.c */
int vm_layout_compute(const vm_config*cfg,const vm_platform*p,vm_layout*l,
	char*err,size_t errsize);

/* dtb.c */
int vm_dtb_generate(const vm_config*cfg,const vm_platform*p,const vm_layout*l,
	void*buffer,size_t capacity,size_t*size,char*err,size_t errsize);
int vm_dtb_validate(const vm_config*cfg,const vm_platform*p,const vm_layout*l,
	const void*tree,size_t size,char*err,size_t errsize);

/* bus.c */
typedef struct vm_bus{
	int bus;
	int vm_fd;
	int vm_handle;
	char path[128];
	uint64_t epoch;
	uint64_t generation;
	int stage_fd;
	void*stage_addr;
}vm_bus;
int vm_bus_open(vm_bus*b,char*err,size_t errsize);
int vm_bus_read_platform(vm_bus*b,vm_platform*p,char*err,size_t errsize);
int vm_bus_create(vm_bus*b,const vm_config*cfg,const vm_layout*l,
	char*err,size_t errsize);
int vm_bus_configure(vm_bus*b,const vm_config*cfg,const vm_layout*l,char*err,size_t errsize);
int vm_bus_allocate(vm_bus*b,char*err,size_t errsize);
int vm_bus_write_memory(vm_bus*b,uint64_t address,const void*data,size_t size,
	char*err,size_t errsize);
int vm_bus_stage_copy(vm_bus*b,uint64_t address,const void*data,size_t size,
	char*err,size_t errsize);
int vm_bus_add_device(vm_bus*b,const vm_device*d,uint64_t mmio,uint64_t irq,
	char*err,size_t errsize);
int vm_bus_reset(vm_bus*b,char*err,size_t errsize);
int vm_bus_reclaim(vm_bus*b,char*err,size_t errsize);
int vm_lifecycle_teardown(vm_bus*b,uint64_t stop_timeout,char*err,size_t errsize);
int vm_bus_boot(vm_bus*b,const vm_layout*l,char*err,size_t errsize);
int vm_bus_stop(vm_bus*b,uint64_t timeout_ms,char*err,size_t errsize);
int vm_bus_destroy(vm_bus*b,char*err,size_t errsize);
void vm_bus_close(vm_bus*b);

/* backend.c */
int vm_backend_open(vm_device*d,char*err,size_t errsize);
void vm_backend_close(vm_device*d);

/* builder.c */
int vm_builder_load(const vm_config*cfg,const vm_layout*l,void**image,size_t*image_size,
	char*err,size_t errsize);

/* runner.c */
int vm_runner_run(vm_bus*b,const vm_config*cfg,const vm_layout*l,const void*dtb,size_t dtb_size,
	const void*image,size_t image_size,char*err,size_t errsize);

/* selftests */
int vm_host_selftest(void);

#endif
