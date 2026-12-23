// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/crypto-params.h>
#include <auxinstall/hashtree.h>
#include <auxinstall/provider.h>
#include <string.h>

static bool equal_text(struct aux_install_bytes text, const char *expected)
{
	size_t size = strlen(expected);

	return text.size == size && !memcmp(text.data, expected, size);
}

static struct aux_install_bytes quoted(struct aux_cursor *cursor)
{
	const uint8_t *quote;
	struct aux_install_bytes text;

	if (!aux_literal(cursor, "\""))
		return (struct aux_install_bytes){0};
	quote = memchr(cursor->data, '"', cursor->size);
	if (!quote)
		return (struct aux_install_bytes){0};
	text = aux_take(cursor, (size_t)(quote - cursor->data));
	aux_take(cursor, 1);
	return text;
}

static enum aux_install_artifact_role artifact_role(struct aux_install_bytes role)
{
	if (equal_text(role, "boot-image"))
		return AUX_INSTALL_ROLE_BOOT_IMAGE;
	if (equal_text(role, "module"))
		return AUX_INSTALL_ROLE_MODULE;
	if (equal_text(role, "driver-pack"))
		return AUX_INSTALL_ROLE_DRIVER_PACK;
	if (equal_text(role, "partition-image"))
		return AUX_INSTALL_ROLE_PARTITION_IMAGE;
	if (equal_text(role, "windows-image"))
		return AUX_INSTALL_ROLE_WINDOWS_IMAGE;
	if (equal_text(role, "local-file"))
		return AUX_INSTALL_ROLE_LOCAL_FILE;
	if (equal_text(role, "hash-tree"))
		return AUX_INSTALL_ROLE_HASH_TREE;
	return 0;
}

static bool raw_partition_role(enum aux_install_artifact_role role)
{
	return role == AUX_INSTALL_ROLE_BOOT_IMAGE ||
		role == AUX_INSTALL_ROLE_PARTITION_IMAGE;
}

static bool plan_read(struct aux_cursor *cursor, struct aux_install_plan *plan)
{
	struct aux_install_bytes text;

	if (!aux_literal(cursor, ",\"plan\":{\"windows_target_bytes\":") ||
	    !aux_decimal(cursor, &plan->windows_target_bytes) ||
	    !aux_literal(cursor, ",\"userdata_mode\":"))
		return false;
	text = quoted(cursor);
	if (equal_text(text, "keep"))
		plan->userdata_mode = AUX_INSTALL_USERDATA_KEEP;
	else if (equal_text(text, "wipe"))
		plan->userdata_mode = AUX_INSTALL_USERDATA_WIPE;
	else if (equal_text(text, "shrink"))
		plan->userdata_mode = AUX_INSTALL_USERDATA_SHRINK;
	else
		return false;
	if (!aux_literal(cursor, ",\"default_boot\":"))
		return false;
	text = quoted(cursor);
	if (equal_text(text, "auxiliaryos"))
		plan->default_boot = AUX_INSTALL_BOOT_AUXILIARYOS;
	else if (equal_text(text, "android"))
		plan->default_boot = AUX_INSTALL_BOOT_ANDROID;
	else
		return false;
	return aux_literal(cursor, "}");
}

static bool tree_read(struct aux_cursor *cursor, struct aux_install_artifact *artifact)
{
	static const char suffix[] = ".hashtree";
	struct aux_install_bytes name;
	uint64_t bytes;

	if (aux_literal(cursor, "}")) {
		if (artifact->role == AUX_INSTALL_ROLE_HASH_TREE)
			return artifact->plain_size <= AUX_INSTALL_HASHTREE_MAX_SIZE;
		return artifact->encoding != AUX_INSTALL_PLAIN ||
			artifact->plain_size <= AUX_INSTALL_CHUNK_SIZE;
	}
	if (artifact->encoding != AUX_INSTALL_PLAIN || artifact->role == AUX_INSTALL_ROLE_HASH_TREE ||
	    artifact->plain_chunk_count ||
	    aux_install_hashtree_size(artifact->plain_size, &bytes) ||
	    bytes > AUX_INSTALL_HASHTREE_MAX_SIZE ||
	    !aux_literal(cursor, ",\"hashtree\":{\"name\":"))
		return false;
	name = quoted(cursor);
	if (name.size != artifact->name.size + sizeof(suffix) - 1 ||
	    name.size > AUX_INSTALL_NAME_MAX ||
	    memcmp(name.data, artifact->name.data, artifact->name.size) ||
	    memcmp(name.data + artifact->name.size, suffix, sizeof(suffix) - 1) ||
	    !aux_literal(cursor, ",\"leaf_size\":") || !aux_decimal(cursor, &bytes) ||
	    bytes != AUX_INSTALL_HASHTREE_LEAF_SIZE ||
	    !aux_literal(cursor, ",\"root\":") ||
	    !aux_hex(quoted(cursor), artifact->hashtree.root, sizeof(artifact->hashtree.root)) ||
	    !aux_literal(cursor, "}}"))
		return false;
	artifact->hashtree.name = name;
	artifact->hashtree.leaf_size = (uint32_t)bytes;
	return true;
}

