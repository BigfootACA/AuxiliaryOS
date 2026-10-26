#ifndef LIBZIP_ZIPFS_KERNEL_H
#define LIBZIP_ZIPFS_KERNEL_H

#include<stdint.h>
#include<time.h>

extern ssize_t snprintf(char*buffer,size_t length,const char*format,...);
extern time_t zipfs_time(time_t*result);
extern time_t zipfs_mktime(struct tm*value);
extern struct tm*zipfs_localtime_r(const time_t*value,struct tm*result);

#define time zipfs_time
#define mktime zipfs_mktime
#define localtime_r zipfs_localtime_r

#endif
