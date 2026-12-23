// SPDX-License-Identifier: LGPL-3.0-or-later
#include <auxinstall/bind.h>
#include <auxinstall/crypto-params.h>
#include <auxinstall/hashtree.h>
#include <auxinstall/provider.h>
#include <auxinstall/service.h>
#include <monocypher-ed25519.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "auxinstall-vectors.h"

static unsigned checks, failures;

static void check(int ok, const char *test)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL auxinstall: %s\n", test);
	}
}

static void hash(const void *data, size_t size, uint8_t out[32])
{
	struct aux_install_sha256 sha;

	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, data, size);
	aux_install_sha256_final(&sha, out);
}

static int lookup(void *context, const uint8_t id[8], uint8_t public_key[32])
{
	uint8_t digest[32];

	hash(context, 32, digest);
	if (memcmp(id, digest, 8))
		return AUX_INSTALL_E_KEY;
	memcpy(public_key, context, 32);
	return AUX_INSTALL_OK;
}

static void resign(uint8_t *buffer, size_t size, const uint8_t *seed)
{
	uint8_t key[64], public_key[32], copy[32];

	memcpy(copy, seed, sizeof(copy));
	crypto_ed25519_key_pair(key, public_key, copy);
	crypto_ed25519_sign(buffer + size - 64, key, buffer, size - 64);
	crypto_wipe(key, sizeof(key));
}

static const struct aux_install_bind_floor bind_floor = {
	.auxos_meta_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.auxos_meta_index = 4,
	.slot_manifest_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.slot_manifest_install_id_index = 2,
};

static const struct aux_install_bind_floor slot_bind_floor = {
	.auxos_meta_state = AUX_INSTALL_BIND_FLOOR_ABSENT,
	.auxos_meta_index = 0,
	.slot_manifest_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.slot_manifest_install_id_index = 4,
};

static const struct aux_install_bind_floor absent_floors = {
	.auxos_meta_state = AUX_INSTALL_BIND_FLOOR_ABSENT,
	.slot_manifest_state = AUX_INSTALL_BIND_FLOOR_ABSENT,
};

static const struct aux_install_bind_floor lagging_meta_floor = {
	.auxos_meta_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.auxos_meta_index = 2,
	.slot_manifest_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.slot_manifest_install_id_index = 10,
};

static const struct aux_install_bind_floor failed_meta_floor = {
	.auxos_meta_state = AUX_INSTALL_BIND_FLOOR_ERROR,
	.slot_manifest_state = AUX_INSTALL_BIND_FLOOR_VALID,
	.slot_manifest_install_id_index = 4,
};

#define VERIFY(data, size, floor) \
	aux_install_manifest_verify(data, size, floor, lookup, (void *)v_manifest_public, &manifest)
#define BIND(data, size, now) \
	aux_install_bind_verify(data, size, v_serial, sizeof(v_serial), now, \
				&bind_floor, lookup, (void *)v_binding_public, &binding)
#define BIND_WITH_FLOOR(data, size, now, floor) \
	aux_install_bind_verify(data, size, v_serial, sizeof(v_serial), now, \
				floor, lookup, (void *)v_binding_public, &binding)

