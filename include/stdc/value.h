#ifndef _VALUE_H
#define _VALUE_H
#ifdef __cplusplus
extern "C"{
#endif
typedef union value_collection value_collection;
typedef union value_collection_ptr value_collection_ptr;
union value_collection{
	void*ptr;
	char*str;
	float f;
	double d;
	char c;
	short s;
	int i;
	long l;
	long long ll;
	signed char sc;
	signed short ss;
	signed int si;
	signed long sl;
	signed long long sll;
	unsigned char uc;
	unsigned short us;
	unsigned int ui;
	unsigned long ul;
	unsigned long long ull;
	unsigned char bytes[8];
	#if defined(HAVE_wchar_t)
	wchar_t*wstr;
	#endif
	#if defined(HAVE_size_t)
	size_t size;
	#endif
	#if defined(HAVE_ssize_t)
	ssize_t ssize;
	#endif
	#if defined(HAVE_bool)
	bool boolean;
	#endif
	#if defined(HAVE_int8_t)
	int8_t int8;
	#endif
	#if defined(HAVE_int16_t)
	int16_t int16;
	#endif
	#if defined(HAVE_int32_t)
	int32_t int32;
	#endif
	#if defined(HAVE_int64_t)
	int64_t int64;
	#endif
	#if defined(HAVE_uint8_t)
	uint8_t uint8;
	#endif
	#if defined(HAVE_uint16_t)
	uint16_t uint16;
	#endif
	#if defined(HAVE_uint32_t)
	uint32_t uint32;
	#endif
	#if defined(HAVE_uint64_t)
	uint64_t uint64;
	#endif
};
#define HAVE_value_collection
#if defined(static_assert)&&defined(HAVE_uint64_t)
static_assert(sizeof(value_collection)==sizeof(uint64_t),"value_collection size mismatch");
#endif
union value_collection_ptr{
	void*ptr;
	void**data;
	char*str;
	char*str_ptr;
	float*f;
	double*d;
	char*c;
	short*s;
	int*i;
	long*l;
	long long*ll;
	signed char*sc;
	signed short*ss;
	signed int*si;
	signed long*sl;
	signed long long*sll;
	unsigned char*uc;
	unsigned short*us;
	unsigned int*ui;
	unsigned long*ul;
	unsigned long long*ull;
	#if defined(HAVE_uintptr_t)
	uintptr_t n;
	#endif
	#if defined(HAVE_wchar_t)
	wchar_t*wstr;
	wchar_t**wstr_ptr;
	#endif
	#if defined(HAVE_size_t)
	size_t*size;
	#endif
	#if defined(HAVE_ssize_t)
	ssize_t*ssize;
	#endif
	#if defined(HAVE_bool)
	bool*boolean;
	#endif
	#if defined(HAVE_int8_t)
	int8_t*int8;
	#endif
	#if defined(HAVE_int16_t)
	int16_t*int16;
	#endif
	#if defined(HAVE_int32_t)
	int32_t*int32;
	#endif
	#if defined(HAVE_int64_t)
	int64_t*int64;
	#endif
	#if defined(HAVE_int128_t)
	int128_t*int128;
	#endif
	#if defined(HAVE_uint8_t)
	uint8_t*uint8;
	#endif
	#if defined(HAVE_uint16_t)
	uint16_t*uint16;
	#endif
	#if defined(HAVE_uint32_t)
	uint32_t*uint32;
	#endif
	#if defined(HAVE_uint64_t)
	uint64_t*uint64;
	#endif
	#if defined(HAVE_uint128_t)
	uint128_t*uint128;
	#endif
};
#define HAVE_value_collection_ptr
#if defined(static_assert)
static_assert(sizeof(value_collection_ptr)==sizeof(void*),"value_collection_ptr size mismatch");
#endif
#ifdef __cplusplus
}
#endif
#endif