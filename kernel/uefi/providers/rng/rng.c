/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rng-private.h"
#include <kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/firmware/efi-protocol.h>

static const efi_rng_algorithm algorithms[] = {
	EFI_RNG_ALGORITHM_RAW,
	EFI_RNG_ALGORITHM_SP800_90_CTR_256_GUID,
	EFI_RNG_ALGORITHM_ARM_RNDR,
};

static int refresh_rng(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)kind;
	efi_rng_state *state = data;
	bool raw = hwrng_raw_quality_ready(0), rndr = efi_rng_rndr_available();
	bool ctr = hwrng_raw_quality_ready(HWRNG_QUALITY_FULL);

	raw = raw || ctr;
	if (!ctr) {
		efi_rng_drbg_free(state->drbg);
		state->drbg = NULL;
	}
	if (!state->configured && (raw || rndr)) {
		state->raw = raw;
		state->ctr = ctr;
		state->rndr = rndr;
		state->configured = true;
	}
	bool ready = state->configured && (!state->raw || raw) &&
		(!state->ctr || ctr) && (!state->rndr || rndr);
	if(ready==state->published)return 0;
	if(!ready){
		efi_protocol_remove_handle(domain,state->handle);
		state->published=false;
		return 0;
	}
	efi_protocol_binding binding={gEfiRngProtocolGuid,state->backing};
	state->handle=state->backing;
	efi_status status=efi_protocol_install_many(domain,&state->handle,&binding,1,false,true,NULL,NULL);
	if(status!=EFI_SUCCESS)return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	state->published=true;
	return 0;
}

static void destroy_rng(efi_domain*domain,void*data){
	efi_rng_state*state=data;
	efi_rng_drbg_free(state->drbg);
	if(state->published)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create_rng(efi_domain*domain,void**output){
	efi_rng_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_RNG,EFI_RNG_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS){
		destroy_rng(domain,state);
		return ENOMEM;
	}
	const efi_rng_protocol protocol={
		.get_info=(efi_rng_get_info)state->stubs,
		.get_rng=(efi_rng_get_rng)(state->stubs+EFI_RNG_GET_RNG*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		destroy_rng(domain,state);
		return EFAULT;
	}
	*output=state;
	return 0;
}

static efi_status get_info(efi_domain *domain, efi_rng_state *state, const uint64_t *args)
{
	if(args[1]>UINTN_MAX||args[2]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_rng_algorithm available[ARRAY_SIZE(algorithms)];
	size_t count = 0;

	if (state->raw)
		available[count++] = algorithms[0];
	if (state->ctr)
		available[count++] = algorithms[1];
	if (state->rndr)
		available[count++] = algorithms[2];
	uintn_t size = 0, required = count * sizeof(available[0]), address = args[1];
	if(!efi_provider_user_range(domain->mm,address,sizeof(size),VM_READ|VM_WRITE))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&size,address,sizeof(size)))return EFI_INVALID_PARAMETER;
	if(size<required){
		if(mm_copy_to_user(domain->mm,address,&required,sizeof(required)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_provider_user_range(domain->mm,args[2],required,VM_WRITE))return EFI_INVALID_PARAMETER;
	if (mm_copy_to_user(domain->mm, args[2], available, required))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(domain->mm,address,&required,sizeof(required)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status get_rng(efi_domain *domain, efi_rng_state *state, const uint64_t *args)
{
	if(args[1]>UINTN_MAX||args[2]>SIZE_MAX||args[3]>UINTN_MAX||!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	unsigned int selected = state->raw ? 0 : 2;
	if(args[1]){
		efi_rng_algorithm algorithm;
		if(mm_copy_from_user(domain->mm,&algorithm,args[1],sizeof(algorithm)))return EFI_INVALID_PARAMETER;
		for (selected = 0; selected < ARRAY_SIZE(algorithms); selected++)
			if (!memcmp(&algorithm, &algorithms[selected], sizeof(algorithm)))
				break;
		if (selected == ARRAY_SIZE(algorithms) || (selected == 0 && !state->raw) ||
		    (selected == 1 && !state->ctr) ||
		    (selected == 2 && !state->rndr))
			return EFI_UNSUPPORTED;
	}
	if (selected == 1 && !hwrng_raw_quality_ready(HWRNG_QUALITY_FULL))
		return EFI_NOT_READY;
	if(!efi_provider_user_range(domain->mm,args[3],args[2],VM_WRITE))return EFI_INVALID_PARAMETER;
	uint8_t chunk[256];
	efi_status status=EFI_SUCCESS;
	for(size_t offset=0;offset<args[2];){
		if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
			status=EFI_ABORTED;
			break;
		}
		size_t count=MIN(sizeof(chunk),args[2]-offset);
		int result;

		switch (selected) {
		case 0:
			result = hwrng_read_raw(chunk, count, false);
			break;
		case 1:
			result = efi_rng_drbg_generate(&state->drbg, chunk, count);
			break;
		default:
			result = efi_rng_rndr_read(chunk, count);
			break;
		}
		if (result) {
			status = result == EAGAIN || result == ENODEV || result == ENODATA ?
				EFI_NOT_READY : EFI_DEVICE_ERROR;
			break;
		}
		if(mm_copy_to_user(domain->mm,args[3]+offset,chunk,count)){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		offset+=count;
	}
	crypto_memzero(chunk, sizeof(chunk));
	return status;
}

static unsigned rng_argument_count(unsigned method){
	switch(method){
		case EFI_RNG_GET_INFO:return 3;
		case EFI_RNG_GET_RNG:return 4;
		default:return 0;
	}
}

static efi_status invoke_rng(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_rng_state*state=data;
	if(method>=EFI_RNG_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	if(!state->published)return EFI_NOT_READY;
	switch (method) {
	case EFI_RNG_GET_INFO:
		return get_info(domain, state, args);
	case EFI_RNG_GET_RNG:
		return get_rng(domain, state, args);
	default:
		return EFI_UNSUPPORTED;
	}
}

static const efi_provider_ops rng_provider={
	.type=EFI_PROVIDER_RNG,
	.create=create_rng,
	.refresh=refresh_rng,
	.destroy=destroy_rng,
	.argument_count=rng_argument_count,
	.invoke=invoke_rng,
};

REGISTER_EFI_PROVIDER(rng_provider);