static void signatures(void)
{
	struct aux_install_manifest manifest;
	struct aux_install_artifact file;
	struct aux_install_bind binding;
	static uint8_t damaged[sizeof(v_manifest)];
	uint8_t bind[sizeof(v_persistent_record)];
	static char forged[sizeof(v_manifest) + AUX_INSTALL_RELEASE_MAX + 64];
	static char body[sizeof(forged)];
	const char *release;
	size_t prefix, body_size;
	int n;

	check(!VERIFY(v_manifest, sizeof(v_manifest), 6) && manifest.version == 7 &&
	      manifest.plan.userdata_mode == AUX_INSTALL_USERDATA_KEEP &&
	      manifest.plan.default_boot == AUX_INSTALL_BOOT_AUXILIARYOS &&
	      !memcmp(manifest.install_id, v_install_id, 16) && manifest.artifact_count == 5,
	      "signed manifest and plan");
	check(!aux_install_manifest_artifact(&manifest, 0, &file) &&
	      !memcmp(file.artifact_id, v_wrap_0_artifact_id, 16) &&
	      !memcmp(file.wrapped_cek, v_wrap_0_wrapped, 60) &&
	      !memcmp(file.cipher_sha256, v_cipher_sha256, 32) &&
	      file.partition_bytes == file.plain_size + 4096 &&
	      file.cipher_size == 2 * AUX_INSTALL_CHUNK_SIZE + 37 + 3 * AUX_INSTALL_TAG_SIZE,
	      "first signed artifact");
	check(!aux_install_manifest_artifact(&manifest, 2, &file) &&
	      file.role == AUX_INSTALL_ROLE_MODULE && file.encoding == AUX_INSTALL_SEALED &&
	      file.partition_bytes == file.plain_size &&
	      !memcmp(file.partition_sha256, file.image_sha256, AUX_INSTALL_SHA256_SIZE),
	      "signed sealed module");
	check(!aux_install_manifest_artifact(&manifest, 3, &file) &&
	      file.role == AUX_INSTALL_ROLE_WINDOWS_IMAGE &&
	      file.hashtree.leaf_size == AUX_INSTALL_HASHTREE_LEAF_SIZE &&
	      file.hashtree.name.size == sizeof("install.wim.hashtree") - 1 &&
	      !memcmp(file.hashtree.root, v_three_leaves_root, 32), "signed hash tree reference");
	check(!aux_install_manifest_artifact(&manifest, 4, &file) &&
	      file.role == AUX_INSTALL_ROLE_HASH_TREE && !file.target_partition.size,
	      "tree artifact has a dedicated non-write role");
	check(VERIFY(v_orphan_tree, sizeof(v_orphan_tree), 0) == AUX_INSTALL_E_FORMAT,
	      "signed orphan hash tree rejected");
	check(VERIFY(v_overlapping_tree, sizeof(v_overlapping_tree), 0) == AUX_INSTALL_E_FORMAT,
	      "signed file cannot use both kinds of leaf digest");
	check(VERIFY(v_missing_partition_fields, sizeof(v_missing_partition_fields), 0) ==
	      AUX_INSTALL_E_FORMAT, "missing image or partition field rejected");
	check(VERIFY(v_wrong_partition_field_order, sizeof(v_wrong_partition_field_order), 0) ==
	      AUX_INSTALL_E_FORMAT, "partition fields must stay in order");
	check(VERIFY(v_partition_bytes_too_small, sizeof(v_partition_bytes_too_small), 0) ==
	      AUX_INSTALL_E_FORMAT, "partition smaller than image rejected");
	check(VERIFY(v_nonraw_partition_metadata, sizeof(v_nonraw_partition_metadata), 0) ==
	      AUX_INSTALL_E_FORMAT, "non-raw partition metadata must match image");
	check(!VERIFY(v_windows_target_partition, sizeof(v_windows_target_partition), 0),
	      "windows image may name a target partition");
	check(VERIFY(v_nonraw_target_partition, sizeof(v_nonraw_target_partition), 0) ==
	      AUX_INSTALL_E_FORMAT, "other non-raw roles reject a target partition");
	check(VERIFY(v_raw_same_size_digest, sizeof(v_raw_same_size_digest), 0) ==
	      AUX_INSTALL_E_FORMAT, "raw same-size partition digest must match image");
	check(VERIFY(v_ram_image_role, sizeof(v_ram_image_role), 0) == AUX_INSTALL_E_FORMAT,
	      "ram image is not a manifest artifact");
	check(VERIFY(v_large_plain_without_tree, sizeof(v_large_plain_without_tree), 0) ==
	      AUX_INSTALL_E_FORMAT, "large plain artifact requires a hash tree");
	check(VERIFY(v_plain_over_1m_without_tree, sizeof(v_plain_over_1m_without_tree), 0) ==
	      AUX_INSTALL_E_FORMAT, "plain artifact at 1 MiB plus one requires a hash tree");
	check(!VERIFY(v_chunked_over_16m, sizeof(v_chunked_over_16m), 0),
	      "chunked artifact above 16 MiB is not limited by hash-tree size");
	check(!VERIFY(v_hashtree_16m_under, sizeof(v_hashtree_16m_under), 0),
	      "hash tree just below 16 MiB is accepted");
	check(VERIFY(v_hashtree_16m_over, sizeof(v_hashtree_16m_over), 0) ==
	      AUX_INSTALL_E_FORMAT, "hash tree above 16 MiB is rejected");
	check(VERIFY(v_manifest_limit_under, sizeof(v_manifest_limit_under), 0) ==
	      AUX_INSTALL_E_FORMAT, "256 KiB manifest boundary reaches parsing");
	check(VERIFY(v_manifest_limit_over, sizeof(v_manifest_limit_over), 0) ==
	      AUX_INSTALL_E_LIMIT, "manifest over 256 KiB rejected before parsing");
	check(VERIFY(v_manifest, sizeof(v_manifest), 7) == AUX_INSTALL_E_ROLLBACK,
	      "version floor");
	check(VERIFY(v_manifest, sizeof(v_manifest) - 1, 0) == AUX_INSTALL_E_FORMAT,
	      "truncated envelope");
	memcpy(damaged, v_manifest, sizeof(damaged));
	damaged[sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1] =
		damaged[sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1] == '0' ? '1' : '0';
	check(VERIFY(damaged, sizeof(damaged), 0) == AUX_INSTALL_E_KEY, "unknown key id");
	memcpy(damaged, v_manifest, sizeof(damaged));
	damaged[sizeof(damaged) - 1] ^= 1;
	check(VERIFY(damaged, sizeof(damaged), 0) == AUX_INSTALL_E_SIGNATURE && !manifest.artifact_count,
	      "tampered manifest signature clears output");

	memcpy(damaged, v_manifest, sizeof(damaged) - 64);
	damaged[sizeof(damaged) - 64] = 0;
	release = strstr((const char *)damaged, "test-release");
	if (release) {
		prefix = (size_t)(release - (const char *)damaged);
		memcpy(body, damaged, prefix);
		memset(body + prefix, 'x', AUX_INSTALL_RELEASE_MAX + 1);
		strcpy(body + prefix + AUX_INSTALL_RELEASE_MAX + 1, release + strlen("test-release"));
		release = strchr(body, '{');
		body_size = strlen(release);
		n = snprintf(forged, sizeof(forged), "%.*s7\n%zu\n64\n%s",
			     (int)(sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1 + 17),
			     (const char *)v_manifest, body_size, release);
		resign((uint8_t *)forged, (size_t)n + 64, v_manifest_seed);
	}
	check(release && VERIFY(forged, (size_t)n + 64, 0) == AUX_INSTALL_E_FORMAT,
	      "signed overlong release id");
	n = snprintf(forged, sizeof(forged), "%.*s18446744073709551616\n1\n64\nx",
		     (int)(sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1 + 17), (const char *)v_manifest);
	resign((uint8_t *)forged, (size_t)n + 64, v_manifest_seed);
	check(VERIFY(forged, (size_t)n + 64, 0) == AUX_INSTALL_E_FORMAT, "u64 parse overflow");

	check(!BIND(v_bind_record, sizeof(v_bind_record), VECTOR_EXPIRES - 1) &&
	      binding.image_kind == AUX_INSTALL_IMAGE_RAM_INSTALLER &&
	      !memcmp(binding.stage2_artifact_id, v_seal_1_artifact_id, 16) &&
	      !memcmp(binding.install_id, v_install_id, 16), "ram installer binding");
	check(!BIND_WITH_FLOOR(v_bind_record, sizeof(v_bind_record), VECTOR_EXPIRES - 1,
			      &absent_floors) &&
	      binding.image_kind == AUX_INSTALL_IMAGE_RAM_INSTALLER,
	      "a new device accepts a ram installer without persistent floor state");
	check(BIND(v_bind_record, sizeof(v_bind_record), VECTOR_EXPIRES) == AUX_INSTALL_E_EXPIRED,
	      "expiry is exclusive");
	check(BIND(v_bind_record, sizeof(v_bind_record), 0) == AUX_INSTALL_E_EXPIRED,
	      "offline installer rejects invalid RTC");
	check(!BIND(v_persistent_record, sizeof(v_persistent_record), 0) &&
	      binding.image_kind == AUX_INSTALL_IMAGE_PERSISTENT, "persistent ignores invalid RTC");
	check(!BIND(v_persistent_record, sizeof(v_persistent_record), UINT64_MAX),
	      "persistent ignores time at sentinel");
	check(BIND(v_bind_record, sizeof(v_bind_record) - 1, VECTOR_EXPIRES - 1) ==
	      AUX_INSTALL_E_FORMAT, "truncated binding TLV");
	memcpy(bind, v_persistent_record, sizeof(bind));
	bind[8 + 6 + 12 + 4 + sizeof(v_serial) + 20 + 4 + sizeof("test-release") - 1 + 4] = 0;
	resign(bind, sizeof(bind), v_binding_seed);
	check(BIND(bind, sizeof(bind), 0) == AUX_INSTALL_E_FORMAT, "signed persistent expiry must be sentinel");
	check(aux_install_bind_verify(v_bind_record, sizeof(v_bind_record), "other", 5,
				     VECTOR_EXPIRES - 1, &bind_floor, lookup,
				     (void *)v_binding_public, &binding) ==
	      AUX_INSTALL_E_BINDING, "wrong board serial");
	check(aux_install_bind_verify(v_persistent_low_record, sizeof(v_persistent_low_record),
				     v_serial, sizeof(v_serial), 0, &bind_floor, lookup,
				     (void *)v_binding_public, &binding) == AUX_INSTALL_E_ROLLBACK,
	      "persistent binding below auxos_meta floor rejected");
	check(aux_install_bind_verify(v_persistent_low_record, sizeof(v_persistent_low_record),
				     v_serial, sizeof(v_serial), 0, &slot_bind_floor, lookup,
				     (void *)v_binding_public, &binding) == AUX_INSTALL_E_ROLLBACK,
	      "persistent binding below slot manifest floor rejected");
	check(aux_install_bind_verify(v_persistent_low_record, sizeof(v_persistent_low_record),
				     v_serial, sizeof(v_serial), 0, &lagging_meta_floor, lookup,
				     (void *)v_binding_public, &binding) == AUX_INSTALL_E_ROLLBACK,
	      "the higher slot floor wins when metadata is behind");
	check(aux_install_bind_verify(v_persistent_record, sizeof(v_persistent_record),
				     v_serial, sizeof(v_serial), 0, &failed_meta_floor, lookup,
				     (void *)v_binding_public, &binding) == AUX_INSTALL_E_ROLLBACK,
	      "a floor read failure rejects even when the other source is valid");
	check(aux_install_bind_verify(v_persistent_record, sizeof(v_persistent_record),
				     v_serial, sizeof(v_serial), 0, &absent_floors, lookup,
				     (void *)v_binding_public, &binding) == AUX_INSTALL_E_ROLLBACK,
	      "an absent floor requires an explicit zero floor record");
#if SIZE_MAX > UINT32_MAX
	{
		uint32_t offset;

		check(aux_install_name_offset_u32(UINT32_MAX, &offset) && offset == UINT32_MAX,
		      "maximum 32-bit name offset accepted");
		check(!aux_install_name_offset_u32((size_t)UINT32_MAX + 1, &offset),
		      "name offset overflow rejected");
	}
#endif
}