static int artifact_read(struct aux_cursor *cursor, struct aux_install_artifact *artifact)
{
	struct aux_install_bytes text;
	uint8_t hash[AUX_INSTALL_SHA256_SIZE];
	uint64_t size;

	*artifact = (struct aux_install_artifact){0};
	if (!aux_literal(cursor, "{\"artifact_id\":") ||
	    !aux_hex(quoted(cursor), artifact->artifact_id, sizeof(artifact->artifact_id)) ||
	    !aux_literal(cursor, ",\"role\":"))
		return AUX_INSTALL_E_FORMAT;
	text = quoted(cursor);
	if (equal_text(text, "ram-image"))
		return AUX_INSTALL_E_FORMAT;
	artifact->role = artifact_role(text);
	if (!artifact->role || !aux_literal(cursor, ",\"name\":"))
		return AUX_INSTALL_E_FORMAT;
	artifact->name = quoted(cursor);
	if (!aux_name(artifact->name, AUX_INSTALL_NAME_MAX) ||
	    equal_text(artifact->name, AUX_PROVIDER_MANIFEST_NAME) ||
	    !aux_literal(cursor, ",\"kind\":"))
		return AUX_INSTALL_E_FORMAT;
	text = quoted(cursor);
	if (equal_text(text, "plain"))
		artifact->encoding = AUX_INSTALL_PLAIN;
	else if (equal_text(text, "chunked"))
		artifact->encoding = AUX_INSTALL_CHUNKED;
	else if (equal_text(text, "sealed") && artifact->role == AUX_INSTALL_ROLE_MODULE)
		artifact->encoding = AUX_INSTALL_SEALED;
	else
		return AUX_INSTALL_E_FORMAT;
	if (!aux_literal(cursor, ",\"plain_size\":") || !aux_decimal(cursor, &artifact->plain_size) ||
	    !aux_literal(cursor, ",\"cipher_size\":") || !aux_decimal(cursor, &artifact->cipher_size) ||
	    !aux_literal(cursor, ",\"cipher_sha256\":") ||
	    !aux_hex(quoted(cursor), artifact->cipher_sha256, sizeof(artifact->cipher_sha256)) ||
	    !aux_literal(cursor, ",\"wrapped_cek\":"))
		return AUX_INSTALL_E_FORMAT;
	text = quoted(cursor);
	size = artifact->plain_size;
	if (artifact->encoding == AUX_INSTALL_CHUNKED) {
		int error = aux_install_chunk_layout(size, NULL, &size);

		if (error)
			return error;
		if (!aux_hex(text, artifact->wrapped_cek, sizeof(artifact->wrapped_cek)))
			return AUX_INSTALL_E_FORMAT;
	} else {
		if (!text.data || text.size)
			return AUX_INSTALL_E_FORMAT;
		if (artifact->encoding == AUX_INSTALL_SEALED) {
			if (size > AUX_INSTALL_IETF_MAX_PLAIN)
				return AUX_INSTALL_E_LIMIT;
			size += AUX_INSTALL_SEAL_OVERHEAD;
		}
	}
	if (size != artifact->cipher_size ||
	    !aux_literal(cursor, ",\"target_partition\":"))
		return AUX_INSTALL_E_FORMAT;
	artifact->target_partition = quoted(cursor);
	if (!artifact->target_partition.data ||
	    (artifact->target_partition.size &&
	     !aux_name(artifact->target_partition, AUX_INSTALL_NAME_MAX)) ||
	    !aux_literal(cursor, ",\"image_sha256\":") ||
	    !aux_hex(quoted(cursor), artifact->image_sha256,
		      sizeof(artifact->image_sha256)) ||
	    !aux_literal(cursor, ",\"partition_bytes\":") ||
	    !aux_decimal(cursor, &artifact->partition_bytes) ||
	    !aux_literal(cursor, ",\"partition_sha256\":"))
		return AUX_INSTALL_E_FORMAT;
	text = quoted(cursor);
	if (!text.data || !aux_hex(text, artifact->partition_sha256,
			  sizeof(artifact->partition_sha256)))
		return AUX_INSTALL_E_FORMAT;
	if (raw_partition_role(artifact->role)) {
		if (!artifact->target_partition.size ||
		    artifact->partition_bytes < artifact->plain_size ||
		    (artifact->partition_bytes == artifact->plain_size &&
		     memcmp(artifact->partition_sha256, artifact->image_sha256,
			    sizeof(artifact->partition_sha256))))
			return AUX_INSTALL_E_FORMAT;
	} else if ((artifact->target_partition.size &&
		    artifact->role != AUX_INSTALL_ROLE_WINDOWS_IMAGE) ||
		   artifact->partition_bytes != artifact->plain_size ||
		   memcmp(artifact->partition_sha256, artifact->image_sha256,
			  sizeof(artifact->partition_sha256)))
		return AUX_INSTALL_E_FORMAT;
	if (!aux_literal(cursor, ",\"plain_chunk_sha256\":["))
		return AUX_INSTALL_E_FORMAT;
	if (artifact->role == AUX_INSTALL_ROLE_HASH_TREE &&
	    (artifact->encoding != AUX_INSTALL_PLAIN || artifact->target_partition.size))
		return AUX_INSTALL_E_FORMAT;
	if (aux_literal(cursor, "]"))
		return tree_read(cursor, artifact) ? AUX_INSTALL_OK : AUX_INSTALL_E_FORMAT;
	if (artifact->encoding != AUX_INSTALL_PLAIN || artifact->role == AUX_INSTALL_ROLE_HASH_TREE)
		return AUX_INSTALL_E_FORMAT;
	artifact->plain_chunk_hashes.data = cursor->data;
	do {
		if (!aux_hex(quoted(cursor), hash, sizeof(hash)))
			return AUX_INSTALL_E_FORMAT;
		artifact->plain_chunk_count++;
	} while (aux_literal(cursor, ","));
	artifact->plain_chunk_hashes.size = cursor->data - artifact->plain_chunk_hashes.data;
	size = artifact->plain_size / AUX_INSTALL_CHUNK_SIZE +
		(artifact->plain_size % AUX_INSTALL_CHUNK_SIZE != 0);
	if (size != artifact->plain_chunk_count ||
	    artifact->plain_size > AUX_INSTALL_CHUNK_SIZE || !aux_literal(cursor, "]}"))
		return AUX_INSTALL_E_FORMAT;
	return AUX_INSTALL_OK;
}

