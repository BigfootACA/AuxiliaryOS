// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "crng-test"
#include<defines.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

typedef struct crng_fixture{
	device dev;
	hwrng_device rng;
	unsigned int reads;
	unsigned int caller_reads;
	unsigned int nonblock_reads;
	task*caller;
}crng_fixture;

static unsigned int passed,failed;

static bool check(bool good,const char*text){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",text);
	return good;
}

static int fixture_read(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual){
	crng_fixture*fixture=rng->private;
	(void)buffer;(void)maximum;(void)actual;
	fixture->reads++;
	if(task_current()==fixture->caller)fixture->caller_reads++;
	return ETIMEDOUT;
}

/* As many devices are: it has entropy, but only for who waits. */
static int waiting_read(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual){
	(void)fixture_read(rng,buffer,maximum,actual);
	task_msleep(5);
	memset(buffer,0x5a,maximum);
	*actual=maximum;
	return 0;
}

static const hwrng_ops waiting_ops={
	.read=waiting_read,
};

static int fixture_read_nonblock(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual){
	crng_fixture*fixture=rng->private;
	(void)buffer;(void)maximum;(void)actual;
	fixture->nonblock_reads++;
	return EAGAIN;
}

static const hwrng_ops fixture_ops={
	.read=fixture_read,
	.read_nonblock=fixture_read_nonblock,
};

static void test_absorb(void){
	static const uint8_t empty[64]={
		0x60,0x46,0xae,0x70,0xef,0x92,0x5a,0xde,0x8e,0xe7,0x6c,0x37,0x51,0x46,0x88,0xc4,
		0x8b,0x26,0xab,0x81,0x2b,0x50,0x3a,0x1c,0xaa,0x20,0xbe,0x27,0x36,0x93,0x53,0xa3,
		0x19,0xd6,0x42,0xaa,0x3b,0xaf,0xff,0x23,0x60,0xfb,0xd6,0x32,0x2e,0xda,0x09,0xbe,
		0x65,0x58,0x12,0xce,0x8a,0x17,0x18,0xa9,0xe5,0x1a,0x8f,0x4e,0xfb,0x83,0x34,0x16,
	};
	static const uint8_t answer[64]={
		0x63,0x04,0xef,0xcf,0xa9,0x14,0xc8,0x69,0x75,0x76,0x49,0x83,0xfe,0x00,0xd5,0x6e,
		0xcc,0xc3,0x5f,0x12,0x38,0xae,0x0f,0xfb,0x2a,0x15,0xf7,0x99,0xe1,0xa1,0x58,0x9b,
		0xa2,0xf8,0x48,0x97,0xcf,0xc4,0x7b,0x8a,0x71,0x0e,0xb3,0xc8,0xc8,0x74,0x30,0xa5,
		0xd5,0xf2,0x2f,0xd7,0x2c,0x77,0x54,0xda,0x82,0x9b,0xfe,0x17,0xf7,0xe1,0xab,0xa6,
	};
	uint8_t input[96],first[64],second[64];
	crng_selftest_generate(2,NULL,0,first);
	check(!memcmp(first,empty,sizeof(first)),"empty seed matches the ChaCha20 known answer");
	for(size_t offset=0;offset<sizeof(input);offset++)input[offset]=(uint8_t)offset;
	crng_selftest_generate(2,input,64,first);
	check(!memcmp(first,answer,sizeof(first)),"multi-block seed matches the known answer");
	crng_selftest_generate(2,input,64,second);
	check(!memcmp(first,second,sizeof(first)),"mixing is independent of prior stack contents");
	crng_selftest_generate(3,input,64,second);
	check(memcmp(first,second,sizeof(first))!=0,"seed domains remain distinct");
	crng_selftest_generate(2,input,63,second);
	check(memcmp(first,second,sizeof(first))!=0,"seed length remains distinct");
	crng_selftest_generate(2,input,sizeof(input),first);
	for(size_t offset=0;offset<sizeof(input);offset++){
		input[offset]^=1;
		crng_selftest_generate(2,input,sizeof(input),second);
		if(!check(memcmp(first,second,sizeof(first))!=0,"every seed byte affects the output"))
			log_error("ignored seed byte %zu",offset);
		input[offset]^=1;
	}
	input[0]^=1,input[52]^=1;
	crng_selftest_generate(2,input,sizeof(input),second);
	check(memcmp(first,second,sizeof(first))!=0,"distant input bytes cannot cancel by folding");
	memzero(input,sizeof(input));
	memzero(first,sizeof(first));
	memzero(second,sizeof(second));
}

/* Entropy that has to be waited for goes in too, and nobody who wants random data waits for it. */
static void test_waiting(void){
	crng_fixture fixture={.caller=task_current()};
	uint8_t bytes[16];
	fixture.rng=(hwrng_device){
		.name="crng-test-waiting",
		.dev=&fixture.dev,
		.ops=&waiting_ops,
		.private=&fixture,
		.quality=4096,
	};
	if(!check(!hwrng_register(&fixture.rng),"register a hwrng that has to be waited for"))return;
	check(!hwrng_read_random(bytes,sizeof(bytes),false),"a request goes on while the hwrng is waited for");
	flush_workqueue(system_wq);
	check(fixture.reads==1,"a hwrng that has to be waited for is read after it registers");
	check(!fixture.caller_reads,"but not by who registers it or wants random data");
	check(hwrng_random_ready(),"and the generator has hardware entropy then");
	(void)hwrng_unregister(&fixture.rng);
	memzero(bytes,sizeof(bytes));
}

/*
 * A device that never supplies entropy must not hold up any random request.
 * The kernel CSPRNG is seeded from the boot platform, so callers get bytes
 * immediately whether or not a hwrng exists.
 */
static int crng_selftest(void){
	crng_fixture fixture={.caller=task_current()};
	uint8_t first[64],second[64];
	bool hardware=hwrng_random_ready();
	int r;
	passed=failed=0;
	test_absorb();
	check(!hwrng_read_random(first,sizeof(first),false),
		"software output is available before the test hwrng registers");
	fixture.rng=(hwrng_device){
		.name="crng-test-hwrng",
		.dev=&fixture.dev,
		.ops=&fixture_ops,
		.private=&fixture,
		.quality=4096,
	};
	if((r=hwrng_register(&fixture.rng))){
		check(false,"register a hwrng that never supplies entropy");
		return r;
	}
	r=hwrng_read_random(first,sizeof(first),false);
	check(!r,"a blocking request succeeds without hwrng entropy");
	check(!fixture.caller_reads,"the caller never enters the blocking hwrng read path");
	check(!hwrng_read_random(second,sizeof(second),true),
		"a nonblocking request succeeds without hwrng entropy");
	check(memcmp(first,second,sizeof(first))!=0,
		"successive software CSPRNG draws differ");
	check(!fixture.caller_reads,"the second request also avoids the blocking path");
	flush_workqueue(system_wq);
	check(hwrng_random_ready()==hardware,"a hwrng that failed does not count as hardware entropy");
	(void)hwrng_unregister(&fixture.rng);
	check(!hwrng_read_random(first,sizeof(first),false),
		"the CSPRNG still serves requests after the hwrng is removed");
	test_waiting();
	memzero(first,sizeof(first));
	memzero(second,sizeof(second));
	log_info("=== CRNG self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(crng,"crng",
	"kernel CSPRNG without a hardware source",crng_selftest,SELFTEST_DEFAULT);