static void rollback_policy(void)
{
	struct aux_install_manifest manifest;
	struct aux_install_manifest_resume journal = {.version = VECTOR_VERSION};
	uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE];
	uint64_t floor = 0;

	aux_install_version_floor_encode(record, VECTOR_VERSION);
	check(!memcmp(record, v_floor_record, sizeof(record)) &&
	      !aux_install_version_floor_decode(record, sizeof(record), &floor) &&
	      floor == VECTOR_VERSION, "durable floor record round trip");
	record[15] ^= 1;
	check(aux_install_version_floor_decode(record, sizeof(record), &floor) == AUX_INSTALL_E_DIGEST &&
	      floor == VECTOR_VERSION, "corrupt version floor leaves output unchanged");
	memcpy(journal.install_id, v_install_id, sizeof(journal.install_id));
	check(!aux_install_manifest_verify_resume(v_manifest, sizeof(v_manifest), floor, &journal,
						  lookup, (void *)v_manifest_public, &manifest),
	      "journal identity allows exact resume at the floor");
	check(aux_install_manifest_verify(v_manifest, sizeof(v_manifest), floor,
					 lookup, (void *)v_manifest_public, &manifest) ==
			 AUX_INSTALL_E_ROLLBACK,
		      "new install at the floor rejects without a resume record");
	journal.install_id[0] ^= 1;
	check(aux_install_manifest_verify_resume(v_manifest, sizeof(v_manifest), floor, &journal,
						 lookup, (void *)v_manifest_public, &manifest) ==
	      AUX_INSTALL_E_ROLLBACK, "different journal id cannot resume at the floor");
	memcpy(journal.install_id, v_install_id, sizeof(journal.install_id));
	journal.version--;
	check(aux_install_manifest_verify_resume(v_manifest, sizeof(v_manifest), floor, &journal,
						 lookup, (void *)v_manifest_public, &manifest) ==
	      AUX_INSTALL_E_ROLLBACK, "different journal version cannot resume at the floor");
}

