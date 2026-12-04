#ifndef KOBAKO_AYATSURI_TRACK_H
#define KOBAKO_AYATSURI_TRACK_H

#include "ui/kasane/ksn_core.h"
#ifdef ESP_PLATFORM
#include "quickjs.h"
JSValue kobako_ayatsuri_track_open(JSContext *,JSValueConst,int,JSValueConst *);
JSValue kobako_ayatsuri_track_frame(JSContext *,JSValueConst,int,JSValueConst *);
JSValue kobako_ayatsuri_track_close(JSContext *,JSValueConst,int,JSValueConst *);
bool kobako_ayatsuri_track_pending(void);
void kobako_ayatsuri_track_present_result(ksn_result);
void kobako_ayatsuri_track_reset(void);
#else
static inline bool kobako_ayatsuri_track_pending(void){return false;}
static inline void kobako_ayatsuri_track_present_result(ksn_result result){(void)result;}
static inline void kobako_ayatsuri_track_reset(void){}
#endif
#endif
