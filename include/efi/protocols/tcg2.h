/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_TCG2_H
#define EFI_PROTOCOL_TCG2_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>

#define EFI_TCG2_PROTOCOL_GUID \
	{0x607f766c, 0x7455, 0x42be, {0x93, 0x0b, 0xe4, 0xd7, 0x6d, 0xb2, 0x72, 0x0f}}
#define EFI_TCG2_FINAL_EVENTS_TABLE_GUID \
	{0x1e2ed096, 0x30e2, 0x4254, {0xbd, 0x89, 0x86, 0x3b, 0xbe, 0xf8, 0x23, 0x25}}
#define EFI_TCG2_EVENT_LOG_FORMAT_TCG_1_2 0x00000001U
#define EFI_TCG2_EVENT_LOG_FORMAT_TCG_2   0x00000002U
#define EFI_TCG2_EXTEND_ONLY             UINT64_C(0x0000000000000001)
#define EFI_TCG2_PE_COFF_IMAGE           UINT64_C(0x0000000000000010)
#define EFI_TCG2_FINAL_EVENTS_VERSION    UINT64_C(1)

typedef struct efi_tcg2_protocol efi_tcg2_protocol;

typedef struct efi_tcg2_version {
	uint8_t major;
	uint8_t minor;
} efi_tcg2_version;

typedef struct efi_tcg2_capability {
	uint8_t size;
	efi_tcg2_version structure_version;
	efi_tcg2_version protocol_version;
	uint32_t hash_algorithm_bitmap;
	uint32_t supported_event_logs;
	bool tpm_present;
	uint16_t max_command_size;
	uint16_t max_response_size;
	uint32_t manufacturer_id;
	uint32_t number_of_pcr_banks;
	uint32_t active_pcr_banks;
} efi_tcg2_capability;

typedef struct efi_tcg2_event_header {
	uint32_t header_size;
	uint16_t header_version;
	uint32_t pcr_index;
	uint32_t event_type;
} cdecl_attr_packed efi_tcg2_event_header;

typedef struct efi_tcg2_event {
	uint32_t size;
	efi_tcg2_event_header header;
	uint8_t event[1];
} cdecl_attr_packed efi_tcg2_event;

typedef struct efi_tcg2_final_events {
	uint64_t version;
	uint64_t number_of_events;
} efi_tcg2_final_events;

typedef efi_status efiapi efi_tcg2_get_capability_t(
	struct efi_tcg2_protocol *protocol, struct efi_tcg2_capability *capability);
typedef efi_status efiapi efi_tcg2_get_event_log_t(
	struct efi_tcg2_protocol *protocol, uint32_t format, uint64_t *location,
	uint64_t *last_entry, bool *truncated);
typedef efi_status efiapi efi_tcg2_hash_log_extend_event_t(
	struct efi_tcg2_protocol *protocol, uint64_t flags, uint64_t data,
	uint64_t length, struct efi_tcg2_event *event);
typedef efi_status efiapi efi_tcg2_submit_command_t(
	struct efi_tcg2_protocol *protocol, uint32_t input_size, uint8_t *input,
	uint32_t output_size, uint8_t *output);
typedef efi_status efiapi efi_tcg2_get_active_pcr_banks_t(
	struct efi_tcg2_protocol *protocol, uint32_t *banks);
typedef efi_status efiapi efi_tcg2_set_active_pcr_banks_t(
	struct efi_tcg2_protocol *protocol, uint32_t banks);
typedef efi_status efiapi efi_tcg2_get_pcr_bank_result_t(
	struct efi_tcg2_protocol *protocol, uint32_t *present, uint32_t *response);

struct efi_tcg2_protocol {
	efi_tcg2_get_capability_t *get_capability;
	efi_tcg2_get_event_log_t *get_event_log;
	efi_tcg2_hash_log_extend_event_t *hash_log_extend_event;
	efi_tcg2_submit_command_t *submit_command;
	efi_tcg2_get_active_pcr_banks_t *get_active_pcr_banks;
	efi_tcg2_set_active_pcr_banks_t *set_active_pcr_banks;
	efi_tcg2_get_pcr_bank_result_t *get_pcr_bank_result;
};

extern const efi_guid gEfiTcg2ProtocolGuid;
extern const efi_guid gEfiTcg2FinalEventsTableGuid;

static_assert(sizeof(efi_tcg2_capability) == 36, "UEFI TCG2 capability ABI");
static_assert(offsetof(efi_tcg2_capability, hash_algorithm_bitmap) == 8,
	"UEFI TCG2 hash bitmap ABI");
static_assert(offsetof(efi_tcg2_capability, tpm_present) == 16,
	"UEFI TCG2 presence ABI");
static_assert(offsetof(efi_tcg2_capability, max_command_size) == 18,
	"UEFI TCG2 command size ABI");
static_assert(offsetof(efi_tcg2_capability, manufacturer_id) == 24,
	"UEFI TCG2 manufacturer ABI");
static_assert(offsetof(efi_tcg2_capability, active_pcr_banks) == 32,
	"UEFI TCG2 PCR bitmap ABI");
static_assert(sizeof(efi_tcg2_event_header) == 14, "UEFI TCG2 event header ABI");
static_assert(offsetof(efi_tcg2_event, event) == 18, "UEFI TCG2 event ABI");
static_assert(sizeof(efi_tcg2_protocol) == 7 * sizeof(void *), "UEFI TCG2 protocol ABI");

#endif
