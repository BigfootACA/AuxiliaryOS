/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/crypto.h>
#include<arch/x86_64/platform.h>
#include<kernel/core/initdata.h>

extern int crypto_x86_aes_submit(crypto_request*r);

static bool x86_ni_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	return algorithm==CRYPTO_ALGORITHM_AES_XTS&&x86_cpu_has_aes();
}

static int x86_ni_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	return crypto_x86_aes_submit(r);
}

static const crypto_provider_ops x86_ni_ops={
	.supports=x86_ni_supports,
	.submit=x86_ni_submit,
};
static crypto_provider x86_ni_provider={
	.name="x86-aes-ni",
	.ops=&x86_ni_ops,
	.priority=50,
};

static void x86_ni_init(void){
	if(x86_cpu_has_aes())crypto_provider_register(&x86_ni_provider);
}
KERNEL_CONSTRUCTOR(x86_ni_init);
