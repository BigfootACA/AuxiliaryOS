/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-rng-test"
#include"../../uefi/providers/rng/rng-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/core/driver.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/tests/selftest.h>

typedef enum rng_source_mode{
	RNG_SOURCE_NORMAL,
	RNG_SOURCE_ERROR,
	RNG_SOURCE_EMPTY,
	RNG_SOURCE_OVERSIZE,
}rng_source_mode;

typedef struct rng_fixture{
	device dev;
	hwrng_device rng;
	rng_source_mode mode;
	unsigned position;
	unsigned reads;
	bool block;
	bool removed;
	completion entered;
	completion release;
	completion removing;
}rng_fixture;

static unsigned passed,failed;
static uint64_t inventory_events;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void inventory_changed(void){
	__atomic_add_fetch(&inventory_events,1,__ATOMIC_RELAXED);
}

REGISTER_HWRNG_OBSERVER(efi_rng_test,inventory_changed);

static int source_read(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual){
	rng_fixture*fixture=rng->private;
	fixture->reads++;
	if(fixture->block){
		complete(&fixture->entered);
		if(selftest_wait_completion(&fixture->release))return EINTR;
		fixture->block=false;
	}
	if(fixture->mode==RNG_SOURCE_ERROR)return EIO;
	if(fixture->mode==RNG_SOURCE_EMPTY){
		*actual=0;
		return 0;
	}
	if(fixture->mode==RNG_SOURCE_OVERSIZE){
		*actual=maximum+1;
		return 0;
	}
	*actual=MIN(maximum,7);
	for(size_t i=0;i<*actual;i++)((uint8_t*)buffer)[i]=(uint8_t)fixture->position++;
	return 0;
}

static const hwrng_ops source_ops={.read=source_read,.read_nonblock=source_read};

static void reset_source(rng_fixture*fixture,rng_source_mode mode){
	mutex_lock_uninterruptible(&fixture->rng.lock);
	fixture->mode=mode;
	fixture->position=fixture->reads=0;
	mutex_unlock(&fixture->rng.lock);
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy RNG Runtime after entropy calls complete");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"RNG protocol and RX stubs return every owned physical page"
	);
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"RNG discovery leaves no Runtime lifetime pin");
	efi_domain_unref(domain);
}