static void key_and_aead(void)
{
	uint8_t stage[32], wrap[32], cek[32], plain[sizeof(v_seal_1_plain)], digest[32];
	uint64_t chunks, size;

	check(!aux_install_derive_key(stage, AUX_INSTALL_KEY_STAGE2, v_release_key, v_install_id,
				      v_serial, sizeof(v_serial)) && !memcmp(stage, v_stage_key, 32),
	      "HKDF stage key");
	check(!aux_install_derive_key(wrap, AUX_INSTALL_KEY_CEK_WRAP, v_release_key, v_install_id,
				      v_serial, sizeof(v_serial)) && !memcmp(wrap, v_wrap_key, 32),
	      "HKDF wrap key");
	check(aux_install_derive_key(wrap, AUX_INSTALL_KEY_CEK_WRAP, v_release_key, v_install_id,
				     v_serial, UINT16_MAX + (size_t)1) == AUX_INSTALL_E_LIMIT,
	      "HKDF serial length overflow");
	check(memcmp(v_wrap_0_wrapped, v_wrap_1_wrapped, AUX_INSTALL_NONCE_SIZE),
	      "two CEK wraps share a key and use distinct nonces");
	check(!aux_install_cek_open(cek, wrap, v_install_id, v_wrap_0_artifact_id, v_wrap_0_wrapped) &&
	      !memcmp(cek, v_wrap_0_cek, 32), "first CEK");
	check(!aux_install_cek_open(cek, wrap, v_install_id, v_wrap_1_artifact_id, v_wrap_1_wrapped) &&
	      !memcmp(cek, v_wrap_1_cek, 32), "second CEK");
	check(aux_install_cek_open(cek, wrap, v_install_id, v_wrap_0_artifact_id, v_wrap_1_wrapped) ==
	      AUX_INSTALL_E_AUTH && !memcmp(cek, v_wrap_1_cek, 32), "CEK substitution");
	hash(v_seal_1_sealed, sizeof(v_seal_1_sealed), digest);
	check(!aux_install_seal_open(plain, sizeof(v_seal_1_plain), stage, AUX_INSTALL_SEAL_STAGE2,
				     v_seal_1_artifact_id, v_seal_1_sealed, sizeof(v_seal_1_sealed)) &&
	      !memcmp(plain, v_seal_1_plain, sizeof(v_seal_1_plain)), "stage2 seal");
	check(!aux_install_seal_open(plain, sizeof(v_seal_2_plain), stage, AUX_INSTALL_SEAL_MODULE,
				     v_seal_2_artifact_id, v_seal_2_sealed, sizeof(v_seal_2_sealed)) &&
	      !memcmp(plain, v_seal_2_plain, sizeof(v_seal_2_plain)), "module seal");
	check(aux_install_seal_open(plain, sizeof(v_seal_2_plain), stage, AUX_INSTALL_SEAL_STAGE2,
				    v_seal_2_artifact_id, v_seal_2_sealed, sizeof(v_seal_2_sealed)) ==
	      AUX_INSTALL_E_AUTH, "seal type substitution");
	check(!aux_install_chunk_layout(0, &chunks, &size) && chunks == 1 && size == 16 &&
	      !aux_install_chunk_open(NULL, 0, v_wrap_1_cek, v_wrap_1_artifact_id, 0, 0,
				      v_empty, sizeof(v_empty)), "empty authenticated chunk");
	check(aux_install_chunk_layout(UINT64_MAX, NULL, NULL) == AUX_INSTALL_E_LIMIT,
	      "cipher size overflow");
}

