/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/rng.h>

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

#if !defined(EFI_RNG_EXPECT_ABSENT)
static efi_rng_get_rng original_get_rng;
static unsigned patch_calls;

static efi_status efiapi patched_rng(efi_rng_protocol*this,efi_rng_algorithm*algorithm,uintn_t size,uint8_t*value){
	patch_calls++;
	return original_get_rng(this,algorithm,size,value);
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	const efi_guid guid=EFI_RNG_PROTOCOL_GUID;
	efi_rng_protocol*rng=NULL;
	efi_status status=system->boot_services->locate_proto(&guid,NULL,(void**)&rng);
#if defined(EFI_RNG_EXPECT_ABSENT)
	if(status!=EFI_NOT_FOUND||rng)return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI RNG absent-source probe passed\r\n");
#else
	const efi_guid raw=EFI_RNG_ALGORITHM_RAW;
	const efi_guid ctr = EFI_RNG_ALGORITHM_SP800_90_CTR_256_GUID;
	const efi_guid rndr = EFI_RNG_ALGORITHM_ARM_RNDR;
	if(status!=EFI_SUCCESS||!rng||!rng->get_info||!rng->get_rng)return EFI_DEVICE_ERROR;
	uintn_t size=0;
	if (rng->get_info(rng, &size, NULL) != EFI_BUFFER_TOO_SMALL || !size ||
	    size > 3 * sizeof(efi_rng_algorithm) || size % sizeof(efi_rng_algorithm))
		return EFI_COMPROMISED_DATA;
	efi_rng_algorithm algorithms[3] = {0};
	size=sizeof(algorithms);
	if (rng->get_info(rng, &size, algorithms) != EFI_SUCCESS || !size ||
	    size > sizeof(algorithms))
		return EFI_DEVICE_ERROR;
	bool has_raw = false, has_ctr = false, has_rndr = false;

	for (size_t index = 0; index < size / sizeof(algorithms[0]); index++) {
		const uint8_t *algorithm_bytes = (const void *)&algorithms[index];
		const uint8_t *raw_bytes = (const void *)&raw;
		const uint8_t *ctr_bytes = (const void *)&ctr;
		const uint8_t *rndr_bytes = (const void *)&rndr;
		bool is_raw = true, is_ctr = true, is_rndr = true;

		for (size_t index_byte = 0; index_byte < sizeof(raw); index_byte++) {
			is_raw &= algorithm_bytes[index_byte] == raw_bytes[index_byte];
			is_ctr &= algorithm_bytes[index_byte] == ctr_bytes[index_byte];
			is_rndr &= algorithm_bytes[index_byte] == rndr_bytes[index_byte];
		}
		has_raw |= is_raw, has_ctr |= is_ctr, has_rndr |= is_rndr;
	}
	if ((has_ctr && !has_raw) || (!has_raw && !has_rndr))
		return EFI_COMPROMISED_DATA;
	if(
		rng->get_info(NULL,&size,algorithms)!=EFI_INVALID_PARAMETER||rng->get_info(rng,NULL,algorithms)!=EFI_INVALID_PARAMETER||
		rng->get_info(rng,(void*)1,algorithms)!=EFI_INVALID_PARAMETER
	)return EFI_COMPROMISED_DATA;
	uint8_t bytes[1027];
	memset(bytes,0xa5,sizeof(bytes));
	if(
		rng->get_rng(rng,NULL,0,bytes)!=EFI_INVALID_PARAMETER||rng->get_rng(rng,NULL,1,NULL)!=EFI_INVALID_PARAMETER||
		rng->get_rng(rng,(void*)1,1,bytes)!=EFI_INVALID_PARAMETER||rng->get_rng(NULL,NULL,1,bytes)!=EFI_INVALID_PARAMETER
	)return EFI_COMPROMISED_DATA;
	efi_rng_algorithm unknown={0};
	if(rng->get_rng(rng,&unknown,1,bytes)!=EFI_UNSUPPORTED)return EFI_COMPROMISED_DATA;
	if(rng->get_rng(rng,NULL,1,bytes+1)!=EFI_SUCCESS||bytes[0]!=0xa5||bytes[2]!=0xa5)return EFI_DEVICE_ERROR;
	if (has_raw && rng->get_rng(rng, (efi_rng_algorithm *)&raw, 1025, bytes + 1) != EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if (has_ctr && rng->get_rng(rng, (efi_rng_algorithm *)&ctr, 32, bytes + 1) != EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if (has_rndr && rng->get_rng(rng, (efi_rng_algorithm *)&rndr, 32, bytes + 1) != EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if (bytes[0] != 0xa5 || bytes[1026] != 0xa5)
		return EFI_DEVICE_ERROR;
	original_get_rng=rng->get_rng;
	rng->get_rng=patched_rng;
	status=rng->get_rng(rng,NULL,17,bytes+1);
	rng->get_rng=original_get_rng;
	if(status!=EFI_SUCCESS||patch_calls!=1||rng->get_rng(rng,NULL,17,bytes+1)!=EFI_SUCCESS||patch_calls!=1)
		return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI RNG raw-source and standard ABI probe passed\r\n");
#endif
}