static void protocol_tests(rng_fixture*fixture){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t memory=0,foreign=0;
	if(!check(a&&b,"create two independent RNG Runtime address spaces"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"prepare actual RNG provider instances"))goto done;
	efi_rng_state*ra=efi_provider_state(a,EFI_PROVIDER_RNG),*rb=efi_provider_state(b,EFI_PROVIDER_RNG);
	if(!check(ra&&rb&&ra->published&&rb->published&&ra->backing!=rb->backing,"publish separate interfaces for the same entropy source"))goto done;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&memory)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),
		"allocate genuinely private algorithm and random-result buffers"
	))goto done;
	reset_source(fixture,RNG_SOURCE_NORMAL);
	uintn_t size=0;
	(void)mm_copy_to_user(a->mm,memory,&size,sizeof(size));
	uint64_t args[8]={ra->backing,memory,0};
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args)==EFI_BUFFER_TOO_SMALL,"GetInfo reports the complete required GUID list size");
	(void)mm_copy_from_user(a->mm,&size,memory,sizeof(size));
	check(size == (2 + (efi_rng_rndr_available() ? 1 : 0)) * sizeof(efi_rng_algorithm) &&
		!fixture->reads,
		"algorithm discovery consumes no entropy and reports the available algorithms");
	args[2]=memory+64;
	check(!efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args),"GetInfo copies its actual supported algorithm");
	efi_rng_algorithm algorithm;
	(void)mm_copy_from_user(a->mm,&algorithm,memory+64,sizeof(algorithm));
	check(!memcmp(&algorithm,&gEfiRngAlgorithmRaw,sizeof(algorithm)),"RAW is a hardware source rather than a mislabeled DRBG");
	args[0]=rb->backing;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args)==EFI_INVALID_PARAMETER,"foreign Runtime This is rejected");
	args[0]=ra->backing,args[1]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args)==EFI_INVALID_PARAMETER,"GetInfo cannot change a foreign size pointer");
	args[1]=ra->stubs;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args)==EFI_INVALID_PARAMETER,"GetInfo rejects a read-only size pointer");
	args[1]=memory,args[2]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_INFO,args)==EFI_INVALID_PARAMETER,"GetInfo cannot write a foreign algorithm list");
	args[1]=memory+64,args[2]=32,args[3]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_INVALID_PARAMETER,"GetRNG cannot write another Runtime's physical backing");
	args[1]=foreign,args[3]=memory+128;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_INVALID_PARAMETER,"GetRNG rejects an inaccessible algorithm pointer");
	args[1]=0,args[3]=ra->stubs;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_INVALID_PARAMETER,"GetRNG cannot overwrite owned executable stubs");
	args[3]=UINTN_MAX-15;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_INVALID_PARAMETER,"wrapped output spans are rejected before hardware IO");
	args[3]=memory+128,args[2]=0;
	check(efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_INVALID_PARAMETER,"zero-length entropy requests are invalid");
	memzero(&algorithm,sizeof(algorithm));
	(void)mm_copy_to_user(a->mm,memory+64,&algorithm,sizeof(algorithm));
	args[1]=memory+64,args[2]=32;
	check(
		efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_UNSUPPORTED&&!fixture->reads,
		"an unknown algorithm and every rejected address consume no source bytes"
	);
	uint8_t output[515];
	memset(output,0xa5,sizeof(output));
	(void)mm_copy_to_user(a->mm,memory+127,output,sizeof(output));
	args[1]=0,args[2]=31,args[3]=memory+128;
	check(!efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args),"NULL algorithm selects the documented hardware RAW default");
	(void)mm_copy_from_user(a->mm,output,memory+127,33);
	bool exact=output[0]==0xa5&&output[32]==0xa5;
	for(unsigned i=0;i<31;i++)exact&=output[i+1]==i;
	check(exact&&fixture->reads==5,"partial hardware reads concatenate exactly without touching neighboring guest bytes");
	reset_source(fixture,RNG_SOURCE_NORMAL);
	(void)mm_copy_to_user(a->mm,memory+64,&gEfiRngAlgorithmRaw,sizeof(algorithm));
	args[1]=memory+64,args[2]=513;
	check(!efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args),"explicit RAW requests span multiple bounded transfer chunks");
	(void)mm_copy_from_user(a->mm,output,memory+128,513);
	exact=true;
	for(unsigned i=0;i<513;i++)exact&=output[i]==(uint8_t)i;
	check(exact,"RAW entropy remains the exact backend byte stream across chunk boundaries");
	for(rng_source_mode mode=RNG_SOURCE_ERROR;mode<=RNG_SOURCE_OVERSIZE;mode++){
		reset_source(fixture,mode);
		check(
			efi_provider_invoke(a,EFI_PROVIDER_RNG,EFI_RNG_GET_RNG,args)==EFI_DEVICE_ERROR,
			"source errors, zero progress and malformed counts never become successful RNG output"
		);
	}
	reset_source(fixture,RNG_SOURCE_NORMAL);
	const efi_rng_algorithm ctr = EFI_RNG_ALGORITHM_SP800_90_CTR_256_GUID;
	efi_rng_algorithm supported[16];

	size = sizeof(supported);
	(void)mm_copy_to_user(a->mm, memory, &size, sizeof(size));
	args[1] = memory, args[2] = memory + 1024;
	efi_status info = efi_provider_invoke(a, EFI_PROVIDER_RNG, EFI_RNG_GET_INFO, args);
	(void)mm_copy_from_user(a->mm, &size, memory, sizeof(size));
	bool has_ctr = false;
	bool has_rndr = false;
	const efi_rng_algorithm rndr = EFI_RNG_ALGORITHM_ARM_RNDR;

	if (info == EFI_SUCCESS && size <= sizeof(supported) && size % sizeof(algorithm) == 0 &&
	    !mm_copy_from_user(a->mm, supported, memory + 1024, size))
		for (size_t index = 0; index < size / sizeof(algorithm); index++) {
			if (!memcmp(&supported[index], &ctr, sizeof(ctr)))
				has_ctr = true;
			if (!memcmp(&supported[index], &rndr, sizeof(rndr)))
				has_rndr = true;
		}
	check(has_ctr, "GetInfo advertises the SP800-90 CTR-256 algorithm");
	check(has_rndr == efi_rng_rndr_available(),
		"Arm RNDR is advertised only when supported by the CPUs");
	efi_rng_algorithm repeated[ARRAY_SIZE(supported)];
	uintn_t first_size = size;
	(void)mm_copy_to_user(a->mm, memory, &size, sizeof(size));
	check(efi_provider_invoke(a, EFI_PROVIDER_RNG, EFI_RNG_GET_INFO, args) == EFI_SUCCESS &&
		!mm_copy_from_user(a->mm, &size, memory, sizeof(size)) && size == first_size &&
		!mm_copy_from_user(a->mm, repeated, memory + 1024, size) &&
		!memcmp(repeated, supported, size),
		"the algorithm list stays unchanged for an installed protocol");
	(void)mm_copy_to_user(a->mm, memory + 64, &ctr, sizeof(ctr));
	args[1] = memory + 64, args[2] = 32, args[3] = memory + 128;
	memset(output, 0xa5, 32);
	(void)mm_copy_to_user(a->mm, memory + 128, output, 32);
	reset_source(fixture, RNG_SOURCE_ERROR);
	check(efi_provider_invoke(a, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_DEVICE_ERROR,
		"SP800-90 instantiation fails when its entropy source fails");
	(void)mm_copy_from_user(a->mm, output, memory + 128, 32);
	exact = true;
	for (unsigned int index = 0; index < 32; index++)
		exact &= output[index] == 0xa5;
	check(exact, "failed SP800-90 instantiation leaves the destination untouched");
	reset_source(fixture, RNG_SOURCE_NORMAL);
	check(efi_provider_invoke(a, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_SUCCESS,
		"explicit SP800-90 CTR-256 requests produce random bytes");
	if (has_rndr) {
		(void)mm_copy_to_user(a->mm, memory + 64, &rndr, sizeof(rndr));
		check(efi_provider_invoke(a, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_SUCCESS,
			"explicit Arm RNDR requests use the architectural generator");
	}
done:
	destroy_domain(b);
	destroy_domain(a);
}

static int entropy_reader(void*context){
	(void)context;
	uint8_t output[8];
	return hwrng_read_raw(output,sizeof(output),false);
}

static int source_remover(void*context){
	rng_fixture*fixture=context;
	complete(&fixture->removing);
	int r=hwrng_unregister(&fixture->rng);
	__atomic_store_n(&fixture->removed,true,__ATOMIC_RELEASE);
	return r;
}

static void lifetime_test(rng_fixture*fixture){
	task*reader=task_create_kernel_ex("rng-read",entropy_reader,fixture,TASK_PRIORITY_DEFAULT,false);
	task*remover=task_create_kernel_ex("rng-remove",source_remover,fixture,TASK_PRIORITY_DEFAULT,false);
	bool started=false,removing=false;
	if(!check(reader&&remover,"prepare real entropy and hardware-removal workers"))goto done;
	fixture->block=true;
	if(!check(!task_start(reader),"start entropy read before unregistering its source"))goto done;
	started=true;
	if(!check(!selftest_wait_completion(&fixture->entered),"entropy IO holds a device lifetime pin while blocked"))goto done;
	uint8_t bytes[8];
	unsigned reads=fixture->reads;
	check(
		hwrng_read_raw(bytes,sizeof(bytes),true)==EAGAIN&&fixture->reads==reads,
		"nonblocking entropy never overlaps a reader holding the device mutex"
	);
	if(!check(!task_start(remover),"start a competing source unregister"))goto done;
	removing=true;
	if(!check(!selftest_wait_completion(&fixture->removing),"source remover enters its registry transaction"))goto done;
	task_msleep(5);
	check(!__atomic_load_n(&fixture->removed,__ATOMIC_ACQUIRE),"source teardown cannot finish before its active raw reader");
done:
	complete_all(&fixture->release);
	int code=-1;
	if(started)check(!task_join(reader,&code)&&!code,"raw reader finishes every partial source read before releasing its pin");
	else if(reader)task_free(reader);
	if(removing)check(!task_join(remover,&code)&&!code,"unregister drains the reader and returns with no stale device reference");
	else if(remover)task_free(remover);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create an actual EFI RNG execution domain"))return;
	log_debug("EFI RNG native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char *argv[] = {
		hwrng_raw_quality_ready(0) || efi_rng_rndr_available() ?
			"/efi/rng-probe.efi" : "/efi/rng-absent.efi", NULL
	};
	task*child=user_task_create_format_args("efi-rng-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"prepare native RNG protocol fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start native RNG protocol fixture");
			user_task_discard(child);
		}else check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"actual EFI code executes complete RNG methods or confirms absent-source non-publication"
		);
		task_put(pin);
	}
	destroy_domain(domain);
}

