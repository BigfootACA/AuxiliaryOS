#ifndef LIBZIP_ZIPFS_TIME_H
#define LIBZIP_ZIPFS_TIME_H

#include<time.h>

extern time_t zipfs_mktime(struct tm*value);
extern struct tm*zipfs_localtime_r(const time_t*value,struct tm*result);

#endif
