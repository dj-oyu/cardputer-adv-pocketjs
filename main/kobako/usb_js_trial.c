#include "usb_js_trial.h"
#include <stdlib.h>
#include <string.h>

// No transport or filesystem calls here; the same receiver is host-tested.
static void discard(usb_js_trial_t *t) {
    free(t->source);
    t->source=NULL;
    t->size=t->used=0;
    t->session=t->crc=0;
}

void usb_js_trial_close(usb_js_trial_t *t) {
    discard(t);
    t->deadline_ms=0;
}

void usb_js_trial_arm(usb_js_trial_t *t,uint64_t now) {
    usb_js_trial_close(t);
    t->deadline_ms=now+90000;
}

bool usb_js_trial_active(usb_js_trial_t *t,uint64_t now) {
    if(t->deadline_ms && now>=t->deadline_ms) usb_js_trial_close(t);
    return t->deadline_ms!=0;
}

static uint32_t load32(const uint8_t *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static uint32_t checksum(const char *p,size_t len) {
    uint32_t crc=0xffffffffu;
    for(size_t i=0;i<len;i++) {
        crc^=(unsigned char)p[i];
        for(unsigned bit=0;bit<8;bit++) crc=(crc>>1)^(0xedb88320u & (0u-(crc&1u)));
    }
    return ~crc;
}

uint8_t usb_js_trial_handle(usb_js_trial_t *t,uint64_t now,const uint8_t *body,
                           size_t len,char **source,size_t *size) {
    *source=NULL;
    *size=0;
    if(!usb_js_trial_active(t,now)) return TRIAL_NOT_ARMED;
    if(len<TRIAL_HEADER || body[0]!=1 || (size_t)(body[2]|body[3]<<8)!=len-TRIAL_HEADER)
        return TRIAL_BAD;
    const uint8_t kind=body[1],*p=body+TRIAL_HEADER;
    const size_t n=len-TRIAL_HEADER;
    const uint32_t session=load32(body+4),offset=load32(body+8);
    if(!session) return TRIAL_BAD;
    if(kind==TRIAL_BEGIN) {
        if(n!=8 || offset!=0) return TRIAL_BAD;
        size_t want=load32(p);
        if(!want || want>TRIAL_LIMIT) return TRIAL_BAD;
        discard(t);
        t->source=malloc(want+1);
        if(!t->source) return TRIAL_MEMORY;
        t->size=want;
        t->crc=load32(p+4);
        t->session=session;
        return TRIAL_OK;
    }
    if(!t->source || session!=t->session || offset!=t->used) return TRIAL_BAD;
    if(kind==TRIAL_DATA) {
        if(!n || n>TRIAL_CHUNK || n>t->size-t->used || memchr(p,0,n)) return TRIAL_BAD;
        memcpy(t->source+t->used,p,n);
        t->used+=n;
        return TRIAL_OK;
    }
    if(kind!=TRIAL_RUN || n || t->used!=t->size) return TRIAL_BAD;
    if(checksum(t->source,t->used)!=t->crc) {
        discard(t);
        return TRIAL_BAD;
    }
    t->source[t->used]=0;
    *source=t->source;
    *size=t->used;
    t->source=NULL;
    discard(t);
    return TRIAL_OK;
}