static void low_quality_test(rng_fixture *fixture)
{
	efi_domain *domain = NULL;
	uintn_t memory = 0;
	efi_rng_algorithm algorithm = EFI_RNG_ALGORITHM_SP800_90_CTR_256_GUID;
	efi_rng_algorithm available[3];
	uintn_t size = sizeof(available);
	uint64_t args[8] = {0};
	bool has_ctr = false;

	if (hwrng_raw_quality_ready(0)) {
		log_info("skip low-quality source test: another hardware RNG is present");
		return;
	}
	fixture->rng.quality = 1;
	reset_source(fixture, RNG_SOURCE_NORMAL);
	if (!check(!hwrng_register(&fixture->rng), "register low-quality entropy fixture"))
		return;
	domain = efi_domain_create(9, EFI_EXECUTION_EL0);
	if (!check(domain && !efi_execution_tables_create(domain),
		   "create an RNG domain with a low-quality source"))
		goto out;
	efi_rng_state *state = efi_provider_state(domain, EFI_PROVIDER_RNG);
	if (!check(state && state->published &&
		   !efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE, &memory),
		   "prepare a low-quality-source RNG request"))
		goto out;
	(void)mm_copy_to_user(domain->mm, memory, &size, sizeof(size));
	args[0] = state->backing;
	args[1] = memory;
	args[2] = memory + 64;
	if (!check(efi_provider_invoke(domain, EFI_PROVIDER_RNG, EFI_RNG_GET_INFO, args) == EFI_SUCCESS &&
		   !mm_copy_from_user(domain->mm, &size, memory, sizeof(size)) &&
		   size <= sizeof(available) && size % sizeof(algorithm) == 0 &&
		   !mm_copy_from_user(domain->mm, available, memory + 64, size),
		   "read the low-quality-source algorithm list"))
		goto out;
	for (size_t index = 0; index < size / sizeof(algorithm); index++)
		if (!memcmp(&available[index], &algorithm, sizeof(algorithm)))
			has_ctr = true;
	check(!has_ctr, "low-quality source is not advertised as a 256-bit CTR-DRBG seed");
	(void)mm_copy_to_user(domain->mm, memory, &algorithm, sizeof(algorithm));
	args[1] = memory;
	args[2] = 32;
	args[3] = memory + 128;
	check(efi_provider_invoke(domain, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_UNSUPPORTED,
		"low-quality source cannot satisfy an explicit 256-bit CTR-DRBG request");
out:
	destroy_domain(domain);
	check(!hwrng_unregister(&fixture->rng), "unregister low-quality entropy fixture");
}