static void hashtrees(void)
{
	const size_t leaf_size = AUX_INSTALL_HASHTREE_LEAF_SIZE;
	struct aux_install_hashtree_ref ref = {.leaf_size = leaf_size};
	struct aux_install_hashtree tree;
	uint8_t damaged[sizeof(v_three_leaves_tree)];
	uint8_t *data = malloc(leaf_size);

	check(data != NULL, "allocate hash tree leaf fixture");
	if (!data)
		return;
	memcpy(ref.root, v_one_leaf_root, sizeof(ref.root));
	check(!aux_install_hashtree_open(v_one_leaf_tree, sizeof(v_one_leaf_tree), 37, &ref, &tree) &&
	      tree.leaf_count == 1, "one-leaf tree uses the leaf as root");
	for (size_t i = 0; i < 37; i++)
		data[i] = i % 251;
	check(!aux_install_hashtree_leaf_verify(&tree, 0, data, 37), "one short leaf authenticates");
	memcpy(ref.root, v_three_leaves_root, sizeof(ref.root));
	check(!aux_install_hashtree_open(v_three_leaves_tree, sizeof(v_three_leaves_tree),
					 leaf_size * 2 + 37, &ref, &tree) &&
	      tree.leaf_count == 3, "three-leaf tree promotes the odd leaf");
	for (uint32_t leaf = 0; leaf < 3; leaf++) {
		size_t size = leaf == 2 ? 37 : leaf_size;

		for (size_t i = 0; i < size; i++)
			data[i] = (i + leaf) % 251;
		check(!aux_install_hashtree_leaf_verify(&tree, leaf, data, size), "leaf digest matches");
	}
	data[36] ^= 1;
	check(aux_install_hashtree_leaf_verify(&tree, 2, data, 37) == AUX_INSTALL_E_DIGEST,
	      "changed short leaf fails verification");
	check(aux_install_hashtree_leaf_verify(&tree, 2, data, 36) == AUX_INSTALL_E_FORMAT,
	      "truncated short leaf fails");
	check(aux_install_hashtree_open(v_three_leaves_tree, sizeof(v_three_leaves_tree) - 1,
					leaf_size * 2 + 37, &ref, &tree) == AUX_INSTALL_E_FORMAT,
	      "truncated tree rejected");
	memcpy(damaged, v_three_leaves_tree, sizeof(damaged));
	damaged[sizeof(damaged) - 1] ^= 1;
	check(aux_install_hashtree_open(damaged, sizeof(damaged), leaf_size * 2 + 37, &ref, &tree) ==
	      AUX_INSTALL_E_DIGEST && !tree.leaves, "corrupt leaf hash changes the root");
	damaged[24] ^= 1;
	check(aux_install_hashtree_open(damaged, sizeof(damaged), leaf_size * 2 + 37, &ref, &tree) ==
	      AUX_INSTALL_E_FORMAT, "hash tree leaf count matches declared size");
	free(data);
}

