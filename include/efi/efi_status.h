//
// Created by bigfoot on 2023/4/1.
//

#ifndef EFI_WRAPPER_STATUS_H
#define EFI_WRAPPER_STATUS_H
#ifndef _ASM_FILE
#include"efi_types.h"
#include<assert.h>
#endif
#define return_error(code) unlikely(code!=return_success)
#define efi_error(code) unlikely(code!=efi_success)
#ifdef _ASM_FILE
#define MAX_BIT (((1<<(BIT_LEN-1))))
#else
#define MAX_BIT ((uintn_t)((1ULL<<(BIT_LEN-1))))
#endif
#define RETURN_SUCCESS               0
#define RETURN_LOAD_ERROR            (MAX_BIT|1)
#define RETURN_INVALID_PARAMETER     (MAX_BIT|2)
#define RETURN_UNSUPPORTED           (MAX_BIT|3)
#define RETURN_BAD_BUFFER_SIZE       (MAX_BIT|4)
#define RETURN_BUFFER_TOO_SMALL      (MAX_BIT|5)
#define RETURN_NOT_READY             (MAX_BIT|6)
#define RETURN_DEVICE_ERROR          (MAX_BIT|7)
#define RETURN_WRITE_PROTECTED       (MAX_BIT|8)
#define RETURN_OUT_OF_RESOURCES      (MAX_BIT|9)
#define RETURN_VOLUME_CORRUPTED      (MAX_BIT|10)
#define RETURN_VOLUME_FULL           (MAX_BIT|11)
#define RETURN_NO_MEDIA              (MAX_BIT|12)
#define RETURN_MEDIA_CHANGED         (MAX_BIT|13)
#define RETURN_NOT_FOUND             (MAX_BIT|14)
#define RETURN_ACCESS_DENIED         (MAX_BIT|15)
#define RETURN_NO_RESPONSE           (MAX_BIT|16)
#define RETURN_NO_MAPPING            (MAX_BIT|17)
#define RETURN_TIMEOUT               (MAX_BIT|18)
#define RETURN_NOT_STARTED           (MAX_BIT|19)
#define RETURN_ALREADY_STARTED       (MAX_BIT|20)
#define RETURN_ABORTED               (MAX_BIT|21)
#define RETURN_ICMP_ERROR            (MAX_BIT|22)
#define RETURN_TFTP_ERROR            (MAX_BIT|23)
#define RETURN_PROTOCOL_ERROR        (MAX_BIT|24)
#define RETURN_INCOMPATIBLE_VERSION  (MAX_BIT|25)
#define RETURN_SECURITY_VIOLATION    (MAX_BIT|26)
#define RETURN_CRC_ERROR             (MAX_BIT|27)
#define RETURN_END_OF_MEDIA          (MAX_BIT|28)
#define RETURN_END_OF_FILE           (MAX_BIT|31)
#define RETURN_INVALID_LANGUAGE      (MAX_BIT|32)
#define RETURN_COMPROMISED_DATA      (MAX_BIT|33)
#define RETURN_HTTP_ERROR            (MAX_BIT|35)
#define RETURN_WARN_UNKNOWN_GLYPH    1
#define RETURN_WARN_DELETE_FAILURE   2
#define RETURN_WARN_WRITE_FAILURE    3
#define RETURN_WARN_BUFFER_TOO_SMALL 4
#define RETURN_WARN_STALE_DATA       5
#define RETURN_WARN_FILE_SYSTEM      6
#define EFI_SUCCESS                  RETURN_SUCCESS
#define EFI_LOAD_ERROR               RETURN_LOAD_ERROR
#define EFI_INVALID_PARAMETER        RETURN_INVALID_PARAMETER
#define EFI_UNSUPPORTED              RETURN_UNSUPPORTED
#define EFI_BAD_BUFFER_SIZE          RETURN_BAD_BUFFER_SIZE
#define EFI_BUFFER_TOO_SMALL         RETURN_BUFFER_TOO_SMALL
#define EFI_NOT_READY                RETURN_NOT_READY
#define EFI_DEVICE_ERROR             RETURN_DEVICE_ERROR
#define EFI_WRITE_PROTECTED          RETURN_WRITE_PROTECTED
#define EFI_OUT_OF_RESOURCES         RETURN_OUT_OF_RESOURCES
#define EFI_VOLUME_CORRUPTED         RETURN_VOLUME_CORRUPTED
#define EFI_VOLUME_FULL              RETURN_VOLUME_FULL
#define EFI_NO_MEDIA                 RETURN_NO_MEDIA
#define EFI_MEDIA_CHANGED            RETURN_MEDIA_CHANGED
#define EFI_NOT_FOUND                RETURN_NOT_FOUND
#define EFI_ACCESS_DENIED            RETURN_ACCESS_DENIED
#define EFI_NO_RESPONSE              RETURN_NO_RESPONSE
#define EFI_NO_MAPPING               RETURN_NO_MAPPING
#define EFI_TIMEOUT                  RETURN_TIMEOUT
#define EFI_NOT_STARTED              RETURN_NOT_STARTED
#define EFI_ALREADY_STARTED          RETURN_ALREADY_STARTED
#define EFI_ABORTED                  RETURN_ABORTED
#define EFI_ICMP_ERROR               RETURN_ICMP_ERROR
#define EFI_TFTP_ERROR               RETURN_TFTP_ERROR
#define EFI_PROTOCOL_ERROR           RETURN_PROTOCOL_ERROR
#define EFI_INCOMPATIBLE_VERSION     RETURN_INCOMPATIBLE_VERSION
#define EFI_SECURITY_VIOLATION       RETURN_SECURITY_VIOLATION
#define EFI_CRC_ERROR                RETURN_CRC_ERROR
#define EFI_END_OF_MEDIA             RETURN_END_OF_MEDIA
#define EFI_END_OF_FILE              RETURN_END_OF_FILE
#define EFI_INVALID_LANGUAGE         RETURN_INVALID_LANGUAGE
#define EFI_COMPROMISED_DATA         RETURN_COMPROMISED_DATA
#define EFI_HTTP_ERROR               RETURN_HTTP_ERROR
#define EFI_WARN_UNKNOWN_GLYPH       RETURN_WARN_UNKNOWN_GLYPH
#define EFI_WARN_DELETE_FAILURE      RETURN_WARN_DELETE_FAILURE
#define EFI_WARN_WRITE_FAILURE       RETURN_WARN_WRITE_FAILURE
#define EFI_WARN_BUFFER_TOO_SMALL    RETURN_WARN_BUFFER_TOO_SMALL
#define EFI_WARN_STALE_DATA          RETURN_WARN_STALE_DATA
#define EFI_WARN_FILE_SYSTEM         RETURN_WARN_FILE_SYSTEM
#ifndef _ASM_FILE
typedef enum return_status{
	return_success               = RETURN_SUCCESS,
	return_load_error            = RETURN_LOAD_ERROR,
	return_invalid_parameter     = RETURN_INVALID_PARAMETER,
	return_unsupported           = RETURN_UNSUPPORTED,
	return_bad_buffer_size       = RETURN_BAD_BUFFER_SIZE,
	return_buffer_too_small      = RETURN_BUFFER_TOO_SMALL,
	return_not_ready             = RETURN_NOT_READY,
	return_device_error          = RETURN_DEVICE_ERROR,
	return_write_protected       = RETURN_WRITE_PROTECTED,
	return_out_of_resources      = RETURN_OUT_OF_RESOURCES,
	return_volume_corrupted      = RETURN_VOLUME_CORRUPTED,
	return_volume_full           = RETURN_VOLUME_FULL,
	return_no_media              = RETURN_NO_MEDIA,
	return_media_changed         = RETURN_MEDIA_CHANGED,
	return_not_found             = RETURN_NOT_FOUND,
	return_access_denied         = RETURN_ACCESS_DENIED,
	return_no_response           = RETURN_NO_RESPONSE,
	return_no_mapping            = RETURN_NO_MAPPING,
	return_timeout               = RETURN_TIMEOUT,
	return_not_started           = RETURN_NOT_STARTED,
	return_already_started       = RETURN_ALREADY_STARTED,
	return_aborted               = RETURN_ABORTED,
	return_icmp_error            = RETURN_ICMP_ERROR,
	return_tftp_error            = RETURN_TFTP_ERROR,
	return_protocol_error        = RETURN_PROTOCOL_ERROR,
	return_incompatible_version  = RETURN_INCOMPATIBLE_VERSION,
	return_security_violation    = RETURN_SECURITY_VIOLATION,
	return_crc_error             = RETURN_CRC_ERROR,
	return_end_of_media          = RETURN_END_OF_MEDIA,
	return_end_of_file           = RETURN_END_OF_FILE,
	return_invalid_language      = RETURN_INVALID_LANGUAGE,
	return_compromised_data      = RETURN_COMPROMISED_DATA,
	return_http_error            = RETURN_HTTP_ERROR,
	return_warn_unknown_glyph    = RETURN_WARN_UNKNOWN_GLYPH,
	return_warn_delete_failure   = RETURN_WARN_DELETE_FAILURE,
	return_warn_write_failure    = RETURN_WARN_WRITE_FAILURE,
	return_warn_buffer_too_small = RETURN_WARN_BUFFER_TOO_SMALL,
	return_warn_stale_data       = RETURN_WARN_STALE_DATA,
	return_warn_file_system      = RETURN_WARN_FILE_SYSTEM,
}return_status;
typedef enum efi_status{
	efi_success               = EFI_SUCCESS,
	efi_load_error            = EFI_LOAD_ERROR,
	efi_invalid_parameter     = EFI_INVALID_PARAMETER,
	efi_unsupported           = EFI_UNSUPPORTED,
	efi_bad_buffer_size       = EFI_BAD_BUFFER_SIZE,
	efi_buffer_too_small      = EFI_BUFFER_TOO_SMALL,
	efi_not_ready             = EFI_NOT_READY,
	efi_device_error          = EFI_DEVICE_ERROR,
	efi_write_protected       = EFI_WRITE_PROTECTED,
	efi_out_of_resources      = EFI_OUT_OF_RESOURCES,
	efi_volume_corrupted      = EFI_VOLUME_CORRUPTED,
	efi_volume_full           = EFI_VOLUME_FULL,
	efi_no_media              = EFI_NO_MEDIA,
	efi_media_changed         = EFI_MEDIA_CHANGED,
	efi_not_found             = EFI_NOT_FOUND,
	efi_access_denied         = EFI_ACCESS_DENIED,
	efi_no_response           = EFI_NO_RESPONSE,
	efi_no_mapping            = EFI_NO_MAPPING,
	efi_timeout               = EFI_TIMEOUT,
	efi_not_started           = EFI_NOT_STARTED,
	efi_already_started       = EFI_ALREADY_STARTED,
	efi_aborted               = EFI_ABORTED,
	efi_icmp_error            = EFI_ICMP_ERROR,
	efi_tftp_error            = EFI_TFTP_ERROR,
	efi_protocol_error        = EFI_PROTOCOL_ERROR,
	efi_incompatible_version  = EFI_INCOMPATIBLE_VERSION,
	efi_security_violation    = EFI_SECURITY_VIOLATION,
	efi_crc_error             = EFI_CRC_ERROR,
	efi_end_of_media          = EFI_END_OF_MEDIA,
	efi_end_of_file           = EFI_END_OF_FILE,
	efi_invalid_language      = EFI_INVALID_LANGUAGE,
	efi_compromised_data      = EFI_COMPROMISED_DATA,
	efi_http_error            = EFI_HTTP_ERROR,
	efi_warn_unknown_glyph    = EFI_WARN_UNKNOWN_GLYPH,
	efi_warn_delete_failure   = EFI_WARN_DELETE_FAILURE,
	efi_warn_write_failure    = EFI_WARN_WRITE_FAILURE,
	efi_warn_buffer_too_small = EFI_WARN_BUFFER_TOO_SMALL,
	efi_warn_stale_data       = EFI_WARN_STALE_DATA,
	efi_warn_file_system      = EFI_WARN_FILE_SYSTEM,
}efi_status;

static_assert(sizeof(efi_status)==sizeof(uintn_t),"efi_status size mismatch");
static_assert(sizeof(return_status)==sizeof(uintn_t),"return_status size mismatch");
#endif
#endif //EFI_WRAPPER_STATUS_H