static bool tree_relation_valid(struct aux_install_bytes list, const struct aux_install_artifact *file)
{
	struct aux_cursor cursor = {list.data, list.size};
	uint64_t size = 0;
	bool reverse = file->role == AUX_INSTALL_ROLE_HASH_TREE;
	struct aux_install_bytes name = reverse ? file->name : file->hashtree.name;

	if (!reverse && aux_install_hashtree_size(file->plain_size, &size))
		return false;
	do {
		struct aux_install_artifact candidate;
		struct aux_install_bytes other;

		if (artifact_read(&cursor, &candidate))
			return false;
		other = reverse ? candidate.hashtree.name : candidate.name;
		if (name.size == other.size && !memcmp(name.data, other.data, name.size))
			return reverse ||
			       (candidate.role == AUX_INSTALL_ROLE_HASH_TREE && candidate.plain_size == size);
	} while (aux_literal(&cursor, ","));
	return false;
}

static int body_read(struct aux_cursor *cursor, struct aux_install_manifest *manifest)
{
	static struct {
		uint8_t id[AUX_INSTALL_UUID_SIZE];
		uint32_t name_offset;
		uint16_t name_size;
	} seen[AUX_INSTALL_ARTIFACT_MAX];
	struct aux_install_artifact artifact;
	const uint8_t *end;
	const uint8_t *body = cursor->data;

	if (!aux_literal(cursor, "{\"version\":1,\"install_id\":") ||
	    !aux_uuid(quoted(cursor), manifest->install_id) ||
	    !aux_literal(cursor, ",\"release_id\":"))
		return AUX_INSTALL_E_FORMAT;
	manifest->release_id = quoted(cursor);
	if (!aux_name(manifest->release_id, AUX_INSTALL_RELEASE_MAX) ||
	    !plan_read(cursor, &manifest->plan) || !aux_literal(cursor, ",\"files\":["))
		return AUX_INSTALL_E_FORMAT;
	manifest->artifacts.data = cursor->data;
	do {
		size_t index = manifest->artifact_count;
		int error;

		if (index == AUX_INSTALL_ARTIFACT_MAX)
			return AUX_INSTALL_E_LIMIT;
		error = artifact_read(cursor, &artifact);
		if (error)
			return error;
		for (size_t i = 0; i < index; i++) {
			if (!memcmp(seen[i].id, artifact.artifact_id, sizeof(seen[i].id)) ||
			    (seen[i].name_size == artifact.name.size &&
			     !memcmp(body + seen[i].name_offset, artifact.name.data, artifact.name.size)))
				return AUX_INSTALL_E_FORMAT;
		}
		memcpy(seen[index].id, artifact.artifact_id, sizeof(seen[index].id));
		if (!aux_install_name_offset_u32((size_t)(artifact.name.data - body),
					 &seen[index].name_offset))
			return AUX_INSTALL_E_LIMIT;
		seen[index].name_size = (uint16_t)artifact.name.size;
		manifest->artifact_count++;
	} while (aux_literal(cursor, ","));
	end = cursor->data;
	if (!aux_literal(cursor, "]}") || cursor->size)
		return AUX_INSTALL_E_FORMAT;
	manifest->artifacts.size = end - manifest->artifacts.data;
	{
		struct aux_cursor entries = {manifest->artifacts.data, manifest->artifacts.size};

		do {
			if (artifact_read(&entries, &artifact))
				return AUX_INSTALL_E_FORMAT;
			if ((artifact.hashtree.name.data || artifact.role == AUX_INSTALL_ROLE_HASH_TREE) &&
			    !tree_relation_valid(manifest->artifacts, &artifact))
				return AUX_INSTALL_E_FORMAT;
		} while (aux_literal(&entries, ","));
	}
	return AUX_INSTALL_OK;
}