static void chunk_files(const char *path)
{
	static const uint8_t *const hashes[] = {v_chunk_hash_0, v_chunk_hash_1, v_chunk_hash_2};
	const size_t block = AUX_INSTALL_CHUNK_SIZE;
	const size_t width = block + 16;
	const size_t total = block * 2 + 37;
	uint8_t *cipher = malloc(width * 2 + 53), *plain = malloc(block);
	FILE *fixture = fopen(path, "rb");
	uint8_t digest[32];
	size_t i, bytes = 0;

	if (fixture && cipher)
		bytes = fread(cipher, 1, width * 2 + 53, fixture);
	check(cipher && plain && fixture && bytes == width * 2 + 53 && fgetc(fixture) == EOF,
	      "three-chunk fixture length");
	if (fixture)
		fclose(fixture);
	if (!plain || !cipher || bytes != width * 2 + 53)
		goto done;
	hash(cipher, bytes, digest);
	check(!memcmp(digest, v_cipher_sha256, 32), "whole ciphertext digest");
	for (i = 0; i < 3; i++) {
		size_t length = i == 2 ? 37 : block;

		hash(cipher + i * width, length + 16, digest);
		check(!memcmp(digest, hashes[i], 32), "ciphertext chunk digest");
		check(!aux_install_chunk_open(plain, length, v_wrap_0_cek, v_wrap_0_artifact_id,
					      total, i, cipher + i * width, length + 16),
		      "open complete or final chunk");
		size_t j;

		for (j = 0; j < length && plain[j] == (j + i) % 251; j++)
			;
		check(j == length, "Python and C agree on plaintext bytes");
	}
	memset(plain, 0xa5, block);
	check(aux_install_chunk_open(plain, block, v_wrap_0_cek, v_wrap_0_artifact_id,
				     total, 0, cipher + width, width) == AUX_INSTALL_E_AUTH &&
	      plain[0] == 0xa5 && plain[block - 1] == 0xa5, "reordered chunk never exposes plaintext");
	check(aux_install_chunk_open(plain, 37, v_wrap_0_cek, v_wrap_0_artifact_id,
				     total, 2, cipher + 2 * width, 52) == AUX_INSTALL_E_FORMAT,
	      "truncated final chunk");
	check(aux_install_chunk_open(plain, block, v_wrap_0_cek, v_wrap_0_artifact_id,
				     block, 0, cipher, width) == AUX_INSTALL_E_AUTH,
	      "shorter total length cannot authenticate");
done:
	free(cipher);
	free(plain);
}

struct fake_transport {
	const uint8_t *data;
	size_t size, offset, reads;
	uint64_t now;
	int error;
};

static uint64_t fake_clock(void *context)
{
	struct fake_transport *stream = context;

	return stream->now;
}

static int fake_read(void *context, void *buffer, size_t size, uint64_t deadline, size_t *count)
{
	struct fake_transport *stream = context;
	size_t left = stream->size - stream->offset;

	stream->reads++;
	if (stream->error || stream->now >= deadline)
		return AUX_PROVIDER_E_TIMEOUT;
	if (size > left)
		size = left;
	if (size > 3)
		size = 3;
	memcpy(buffer, stream->data + stream->offset, size);
	stream->offset += size;
	*count = size;
	return AUX_PROVIDER_OK;
}

