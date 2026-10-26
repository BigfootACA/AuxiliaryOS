/* Small POSIX stdio layer over AuxiliaryOS file descriptors. */
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<unistd.h>
#include<fcntl.h>
#include<errno.h>
#include<pthread.h>

#define FILE_READ  0x01U
#define FILE_WRITE 0x02U
#define FILE_STATIC 0x04U

struct __stdio_file{
	int fd;
	unsigned flags;
	unsigned eof;
	unsigned error;
	int pushback;
	pthread_mutex_t lock;
};

static FILE standard_input={0,FILE_READ|FILE_STATIC,0,0,-1,PTHREAD_MUTEX_INITIALIZER};
static FILE standard_output={1,FILE_WRITE|FILE_STATIC,0,0,-1,PTHREAD_MUTEX_INITIALIZER};
static FILE standard_error={2,FILE_WRITE|FILE_STATIC,0,0,-1,PTHREAD_MUTEX_INITIALIZER};
FILE*stdin=&standard_input;
FILE*stdout=&standard_output;
FILE*stderr=&standard_error;

static int mode_flags(const char*mode,unsigned*stream_flags){
	int flags;
	if(!mode||!mode[0]){errno=EINVAL;return -1;}
	switch(mode[0]){
	case 'r':flags=O_RDONLY;*stream_flags=FILE_READ;break;
	case 'w':flags=O_WRONLY|O_CREAT|O_TRUNC;*stream_flags=FILE_WRITE;break;
	case 'a':flags=O_WRONLY|O_CREAT|O_APPEND;*stream_flags=FILE_WRITE;break;
	default:errno=EINVAL;return -1;
	}
	for(mode++;*mode;mode++)switch(*mode){
	case '+':flags=(flags&~O_ACCMODE)|O_RDWR;*stream_flags=FILE_READ|FILE_WRITE;break;
	case 'x':flags|=O_EXCL;break;
	case 'e':flags|=O_CLOEXEC;break;
	case 'b':break;
	default:errno=EINVAL;return -1;
	}
	return flags;
}

FILE*fdopen(int fd,const char*mode){
	FILE*stream;
	unsigned stream_flags;
	if(mode_flags(mode,&stream_flags)<0)return NULL;
	if(fd<0){errno=EBADF;return NULL;}
	if(!(stream=calloc(1,sizeof(*stream))))return NULL;
	stream->fd=fd;
	stream->flags=stream_flags;
	stream->pushback=-1;
	pthread_mutex_init(&stream->lock,NULL);
	return stream;
}

FILE*fopen(const char*restrict path,const char*restrict mode){
	FILE*stream;
	unsigned stream_flags;
	int flags,fd;
	if(!path){errno=EINVAL;return NULL;}
	if((flags=mode_flags(mode,&stream_flags))<0)return NULL;
	if((fd=open(path,flags,0666))<0)return NULL;
	if(!(stream=calloc(1,sizeof(*stream)))){close(fd);return NULL;}
	stream->fd=fd;
	stream->flags=stream_flags;
	stream->pushback=-1;
	pthread_mutex_init(&stream->lock,NULL);
	return stream;
}

FILE*freopen(const char*restrict path,const char*restrict mode,FILE*restrict stream){
	unsigned stream_flags=0,old_flags;
	int old_fd,flags,fd=-1,error=0,locked;
	if(!stream){errno=EINVAL;return NULL;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return NULL;}
	old_fd=stream->fd;old_flags=stream->flags;
	stream->fd=-1;
	if(!path){error=EINVAL;goto done;}
	if((flags=mode_flags(mode,&stream_flags))<0){error=errno;goto done;}
	if((fd=open(path,flags,0666))<0){error=errno;goto done;}
	if(old_fd>=0&&fd!=old_fd){
		if(dup2(fd,old_fd)<0){error=errno;close(fd);goto done;}
		close(fd);fd=old_fd;
		if((flags&O_CLOEXEC)&&fcntl(fd,F_SETFD,FD_CLOEXEC)<0){
			error=errno;goto done;
		}
	}
	stream->fd=fd;
	stream->flags=stream_flags|(old_flags&FILE_STATIC);
	stream->eof=stream->error=0;stream->pushback=-1;
done:
	if(error&&old_fd>=0)close(old_fd);
	pthread_mutex_unlock(&stream->lock);
	if(error){
		if(!(old_flags&FILE_STATIC)){
			pthread_mutex_destroy(&stream->lock);free(stream);
		}
		errno=error;return NULL;
	}
	return stream;
}

