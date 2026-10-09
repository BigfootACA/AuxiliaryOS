/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_CONSOLE_TERMINAL_KEY_H
#define KERNEL_UEFI_CONSOLE_TERMINAL_KEY_H

#include<stdint.h>
#include<stdbool.h>
#include<efi/protocols/simple_text_input_ex.h>

#define EFI_TERMINAL_KEY_EMIT_LIMIT 4U
#define EFI_TERMINAL_ESCAPE_MS 50U

typedef enum efi_terminal_escape_state{
	EFI_TERMINAL_ESCAPE_NONE,
	EFI_TERMINAL_ESCAPE_BEGIN,
	EFI_TERMINAL_ESCAPE_CSI,
	EFI_TERMINAL_ESCAPE_SS3,
}efi_terminal_escape_state;

typedef struct efi_terminal_key_decoder{
	efi_terminal_escape_state escape;
	uint64_t escape_deadline;
	uint32_t codepoint;
	uint32_t minimum;
	unsigned utf8_remaining;
	unsigned parameter;
	bool parameter_ignored;
}efi_terminal_key_decoder;

/* Output holds at least EFI_TERMINAL_KEY_EMIT_LIMIT entries. Terminal modifier states remain unknown. */
extern unsigned efi_terminal_key_feed(efi_terminal_key_decoder*decoder,uint8_t byte,uint64_t now,efi_key_data*output);
extern unsigned efi_terminal_key_expire(efi_terminal_key_decoder*decoder,uint64_t now,efi_key_data*output);
extern void efi_terminal_key_reset(efi_terminal_key_decoder*decoder);

#endif