static void provider(void)
{
	static const struct {
		const uint8_t *bytes;
		uint16_t type;
	} frames[] = {
		{v_hello, AUX_PROVIDER_HELLO}, {v_hello_reply, AUX_PROVIDER_HELLO_REPLY},
		{v_files, AUX_PROVIDER_FILES}, {v_open, AUX_PROVIDER_OPEN}, {v_read, AUX_PROVIDER_READ},
		{v_read_reply_more, AUX_PROVIDER_READ_REPLY}, {v_read_reply_last, AUX_PROVIDER_READ_REPLY},
		{v_error, AUX_PROVIDER_ERROR},
	};
	struct aux_provider_frame_header header;
	struct aux_provider_hello hello, common;
	struct fake_transport stream = {v_hello, sizeof(v_hello), 0, 0, 1, 0};
	struct aux_provider_transport transport = {.context = &stream, .read = fake_read,
						   .clock = fake_clock};
	uint8_t bytes[16], payload[sizeof(v_hello) - 16];
	size_t reads;

	for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); i++) {
		check(!aux_provider_header_decode(&header, frames[i].bytes, AUX_PROVIDER_DEFAULT_MAX_FRAME) &&
		      header.type == frames[i].type, "parse Python provider frame header");
		aux_provider_header_encode(&header, bytes);
		check(!memcmp(bytes, frames[i].bytes, 16), "provider wire bytes round trip");
	}
	check(!aux_provider_read_frame(&transport, &header, payload, sizeof(payload)) &&
	      !memcmp(payload, v_hello + 16, sizeof(payload)),
	      "provider accepts short successful transport reads");
	check(!aux_provider_hello_decode(&hello, payload, sizeof(payload)) &&
	      !aux_provider_hello_negotiate(&hello, &hello, &common) && common.features == 7 &&
	      !aux_provider_hello_encode(&common, bytes, sizeof(bytes)) &&
	      !memcmp(bytes, payload, sizeof(bytes)), "HELLO negotiation and encoding");
	check(!aux_provider_files_validate_json(v_files + 16, sizeof(v_files) - 16) &&
	      aux_provider_files_validate_json(v_files + 16, sizeof(v_files) - 17) ==
	      AUX_PROVIDER_E_PROTOCOL, "FILES table and truncated JSON");
	memcpy(bytes, v_read_reply_more, sizeof(bytes));
	bytes[6] &= ~AUX_PROVIDER_FLAG_REPLY;
	check(aux_provider_header_decode(&header, bytes, AUX_PROVIDER_DEFAULT_MAX_FRAME) ==
	      AUX_PROVIDER_E_PROTOCOL, "missing reply flag");
	check(aux_provider_read_frame(&transport, &header, payload, sizeof(payload)) ==
	      AUX_PROVIDER_E_IO, "EOF maps to EIO");
	reads = stream.reads;
	check(aux_provider_read_frame(&transport, &header, payload, sizeof(payload)) ==
	      AUX_PROVIDER_E_IO && reads == stream.reads, "EOF persists without further reads");
	transport.failed = 0;
	stream.error = 1;
	check(aux_provider_read_frame(&transport, &header, payload, sizeof(payload)) ==
	      AUX_PROVIDER_E_IO && transport.failed, "timeout poisons provider stream");
}

