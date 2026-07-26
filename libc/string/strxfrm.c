#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strxfrm_fallback(char*dest,const char*src,size_t n){
        size_t l=strlen(src);
        if(n>l)strcpy(dest,src);
        return l;
}