int fclose(FILE*stream){
	int result,locked;
	unsigned flags;
	if(!stream){errno=EINVAL;return EOF;}
	locked=pthread_mutex_lock(&stream->lock);
	if(locked){errno=locked;return EOF;}
	result=close(stream->fd);
	flags=stream->flags;
	stream->fd=-1;
	pthread_mutex_unlock(&stream->lock);
	if(!(flags&FILE_STATIC)){
		pthread_mutex_destroy(&stream->lock);
		free(stream);
	}
	return result<0?EOF:0;
}

int fflush(FILE*stream){
	if(!stream)return 0;
	if(stream->fd<0){errno=EBADF;return EOF;}
	return 0;
}

static ssize_t stream_read(FILE*stream,void*buffer,size_t length){
	uint8_t*out=buffer;
	size_t done=0;
	ssize_t result;
	if(stream->pushback>=0&&length){
		out[done++]=(uint8_t)stream->pushback;
		stream->pushback=-1;
	}
	while(done<length){
		result=read(stream->fd,out+done,length-done);
		if(result>0){done+=(size_t)result;continue;}
		if(result==0){stream->eof=1;break;}
		if(errno==EINTR)continue;
		stream->error=1;
		return done?(ssize_t)done:-1;
	}
	return (ssize_t)done;
}

size_t fread(void*restrict buffer,size_t size,size_t count,FILE*restrict stream){
	size_t length;
	ssize_t result;
	int locked;
	if(!stream||(!buffer&&size&&count)){errno=EINVAL;return 0;}
	if(size&&count>SIZE_MAX/size){errno=EOVERFLOW;stream->error=1;return 0;}
	length=size*count;
	if(!length)return 0;
	if(!(stream->flags&FILE_READ)){errno=EBADF;stream->error=1;return 0;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return 0;}
	result=stream_read(stream,buffer,length);
	pthread_mutex_unlock(&stream->lock);
	return result>0?(size_t)result/size:0;
}

static ssize_t stream_write(FILE*stream,const void*buffer,size_t length){
	const uint8_t*input=buffer;
	size_t done=0;
	ssize_t result;
	while(done<length){
		result=write(stream->fd,input+done,length-done);
		if(result>0){done+=(size_t)result;continue;}
		if(result<0&&errno==EINTR)continue;
		stream->error=1;
		return done?(ssize_t)done:-1;
	}
	return (ssize_t)done;
}

size_t fwrite(
	const void*restrict buffer,size_t size,size_t count,FILE*restrict stream
){
	size_t length;
	ssize_t result;
	int locked;
	if(!stream||(!buffer&&size&&count)){errno=EINVAL;return 0;}
	if(size&&count>SIZE_MAX/size){errno=EOVERFLOW;stream->error=1;return 0;}
	length=size*count;
	if(!length)return 0;
	if(!(stream->flags&FILE_WRITE)){errno=EBADF;stream->error=1;return 0;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return 0;}
	result=stream_write(stream,buffer,length);
	pthread_mutex_unlock(&stream->lock);
	return result>0?(size_t)result/size:0;
}

int fgetc(FILE*stream){
	unsigned char value;
	int locked;
	ssize_t result;
	if(!stream||!(stream->flags&FILE_READ)){errno=EBADF;return EOF;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return EOF;}
	result=stream_read(stream,&value,1);
	pthread_mutex_unlock(&stream->lock);
	return result==1?(int)value:EOF;
}

int getc(FILE*stream){ return fgetc(stream); }
int getchar(void){ return fgetc(stdin); }

char*fgets(char*restrict buffer,int length,FILE*restrict stream){
	int index=0,character;
	if(!buffer||!stream||length<=0){errno=EINVAL;return NULL;}
	while(index+1<length){
		character=fgetc(stream);
		if(character==EOF)break;
		buffer[index++]=(char)character;
		if(character=='\n')break;
	}
	if(index==0)return NULL;
	buffer[index]=0;
	return buffer;
}

int ungetc(int character,FILE*stream){
	int result=EOF,locked;
	if(!stream||character==EOF){errno=EINVAL;return EOF;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return EOF;}
	if(stream->pushback<0){
		stream->pushback=(unsigned char)character;
		stream->eof=0;
		result=(unsigned char)character;
	}
	pthread_mutex_unlock(&stream->lock);
	return result;
}