static void provider_requests(void)
{
	static const uint8_t empty_eof[] = {
		'A', 'U', 'X', 'P', 7, 0, AUX_PROVIDER_FLAG_REPLY, 0,
		7, 0, 0, 0, 0, 0, 0, 0,
	};
	struct aux_provider_requests requests = {.last_id = 6};
	struct aux_provider_frame_header header;
	struct fake_transport stream = {v_read_reply_more, sizeof(v_read_reply_more), 0, 0, 1, 0};
	struct aux_provider_transport transport = {.context = &stream, .read = fake_read,
						   .clock = fake_clock, .timeout_ms = 10};
	uint8_t payload[16];
	uint32_t id, other;
	int complete;

	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_READ, 10, &id) &&
	      id == 7, "assign request id");
	for (size_t i = 1; i < AUX_PROVIDER_MAX_IN_FLIGHT; i++)
		check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_STAT, 0, &other),
		      "reserve a pending slot");
	check(aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_STAT, 0, &other) ==
	      AUX_PROVIDER_E_BUSY, "pending request limit");
	check(!aux_provider_read_reply(&requests, &transport, &header, payload,
					 sizeof(payload), &complete) &&
	      !complete && header.request_id == 7, "accept pending READ fragment");
	stream.data = v_read_reply_last;
	stream.size = sizeof(v_read_reply_last);
	stream.offset = 0;
	check(!aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) &&
	      complete, "final READ completes the byte count");
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_OPEN, 0, &other) &&
	      other == 11, "reclaimed slot gets a fresh id");
	stream.offset = 0;
	check(aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) ==
	      AUX_PROVIDER_E_PROTOCOL && transport.failed, "duplicate reply to a retired id closes stream");

	requests = (struct aux_provider_requests){.last_id = 6};
	transport.failed = 0;
	stream.data = empty_eof;
	stream.size = sizeof(empty_eof);
	stream.offset = 0;
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_READ, 10, &id),
	      "start a read that reaches EOF before any data");
	check(!aux_provider_read_reply(&requests, &transport, &header, payload,
					 sizeof(payload), &complete) && complete,
	      "empty final READ reply is legal at EOF");

	requests = (struct aux_provider_requests){.last_id = 6};
	transport.failed = 0;
	stream.data = v_read_reply_last;
	stream.size = sizeof(v_read_reply_last);
	stream.offset = 0;
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_READ, 10, &id),
	      "start a read for premature-final test");
	stream.offset = 0;
	check(aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) ==
	      AUX_PROVIDER_E_PROTOCOL && !complete, "short final read already exceeds EOF allowance");

	requests = (struct aux_provider_requests){.last_id = 6};
	transport.failed = 0;
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_READ, 10, &id),
	      "start a read for partial error test");
	stream.data = v_read_reply_more;
	stream.size = sizeof(v_read_reply_more);
	stream.offset = 0;
	check(!aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) &&
	      !complete, "receive first part before ERROR");
	stream.data = v_error;
	stream.size = sizeof(v_error);
	stream.offset = 0;
	check(!aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) &&
	      complete && header.type == AUX_PROVIDER_ERROR && !transport.failed,
	      "matching ERROR terminates partial read without closing stream");
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_OPEN, 0, &other) &&
	      other == 8, "request-level ERROR retires only its request");

	requests = (struct aux_provider_requests){.last_id = 6};
	transport.failed = 0;
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_READ, 10, &id),
	      "start a read for deadline test");
	stream.data = v_read_reply_more;
	stream.size = sizeof(v_read_reply_more);
	stream.offset = 0;
	stream.now = 10;
	check(!aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) &&
	      !complete, "accept fragment before absolute deadline");
	stream.data = v_read_reply_last;
	stream.size = sizeof(v_read_reply_last);
	stream.offset = 0;
	stream.now = 11;
	check(aux_provider_read_reply(&requests, &transport, &header, payload, sizeof(payload), &complete) ==
	      AUX_PROVIDER_E_IO && transport.failed && !stream.offset,
	      "READ fragments do not extend deadline");

	requests = (struct aux_provider_requests){.last_id = UINT32_MAX - 1};
	transport.failed = 0;
	check(!aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_STAT, 0, &id) &&
	      id == UINT32_MAX, "allocator can issue the terminal request id");
	requests = (struct aux_provider_requests){.last_id = UINT32_MAX};
	check(aux_provider_request_begin(&requests, &transport, AUX_PROVIDER_STAT, 0, &id) ==
	      AUX_PROVIDER_E_LIMIT, "allocator refuses request id reuse at UINT32_MAX");
}

static void service(void)
{
	static const char *const args[] = {"resume", "--manifest", "AUXINSTALL1.manifest", "--json"};
	static const char *const bad[] = {"install", "--manifest", "../AUXINSTALL1.manifest"};
	const char query[] =
		"{\"op\":\"status\",\"v\":1,\"install_id\":\"00112233-4455-6677-8899-aabbccddeeff\"}\n";
	struct aux_install_command_request command;
	struct aux_install_status_query status;

	check(!aux_install_command_parse(4, args, &command) &&
	      command.command == AUX_INSTALL_COMMAND_RESUME && command.flags == AUX_INSTALL_COMMAND_JSON,
	      "resume command parsing");
	check(aux_install_command_parse(3, bad, &command) == AUX_INSTALL_E_FORMAT, "reject manifest paths");
	check(!aux_install_status_query_parse(query, sizeof(query) - 1, &status) &&
	      status.install_id_length == 36, "status query UUID");
}

int main(int argc, char **argv)
{
	signatures();
	rollback_policy();
	key_and_aead();
	hashtrees();
	provider();
	provider_requests();
	service();
	if (argc > 1)
		chunk_files(!strcmp(argv[1], "--test") ? "/auxinstall-chunks.aead" : argv[1]);
	printf("auxinstall: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