static void quality_replacement_test(rng_fixture *fixture)
{
	rng_fixture *weak = NULL;
	efi_domain *domain = NULL;
	uintn_t memory = 0;
	efi_rng_algorithm algorithm = EFI_RNG_ALGORITHM_SP800_90_CTR_256_GUID;
	uint64_t args[8] = {0};
	uint8_t output[32];

	if (hwrng_raw_quality_ready(0)) {
		log_info("skip quality replacement test: another hardware RNG is present");
		return;
	}
	weak = zalloc(sizeof(*weak));
	if (!check(weak != NULL, "allocate weaker replacement source"))
		return;
	weak->rng = (hwrng_device){
		.name = "efi-rng-weak-fixture", .dev = &weak->dev,
		.ops = &source_ops, .private = weak, .quality = 1,
	};
	fixture->rng.quality = UINT_MAX;
	reset_source(fixture, RNG_SOURCE_NORMAL);
	if (!check(!hwrng_register(&weak->rng), "register weaker replacement source") ||
	    !check(!hwrng_register(&fixture->rng), "register full-quality source"))
		goto out;
	domain = efi_domain_create(9, EFI_EXECUTION_EL0);
	if (!check(domain && !efi_execution_tables_create(domain),
		   "create domain with full-quality source"))
		goto out;
	efi_rng_state *state = efi_provider_state(domain, EFI_PROVIDER_RNG);
	if (!check(state && state->published &&
		   !efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE, &memory),
		   "prepare source replacement request"))
		goto out;
	(void)mm_copy_to_user(domain->mm, memory, &algorithm, sizeof(algorithm));
	args[0] = state->backing;
	args[1] = memory;
	args[2] = sizeof(output);
	args[3] = memory + 128;
	check(efi_provider_invoke(domain, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_SUCCESS,
		"CTR-DRBG seeds from the full-quality source");
	if (!check(!hwrng_unregister(&fixture->rng), "remove full-quality source"))
		goto out;
	memset(output, 0xa5, sizeof(output));
	check(!hwrng_raw_quality_ready(HWRNG_QUALITY_FULL) &&
		hwrng_read_raw_quality(output, sizeof(output), false, HWRNG_QUALITY_FULL) == EAGAIN,
		"quality-constrained read rejects a weaker replacement");
	bool unchanged = true;
	for (size_t index = 0; index < sizeof(output); index++)
		unchanged &= output[index] == 0xa5;
	check(unchanged, "rejected low-quality entropy leaves the destination unchanged");
	(void)mm_copy_to_user(domain->mm, memory + 128, output, sizeof(output));
	check(efi_provider_invoke(domain, EFI_PROVIDER_RNG, EFI_RNG_GET_RNG, args) == EFI_NOT_READY,
		"CTR-DRBG stops when only the weaker replacement remains");
	(void)mm_copy_from_user(domain->mm, output, memory + 128, sizeof(output));
	unchanged = true;
	for (size_t index = 0; index < sizeof(output); index++)
		unchanged &= output[index] == 0xa5;
	check(unchanged, "CTR refusal leaves the guest destination unchanged");
out:
	destroy_domain(domain);
	if (fixture->rng.registered)
		check(!hwrng_unregister(&fixture->rng), "remove remaining full-quality source");
	if (weak->rng.registered)
		check(!hwrng_unregister(&weak->rng), "remove weaker replacement source");
	free(weak);
}