int fputc(int character,FILE*stream){
	unsigned char value=(unsigned char)character;
	return fwrite(&value,1,1,stream)==1?(int)value:EOF;
}

int putc(int character,FILE*stream){ return fputc(character,stream); }

int fputs(const char*restrict text,FILE*restrict stream){
	size_t length;
	if(!text){errno=EINVAL;return EOF;}
	length=strlen(text);
	return fwrite(text,1,length,stream)==length?0:EOF;
}

ssize_t vfprintf(
	FILE*restrict stream,const char*restrict format,va_list arguments
){
	char*text;
	ssize_t length,result;
	va_list copy;
	int locked;
	if(!stream||!format){errno=EINVAL;return -1;}
	va_copy(copy,arguments);
	length=vasprintf(&text,format,copy);
	va_end(copy);
	if(length<0)return -1;
	if(!(stream->flags&FILE_WRITE)){free(text);errno=EBADF;return -1;}
	if((locked=pthread_mutex_lock(&stream->lock))){free(text);errno=locked;return -1;}
	result=stream_write(stream,text,(size_t)length);
	pthread_mutex_unlock(&stream->lock);
	free(text);
	return result;
}

ssize_t fprintf(FILE*restrict stream,const char*restrict format,...){
	va_list arguments;
	ssize_t result;
	va_start(arguments,format);
	result=vfprintf(stream,format,arguments);
	va_end(arguments);
	return result;
}

int feof(FILE*stream){ return stream?(int)stream->eof:0; }
int ferror(FILE*stream){ return stream?(int)stream->error:0; }
void clearerr(FILE*stream){ if(stream)stream->eof=stream->error=0; }
int fileno(FILE*stream){ if(!stream){errno=EINVAL;return -1;}return stream->fd; }

int fseek(FILE*stream,long offset,int origin){
	off_t result;
	int locked;
	if(!stream){errno=EINVAL;return -1;}
	if((locked=pthread_mutex_lock(&stream->lock))){errno=locked;return -1;}
	result=lseek(stream->fd,(off_t)offset,origin);
	if(result>=0){stream->eof=0;stream->pushback=-1;}
	pthread_mutex_unlock(&stream->lock);
	return result<0?-1:0;
}

long ftell(FILE*stream){
	off_t result;
	if(!stream){errno=EINVAL;return -1;}
	result=lseek(stream->fd,0,SEEK_CUR);
	if(result>__LONG_MAX__||result<(-__LONG_MAX__-1)){errno=EOVERFLOW;return -1;}
	return (long)result;
}

void rewind(FILE*stream){
	if(fseek(stream,0,SEEK_SET)==0)clearerr(stream);
}

int setvbuf(FILE*restrict stream,char*restrict buffer,int mode,size_t size){
	(void)buffer;(void)size;
	if(!stream||(mode!=_IOFBF&&mode!=_IOLBF&&mode!=_IONBF)){
		errno=EINVAL;return -1;
	}
	return 0;
}

void setbuf(FILE*restrict stream,char*restrict buffer){
	(void)setvbuf(stream,buffer,buffer?_IOFBF:_IONBF,BUFSIZ);
}

ssize_t getdelim(
	char**restrict buffer,size_t*restrict size,int delimiter,FILE*restrict stream
){
	char*grown;
	size_t used=0,capacity;
	int character;
	if(!buffer||!size||!stream){errno=EINVAL;return -1;}
	capacity=*size;
	if(!*buffer||capacity<2){
		capacity=BUFSIZ;
		if(!(grown=realloc(*buffer,capacity)))return -1;
		*buffer=grown;
		*size=capacity;
	}
	while((character=fgetc(stream))!=EOF){
		if(used+1>=capacity){
			if(capacity>SIZE_MAX/2){errno=EOVERFLOW;return -1;}
			capacity*=2;
			if(!(grown=realloc(*buffer,capacity)))return -1;
			*buffer=grown;
			*size=capacity;
		}
		(*buffer)[used++]=(char)character;
		if(character==(unsigned char)delimiter)break;
	}
	if(!used)return -1;
	(*buffer)[used]=0;
	return (ssize_t)used;
}

ssize_t getline(
	char**restrict buffer,size_t*restrict size,FILE*restrict stream
){
	return getdelim(buffer,size,'\n',stream);
}

void perror(const char*prefix){
	const char*message=strerror(errno);
	if(prefix&&*prefix)fprintf(stderr,"%s: %s\n",prefix,message);
	else fprintf(stderr,"%s\n",message);
}
