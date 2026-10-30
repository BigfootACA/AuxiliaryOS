/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Static glibc startup: PT_TLS setup and the Linux initial auxiliary vector. */
#include <elf.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/auxv.h>
#include <unistd.h>

static _Thread_local int tls_cookie = 37;
extern char **environ;

static int auxv_present(unsigned long key)
{
	char **env = environ;
	unsigned long *auxv;

	while (*env)
		env++;
	auxv = (unsigned long *)(env + 1);
	while (*auxv) {
		if (auxv[0] == key)
			return 1;
		auxv += 2;
	}
	return 0;
}

static int nonzero(const void *data, size_t size)
{
	const unsigned char *bytes = data;

	for (size_t i = 0; i < size; i++)
		if (bytes[i])
			return 1;
	return 0;
}

int main(void)
{
	unsigned long phdr = getauxval(AT_PHDR);
	unsigned long phnum = getauxval(AT_PHNUM);
	unsigned long phent = getauxval(AT_PHENT);
	unsigned long random = getauxval(AT_RANDOM);
	unsigned long hwcap = getauxval(AT_HWCAP);
	unsigned long minsig = getauxval(AT_MINSIGSTKSZ);
	const Elf64_Phdr *ph = (const Elf64_Phdr *)phdr;
	int have_tls = 0;

	if (tls_cookie != 37) {
		fprintf(stderr, "lost initial PT_TLS value\n");
		return 10;
	}
	tls_cookie = 91;
	if (tls_cookie != 91) {
		fprintf(stderr, "lost updated PT_TLS value\n");
		return 11;
	}
	if (!phdr || !phnum || phent != sizeof(Elf64_Phdr)) {
		fprintf(stderr, "bad program header auxv\n");
		return 12;
	}
	for (unsigned long i = 0; i < phnum; i++)
		if (ph[i].p_type == PT_TLS)
			have_tls = 1;
	if (!have_tls) {
		fprintf(stderr, "program headers have no PT_TLS\n");
		return 13;
	}
	if (!random || !nonzero((const void *)random, 16)) {
		fprintf(stderr, "AT_RANDOM is missing or zero\n");
		return 14;
	}
	if (getauxval(AT_PAGESZ) != 4096) {
		fprintf(stderr, "bad AT_PAGESZ\n");
		return 15;
	}
	if (getauxval(AT_SECURE)) {
		fprintf(stderr, "unexpected AT_SECURE\n");
		return 16;
	}
	if (!getauxval(AT_EXECFN)) {
		fprintf(stderr, "missing AT_EXECFN\n");
		return 17;
	}
	if (minsig < 5120) {
		fprintf(stderr, "bad AT_MINSIGSTKSZ %lu\n", minsig);
		return 18;
	}
	if (!hwcap || !auxv_present(AT_HWCAP2)) {
		fprintf(stderr, "missing CPU feature auxv\n");
		return 19;
	}
	puts("LINUX_STATIC_TLS_PASS: PT_TLS and auxv verified");
	return 0;
}