static int manifest_verify(const void *envelope, size_t size, uint64_t floor,
	const struct aux_install_manifest_resume *resume, aux_install_key_lookup lookup,
	void *context, struct aux_install_manifest *result)
{
	struct aux_install_manifest manifest = {0};
	struct aux_cursor cursor = {envelope, size};
	uint8_t resume_install_id[AUX_INSTALL_UUID_SIZE];
	uint64_t body_size;
	bool check_resume;
	int error;

	if (!result)
		return AUX_INSTALL_E_ARGUMENT;
	*result = manifest;
	if (!envelope || !lookup)
		return AUX_INSTALL_E_ARGUMENT;
	if (size > AUX_INSTALL_MANIFEST_ENVELOPE_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (!aux_literal(&cursor, AUX_INSTALL_MANIFEST_MAGIC) ||
	    !aux_hex(aux_take(&cursor, AUX_INSTALL_KEY_ID_SIZE * 2), manifest.key_id,
		     sizeof(manifest.key_id)) ||
	    !aux_literal(&cursor, "\n") || !aux_decimal(&cursor, &manifest.version) ||
	    !manifest.version || !aux_literal(&cursor, "\n") ||
	    !aux_decimal(&cursor, &body_size) || !body_size ||
	    !aux_literal(&cursor, "\n64\n"))
		return AUX_INSTALL_E_FORMAT;
	if (body_size > AUX_INSTALL_MANIFEST_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (cursor.size != body_size + AUX_INSTALL_SIGNATURE_SIZE)
		return AUX_INSTALL_E_FORMAT;
	error = aux_signature(manifest.key_id, envelope, size - AUX_INSTALL_SIGNATURE_SIZE,
			      lookup, context);
	if (error)
		return error;
	check_resume = manifest.version <= floor;
	if (check_resume) {
		if (!resume || resume->version != manifest.version)
			return AUX_INSTALL_E_ROLLBACK;
		memcpy(resume_install_id, resume->install_id, sizeof(resume_install_id));
	}
	cursor.size = (size_t)body_size;
	error = body_read(&cursor, &manifest);
	if (error)
		return error;
	if (check_resume && memcmp(manifest.install_id, resume_install_id,
					   sizeof(resume_install_id)))
		return AUX_INSTALL_E_ROLLBACK;
	*result = manifest;
	return AUX_INSTALL_OK;
}

int aux_install_manifest_verify(const void *envelope, size_t size, uint64_t floor,
	aux_install_key_lookup lookup, void *context, struct aux_install_manifest *result)
{
	return manifest_verify(envelope, size, floor, NULL, lookup, context, result);
}

int aux_install_manifest_verify_resume(const void *envelope, size_t size, uint64_t floor,
	const struct aux_install_manifest_resume *resume, aux_install_key_lookup lookup,
	void *context, struct aux_install_manifest *result)
{
	return manifest_verify(envelope, size, floor, resume, lookup, context, result);
}

static void floor_digest(const uint8_t *record, uint8_t hash[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 sha;

	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, record, 16);
	aux_install_sha256_final(&sha, hash);
}

int aux_install_version_floor_decode(const void *record, size_t size, uint64_t *floor)
{
	const uint8_t *data = record;
	uint8_t hash[AUX_INSTALL_SHA256_SIZE];

	if (!data || !floor)
		return AUX_INSTALL_E_ARGUMENT;
	if (size != AUX_INSTALL_VERSION_FLOOR_SIZE || memcmp(data, AUX_INSTALL_VERSION_FLOOR_MAGIC, 8))
		return AUX_INSTALL_E_FORMAT;
	floor_digest(data, hash);
	if (memcmp(data + 16, hash, sizeof(hash)))
		return AUX_INSTALL_E_DIGEST;
	*floor = aux_load_be(data + 8, 8);
	return AUX_INSTALL_OK;
}

void aux_install_version_floor_encode(uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE], uint64_t floor)
{
	memcpy(record, AUX_INSTALL_VERSION_FLOOR_MAGIC, 8);
	aux_store_be(record + 8, 8, floor);
	floor_digest(record, record + 16);
}

int aux_install_manifest_artifact(const struct aux_install_manifest *manifest,
	size_t index, struct aux_install_artifact *artifact)
{
	struct aux_cursor cursor;

	if (!artifact)
		return AUX_INSTALL_E_ARGUMENT;
	*artifact = (struct aux_install_artifact){0};
	if (!manifest || index >= manifest->artifact_count || !manifest->artifacts.data)
		return AUX_INSTALL_E_ARGUMENT;
	cursor = (struct aux_cursor){manifest->artifacts.data, manifest->artifacts.size};
	for (size_t i = 0; i <= index; i++) {
		struct aux_install_artifact entry;
		int error = artifact_read(&cursor, &entry);

		if (error)
			return error;
		if (i == index) {
			*artifact = entry;
			return AUX_INSTALL_OK;
		}
		if (!aux_literal(&cursor, ","))
			return AUX_INSTALL_E_FORMAT;
	}
	return AUX_INSTALL_E_ARGUMENT;
}

int aux_install_artifact_plain_hash(const struct aux_install_artifact *artifact,
	uint32_t index, uint8_t hash[AUX_INSTALL_SHA256_SIZE])
{
	const size_t field_size = AUX_INSTALL_SHA256_SIZE * 2 + 3;
	struct aux_cursor cursor;
	size_t offset;

	if (!artifact || !hash || !artifact->plain_chunk_hashes.data ||
	    index >= artifact->plain_chunk_count || index > SIZE_MAX / field_size)
		return AUX_INSTALL_E_ARGUMENT;
	offset = (size_t)index * field_size;
	cursor = (struct aux_cursor){artifact->plain_chunk_hashes.data, artifact->plain_chunk_hashes.size};
	if (!aux_take(&cursor, offset).data ||
	    !aux_hex(quoted(&cursor), hash, AUX_INSTALL_SHA256_SIZE))
		return AUX_INSTALL_E_FORMAT;
	return AUX_INSTALL_OK;
}
