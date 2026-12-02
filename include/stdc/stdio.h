#ifndef _STDIO_H
#define _STDIO_H
#include<stddef.h>
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stdarg.h>
#include<sys/types.h>
#endif
#define EOF (-1)

#define BUFSIZ 1024
#define FILENAME_MAX 4096
#define L_tmpnam 20
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

typedef struct __stdio_file FILE;

#ifdef USER
extern FILE*stdin;
extern FILE*stdout;
extern FILE*stderr;
#endif
#if defined(HAVE_ssize_t)
#if defined(cdecl_attr_printf)
extern ssize_t printf(const char*fmt,...) cdecl_attr_printf(1,2);
extern ssize_t sprintf(char*buf,const char*fmt,...) cdecl_attr_printf(2,3);
extern ssize_t snprintf(char*buf,size_t cnt,const char*fmt,...) cdecl_attr_printf(3,4);
extern ssize_t snlprintf(char*buf,size_t cnt,const char*fmt,...) cdecl_attr_printf(3,4);
#endif
extern ssize_t asprintf(char**str,const char*fmt,...);
#if defined(HAVE_va_list)
extern ssize_t vprintf(const char*fmt,va_list va);
extern ssize_t vsprintf(char*buf,const char*fmt,va_list va);
extern ssize_t vasprintf(char**str,const char*fmt,va_list va);
#if defined(HAVE_size_t)
extern ssize_t vsnprintf(char*buf,size_t cnt,const char*fmt,va_list va);
extern ssize_t vsnlprintf(char*buf,size_t cnt,const char*fmt,va_list va);
#endif
#endif
#endif
extern int putchar(char ch);
extern int puts(const char*str);
extern int put(const char*str);
extern int rename(const char*old,const char*new);
extern int renameat(int olddir,const char*old,int newdir,const char*new);
#ifdef USER
extern FILE*fopen(const char*restrict path,const char*restrict mode);
extern FILE*freopen(const char*restrict path,const char*restrict mode,FILE*restrict stream);
extern FILE*fdopen(int fd,const char*mode);
extern int fclose(FILE*stream);
extern int fflush(FILE*stream);
extern size_t fread(void*restrict buffer,size_t size,size_t count,FILE*restrict stream);
extern size_t fwrite(
	const void*restrict buffer,size_t size,size_t count,FILE*restrict stream
);
extern char*fgets(char*restrict buffer,int length,FILE*restrict stream);
extern int fgetc(FILE*stream);
extern int getc(FILE*stream);
extern int getchar(void);
extern int fputs(const char*restrict text,FILE*restrict stream);
extern int fputc(int character,FILE*stream);
extern int putc(int character,FILE*stream);
extern int ungetc(int character,FILE*stream);
extern ssize_t getdelim(
	char**restrict buffer,size_t*restrict size,int delimiter,FILE*restrict stream
);
extern ssize_t getline(
	char**restrict buffer,size_t*restrict size,FILE*restrict stream
);
extern int sscanf(const char*restrict text,const char*restrict format,...)
	cdecl_attr(format(scanf,2,3));
extern int vsscanf(
	const char*restrict text,const char*restrict format,va_list arguments
);
extern ssize_t fprintf(FILE*restrict stream,const char*restrict format,...)
	cdecl_attr_printf(2,3);
extern ssize_t vfprintf(
	FILE*restrict stream,const char*restrict format,va_list arguments
);
extern int feof(FILE*stream);
extern int ferror(FILE*stream);
extern void clearerr(FILE*stream);
extern int fileno(FILE*stream);
extern int fseek(FILE*stream,long offset,int origin);
extern long ftell(FILE*stream);
extern void rewind(FILE*stream);
extern int setvbuf(FILE*restrict stream,char*restrict buffer,int mode,size_t size);
extern void setbuf(FILE*restrict stream,char*restrict buffer);
extern void perror(const char*prefix);
#endif
#ifdef __cplusplus
}
#endif
#endif
