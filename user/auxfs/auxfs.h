/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXFS_H
#define AUXFS_H

#include <auxinstall/crypto-params.h>
#include <auxinstall/hashtree.h>
#include <auxinstall/provider.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "transport.h"

#define AUXFS_MOUNTPOINT "/run/auxinstall/files"
#define AUXFS_FILE_LIMIT (AUX_INSTALL_ARTIFACT_MAX + 1U)
#define AUXFS_NAME_LIMIT AUX_INSTALL_NAME_MAX
#define AUXFS_READ_LIMIT (1024U * 1024U)
#define AUXFS_PROVIDER_READ_LIMIT (AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE)
#define AUXFS_CHUNK_CACHE_COUNT 4U
#define AUXFS_OPEN_HANDLE_LIMIT (AUXFS_FILE_LIMIT * 4U)

enum auxfs_file_kind {
	AUXFS_FILE_PLAIN = 1,
	AUXFS_FILE_CHUNKED,
	AUXFS_FILE_SEALED,
};

struct auxfs_file;

struct auxfs_chunk_cache {
	uint8_t *data;
	uint64_t index;
	uint64_t generation;
	const struct auxfs_file *owner;
	uint64_t age;
	uint32_t size;
};

struct auxfs_file {
	char name[AUXFS_NAME_LIMIT + 1];
	size_t name_length;
	enum auxfs_file_kind kind;
	uint64_t plain_size;
	uint64_t provider_size;
	uint64_t generation;
	uint8_t artifact_id[AUX_INSTALL_UUID_SIZE];
	uint8_t cipher_sha256[AUX_INSTALL_SHA256_SIZE];
	uint8_t wrapped_cek[AUX_INSTALL_WRAPPED_CEK_SIZE];
	struct aux_install_artifact manifest_artifact;
	int manifest_ready;
	uint8_t cek[AUX_INSTALL_KEY_SIZE];
	int has_cek;
	uint8_t *sealed_plain;
	uint8_t *hashtree_data;
	size_t hashtree_size;
	struct aux_install_hashtree hashtree;
	uint8_t *hashtree_leaf;
	uint64_t hashtree_leaf_index;
	int hashtree_ready;
	int hashtree_leaf_ready;
	unsigned int open_count;
	struct auxfs_chunk_cache chunk_cache[AUXFS_CHUNK_CACHE_COUNT];
};

struct auxfs_catalog {
	struct auxfs_file files[AUXFS_FILE_LIMIT];
	size_t count;
	int enforcing;
};

struct auxfs_provider {
	struct auxfs_transport transport;
	struct aux_provider_transport wire;
	struct auxfs_catalog catalog;
	uint32_t max_frame;
	uint32_t next_request;
	struct aux_provider_requests requests;
	int started;
	uint8_t install_id[AUX_INSTALL_UUID_SIZE];
	int has_install_id;
	uint8_t *manifest_data;
	size_t manifest_size;
	uint8_t cek_wrap_key[AUX_INSTALL_KEY_SIZE];
	int has_cek_wrap_key;
	uint8_t stage2_key[AUX_INSTALL_KEY_SIZE];
	int has_stage2_key;
	uint64_t cache_age;
	struct {
		uint64_t handle;
		uint64_t generation;
		struct auxfs_file *file;
		int active;
	} open_handles[AUXFS_OPEN_HANDLE_LIMIT];
};

struct auxfs_fuse {
	struct auxfs_provider provider;
	int fuse_fd;
	int mount_control_fd;
	int mounted;
};

int auxfs_fuse_reply(int fd, uint64_t unique, int error, const void *data,
	size_t length);
int auxfs_fuse_request_is_oneway(uint32_t opcode);
int auxfs_mount_proxy_connect(void);
int auxfs_mount_proxy_request(int control_fd, const char *mountpoint,
	int *fuse_fd);
int auxfs_mount_proxy_relay_request(int control_fd, bool first_install);
int auxfs_mount_proxy_relay(bool first_install);
int auxfs_name_validate(const void *name, size_t length);
int auxfs_catalog_add(struct auxfs_catalog *catalog, const char *name,
	size_t name_length, enum auxfs_file_kind kind, uint64_t plain_size,
	uint64_t provider_size);
const struct auxfs_file *auxfs_catalog_find(const struct auxfs_catalog *catalog,
	const char *name, size_t name_length);
int auxfs_read_window(const struct auxfs_file *file, uint64_t offset,
	uint32_t requested, uint64_t *length);
int auxfs_chunk_window(uint64_t plain_size, uint64_t offset, uint32_t requested,
	uint64_t *cipher_offset, uint64_t *plain_offset, uint64_t *length);
void auxfs_catalog_dead(struct auxfs_catalog *catalog);
void auxfs_file_chunk_cache_clear(struct auxfs_file *file);

int auxfs_catalog_parse_files(struct auxfs_catalog *catalog,
	const void *payload, size_t length);
int auxfs_provider_start(struct auxfs_provider *provider, int input, int output);
int auxfs_provider_open(struct auxfs_provider *provider, const char *name,
	size_t name_length, uint64_t *handle, uint64_t *size);
int auxfs_provider_read(struct auxfs_provider *provider, uint64_t handle,
	uint64_t offset, void *buffer, uint32_t length, uint32_t *received);
int auxfs_provider_read_file(struct auxfs_provider *provider,
	const struct auxfs_file *file, uint64_t handle, uint64_t offset,
	void *buffer, uint32_t length, uint32_t *received);
int auxfs_provider_prepare_file(struct auxfs_provider *provider,
	const struct auxfs_file *file);
int auxfs_provider_close(struct auxfs_provider *provider, uint64_t handle);
int auxfs_provider_verify_manifest(struct auxfs_provider *provider,
	uint64_t floor, aux_install_key_lookup lookup, void *context);
int auxfs_read_floor(uint64_t *floor);
int auxfs_provider_set_cek_wrap_key(struct auxfs_provider *provider,
	const uint8_t key[AUX_INSTALL_KEY_SIZE]);
int auxfs_provider_set_stage2_key(struct auxfs_provider *provider,
	const uint8_t key[AUX_INSTALL_KEY_SIZE]);
void auxfs_provider_destroy(struct auxfs_provider *provider);
int auxfs_fuse_run(struct auxfs_fuse *fuse, const char *mountpoint);

#endif
