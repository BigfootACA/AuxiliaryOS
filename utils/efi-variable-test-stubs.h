/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
enum{IPCBUS_TYPE_NULL,IPCBUS_TYPE_MAP,IPCBUS_TYPE_BLOB,IPCBUS_TYPE_STRING,IPCBUS_TYPE_INT,IPCBUS_TYPE_ARRAY};
typedef struct{int type;const void*data;size_t length;int64_t integer;}ipcbus_view;
typedef struct{ipcbus_view value;}ipcbus_message;
typedef struct{int error;void*buf;size_t len;}ipcbus_writer;
typedef struct{int status;ipcbus_view value;}ipcbus_result;
extern ipcbus_view fields[4];
static inline int ipcbus_view_type(ipcbus_view v){return v.type;}
static inline size_t ipcbus_view_count(ipcbus_view v){return v.type==IPCBUS_TYPE_MAP?4:0;}
static inline const char*ipcbus_view_key_at(ipcbus_view v,size_t i,size_t*n){
    (void)v;static const char*keys[]={"Name","Guid","Attributes","Data"};
    if(i>=4)return NULL;*n=strlen(keys[i]);return keys[i];
}
static inline ipcbus_view ipcbus_view_get(ipcbus_view v,const char*name){
    (void)v;const char*keys[]={"Name","Guid","Attributes","Data"};
    for(unsigned i=0;i<4;i++)if(!strcmp(keys[i],name))return fields[i];
    return (ipcbus_view){0};
}
static inline ipcbus_view ipcbus_view_at(ipcbus_view v,size_t i){(void)i;return v;}
static inline const char*ipcbus_view_string(ipcbus_view v,size_t*n){if(n)*n=v.length;return v.type==IPCBUS_TYPE_STRING?v.data:NULL;}
static inline const void*ipcbus_view_blob(ipcbus_view v,size_t*n){if(n)*n=v.length;return v.type==IPCBUS_TYPE_BLOB?v.data:NULL;}
static inline bool ipcbus_view_int(ipcbus_view v,int64_t*n){if(n)*n=v.integer;return v.type==IPCBUS_TYPE_INT;}
static inline void ipcbus_writer_init(ipcbus_writer*w,void*unused,size_t size){(void)unused;(void)size;*w=(ipcbus_writer){0};}
static inline void ipcbus_writer_fini(ipcbus_writer*w){(void)w;}
#define ipcbus_write_map_begin(w) ((void)(w))
#define ipcbus_write_map_end(w) ((void)(w))
#define ipcbus_write_array_begin(w) ((void)(w))
#define ipcbus_write_array_end(w) ((void)(w))
#define ipcbus_write_key(w,k) ((void)(w),(void)(k))
#define ipcbus_write_string(w,k) ((void)(w),(void)(k))
#define ipcbus_write_blob(w,k,n) ((void)(w),(void)(k),(void)(n))
#define ipcbus_write_int(w,n) ((void)(w),(void)(n))
#define ipcbus_write_null(w) ((void)(w))
#define ipcbus_write_view(w,v) ((void)(w),(void)(v))
extern int ipcbus_call_method(int,const char*,const char*,void*,ipcbus_result*);
extern int ipcbus_call_method_writer(int,const char*,const char*,ipcbus_writer*,ipcbus_result*);
extern int ipcbus_read_property(int,const char*,const char*,ipcbus_result*);
extern void ipcbus_result_release(int,ipcbus_result*);
