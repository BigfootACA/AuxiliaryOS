/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<time.h>
#include<unistd.h>
extern int logd_test_clock_gettime(clockid_t clock,struct timespec*value);
static size_t audit_read_bytes;
static unsigned audit_sync_calls;
static ssize_t audit_test_pread(int fd,void*buffer,size_t length,off_t offset){
	audit_read_bytes+=length;
	return pread(fd,buffer,length,offset);
}
static int audit_test_fsync(int fd)
{
	audit_sync_calls++;
	return fsync(fd);
}
#define clock_gettime logd_test_clock_gettime
#define pread audit_test_pread
#define fsync audit_test_fsync
#include"../store.c"
#undef pread
#undef fsync

void logd_test_security_resume(logd*d,void(*check)(bool,const char*)){
	char path[80],rotated[84],padding[512];
	const char*first="\n{\"boot\":\"unit-boot\",\"seq\":7}\n{\"type\":\"LOST\"}\n{\"partial\":";
	const char*begin="{\"boot\":\"unit-boot\",\"seq\":17}\n{\"type\":\"LOST\",\"padding\":\"";
	const char*end="\"}\n{\"partial\":";
	int fd;
	bool written=true;
	snprintf(path,sizeof(path),"/tmp/logd-audit-resume-%d",getpid());
	snprintf(rotated,sizeof(rotated),"%s.1",path);
	logd_init(d);
	d->security_path=path;
	strcpy(d->boot,"unit-boot");
	memset(padding,'x',sizeof(padding));
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0)written=false;
	if(written)for(unsigned i=0;i<32;i++)
		if(write(fd,padding,sizeof(padding))!=(ssize_t)sizeof(padding))written=false;
	if(written&&write(fd,first,strlen(first))!=(ssize_t)strlen(first))written=false;
	if(fd>=0)close(fd);
	check(written,"create audit cursor fixture");
	if(!written)goto done;
	audit_read_bytes=0;
	check(security_resume(d)==0&&d->security_seq==7&&audit_read_bytes==strlen(first),
		"resume from the last complete record without reading the whole tail");
	fd=open(path,O_WRONLY|O_TRUNC);
	written=fd>=0;
	if(written&&write(fd,begin,strlen(begin))!=(ssize_t)strlen(begin))written=false;
	if(written)for(unsigned i=0;i<3;i++)
		if(write(fd,padding,sizeof(padding))!=(ssize_t)sizeof(padding))written=false;
	if(written&&write(fd,end,strlen(end))!=(ssize_t)strlen(end))written=false;
	if(fd>=0)close(fd);
	check(written,"create multi-block audit cursor fixture");
	if(!written)goto done;
	d->security_seq=0;audit_read_bytes=0;
	check(security_resume(d)==0&&d->security_seq==17&&audit_read_bytes>512,
		"resume past a long lost record and an incomplete tail");
	check(rename(path,rotated)==0,"rotate audit cursor fixture");
	d->security_seq=0;audit_read_bytes=0;
	check(security_resume(d)==0&&d->security_seq==17,
		"resume from the rotated file when the current file is missing");
done:
	unlink(path);unlink(rotated);
	d->security_path=NULL;
}

void logd_test_security_sync(logd *d, void (*check)(bool, const char *))
{
	char path[128];
	snprintf(path, sizeof(path), "/data/log/security/sync-test-%d", getpid());
	logd_init(d);
	d->security_path = path;
	strcpy(d->boot, "unit-boot");
	audit_sync_calls = 0;
	bool written = security_write(d, "{}\n", 3) == 0 && security_write(d, "{}\n", 3) == 0;
	check(written && audit_sync_calls == 0, "security writes share a pending sync batch");
	check(written && logd_security_sync(d) == 0 && audit_sync_calls == 1,
		"security batch is synced once");
	check(written && logd_security_sync(d) == 0 && audit_sync_calls == 1,
		"clean security batch does not sync again");
	logd_security_close(d);
	unlink(path);
	d->security_path = NULL;
}