static int rng_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/rng-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
#ifdef CONFIG_FULL_SELFTEST
	check(efi_rng_drbg_known_answer(), "SP800-90 CTR-256 matches a NIST known-answer vector");
#endif
	rng_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	fixture->rng=(hwrng_device){.name="efi-rng-fixture",.dev=&fixture->dev,.ops=&source_ops,.private=fixture,.quality=UINT_MAX};
	completion_init(&fixture->entered,"rng-entered");
	completion_init(&fixture->release,"rng-release");
	completion_init(&fixture->removing,"rng-removing");
	uint64_t before=__atomic_load_n(&inventory_events,__ATOMIC_RELAXED);
	check(hwrng_read_raw(NULL,1,false)==EINVAL&&!hwrng_read_raw(NULL,0,true),"raw source API validates buffers before selecting hardware");
	if(check(!hwrng_register(&fixture->rng),"register a deterministic raw hardware fixture")){
		check(__atomic_load_n(&inventory_events,__ATOMIC_RELAXED)>before,"source registration notifies observers outside registry locks");
		protocol_tests(fixture);
		lifetime_test(fixture);
		if(fixture->rng.registered)check(!hwrng_unregister(&fixture->rng),"remove the synthetic hardware source after its tests");
		check(__atomic_load_n(&inventory_events,__ATOMIC_RELAXED)>=before+2,"source removal notifies discovery without retaining a reader");
	}
	low_quality_test(fixture);
	quality_replacement_test(fixture);
	free(fixture);
	native_test();
	log_info("EFI RNG self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_rng,"efi-rng","standard RNG ABI, raw entropy, isolation and source lifetime",rng_selftest,SELFTEST_ALLOW_ENODEV);
