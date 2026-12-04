#include "kobako_ayatsuri_track.h"

#include "ayatsuri/ayatsuri_pose_track.h"
#include "hal/disp.h"
#include "kobako_api.h"
#include "kobako_fs.h"
#include "kobako_kasane.h"
#include "miniz.h"
#include <stdlib.h>
#include <string.h>

enum { TRACK_CLEAR=0x0884 };
static struct {
    ay_pose_track *track;
    ay_pose_track_info info;
    uint16_t *front,*back;
    bool pending,shown;
} player;

static JSValue fail(JSContext *ctx,const char *op,const char *code,const char *why){
    return kobako_api_throw(ctx,code,op,why,false,KOBAKO_OUTCOME_NOT_APPLIED);
}

static bool read_uint(JSContext *ctx,JSValueConst value,unsigned limit,unsigned *out){
    double n;
    if(!JS_IsNumber(value)||JS_ToFloat64(ctx,&n,value)<0||!(n>=0&&n<limit)||(unsigned)n!=n)
        return false;
    *out=(unsigned)n;
    return true;
}

static const uint16_t *visible_pixels(void){return player.pending?player.back:player.front;}

static ksn_result read_rows(void *ctx,uint16_t variant,uint16_t frame,uint16_t y,
        uint16_t rows,uint16_t x,uint16_t count,uint16_t *dst,uint16_t stride){
    (void)ctx;
    const unsigned w=player.info.width,h=player.info.height;
    if(variant||frame||!dst||y>h||rows>h-y||x>w||count>w-x||stride<count)return KSN_INVALID;
    const uint16_t *source=visible_pixels();
    for(unsigned r=0;r<rows;r++){
        uint16_t *line=dst+r*stride;
        if(source&&(player.shown||player.pending))memcpy(line,source+(y+r)*w+x,count*sizeof *line);
        else for(unsigned i=0;i<count;i++)line[i]=TRACK_CLEAR;
    }
    return KSN_OK;
}
static ksn_result read_span(void *ctx,uint16_t variant,uint16_t frame,uint16_t y,
        uint16_t x,uint16_t count,uint16_t *dst,uint8_t *alpha){
    if(!alpha)return KSN_INVALID;
    const ksn_result result=read_rows(ctx,variant,frame,y,1,x,count,dst,count);
    if(result==KSN_OK)memset(alpha,255,count);
    return result;
}

static void release_track(void){
    ay_pose_track_close(player.track);player.track=NULL;
    free(player.front);player.front=NULL;free(player.back);player.back=NULL;
    player.pending=player.shown=false;
}

static bool inflate_key(void *context,uint8_t *out,size_t out_size,const uint8_t *in,size_t in_size){
    (void)context;
    /* Before rasterization the next image belongs to this call and contains
     * no live pixels. Reuse it for the inflater on normal-size tracks. */
    const size_t frame_bytes=(size_t)player.info.width*player.info.height*sizeof *player.back;
    const bool reuse=player.back&&frame_bytes>=sizeof(tinfl_decompressor);
    tinfl_decompressor *inflater=reuse?(void *)player.back:malloc(sizeof *inflater);
    if(!inflater)return false;
    tinfl_init(inflater);
    size_t written=out_size,consumed=in_size;
    const tinfl_status status=tinfl_decompress(inflater,in,&consumed,out,out,&written,
        TINFL_FLAG_PARSE_ZLIB_HEADER|TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if(!reuse)free(inflater);
    return status==TINFL_STATUS_DONE&&written==out_size&&consumed==in_size;
}
void kobako_ayatsuri_track_reset(void){
    release_track();
    player.info=(ay_pose_track_info){0};
}
bool kobako_ayatsuri_track_pending(void){return player.pending;}
void kobako_ayatsuri_track_present_result(ksn_result result){
    if(player.pending&&result==KSN_OK){
        uint16_t *prior=player.front;player.front=player.back;player.back=prior;
        player.shown=true;player.pending=false;
    }
}

JSValue kobako_ayatsuri_track_open(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;
    const char *op="ayatsuri.trackOpen";
    if(argc!=1||!JS_IsString(argv[0]))
        return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"expected an assets:/ track path");
    if(player.track)return fail(ctx,op,KOBAKO_ERR_BUSY,"a track is already open");
    size_t length=0,bytes=0;
    const char *path=JS_ToCStringLen(ctx,&length,argv[0]);
    if(!path)return JS_EXCEPTION;
    const uint8_t *data;
    const char *error=kobako_fs_asset_view(path,length,&data,&bytes);
    JS_FreeCString(ctx,path);
    if(error)return fail(ctx,op,error,"track asset not found");
    ay_pose_track_info info;
    ay_pose_track *track=ay_pose_track_open_with_inflate(data,bytes,&info,inflate_key,NULL);
    if(!track)return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"invalid track or insufficient workspace");
    if(player.info.width&&(player.info.width!=info.width||player.info.height!=info.height)){
        ay_pose_track_close(track);
        return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"presentation size is fixed for the session");
    }
    const size_t count=(size_t)info.width*info.height;
    player.track=track;player.front=malloc(count*sizeof *player.front);player.back=malloc(count*sizeof *player.back);
    if(!player.front||!player.back){
        release_track();return fail(ctx,op,KOBAKO_ERR_OUT_OF_MEMORY,"track frames do not fit");
    }
    const ksn_image_port port={.width=info.width,.height=info.height,.variants=1,.frames=1,
        .read_span=read_span,.opaque=true,.read_rows=read_rows};
    JSValue image=kobako_kasane_track_resource(ctx,&port);
    if(!JS_IsException(image)){
        if(JS_DefinePropertyValueStr(ctx,image,"poses",JS_NewUint32(ctx,info.poses),JS_PROP_ENUMERABLE)>=0&&
           JS_DefinePropertyValueStr(ctx,image,"loopStart",JS_NewUint32(ctx,info.loop_start),JS_PROP_ENUMERABLE)>=0&&
           JS_DefinePropertyValueStr(ctx,image,"periodMs",JS_NewUint32(ctx,info.period_ms),JS_PROP_ENUMERABLE)>=0){
            player.info=info;return image;
        }
        JS_FreeValue(ctx,image);
    }
    /* The image port has already been registered at these dimensions. */
    player.info=info;release_track();
    return JS_EXCEPTION;
}

JSValue kobako_ayatsuri_track_frame(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;
    const char *op="ayatsuri.trackFrame";
    unsigned pose;
    if(!player.track)return fail(ctx,op,KOBAKO_ERR_CLOSED,"no track open");
    if((argc!=1&&argc!=4)||!read_uint(ctx,argv[0],player.info.poses,&pose))
        return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"pose index out of range");
    ay_pose_track_view view;
    if(argc==4&&(!read_uint(ctx,argv[1],251,&view.scale_percent)||view.scale_percent<100||
                  !read_uint(ctx,argv[2],player.info.width,&view.center_x)||
                  !read_uint(ctx,argv[3],player.info.height,&view.center_y)))
        return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"expected a zoom percent and viewport center");
    if(player.pending)return JS_FALSE;
    disp_join();
    if(!kobako_kasane_track_can_stage())return JS_FALSE;
    const unsigned w=player.info.width,h=player.info.height;
    if(!ay_pose_track_render_view(player.track,pose,argc==4?&view:NULL,TRACK_CLEAR,player.back,(size_t)w*h))
        return fail(ctx,op,KOBAKO_ERR_INVALID_ARGUMENT,"track could not be rendered");
    ksn_damage damage={0};
    for(unsigned y=0;y<h;y+=8){
        if(!player.shown){
            damage.bands|=UINT32_C(1)<<(y/8);
            damage.x1[y/8]=w;
            continue;
        }
        const unsigned bottom=y+8<h?y+8:h;
        unsigned x0=w,x1=0;
        for(unsigned row=y;row<bottom;row++){
            const unsigned base=row*w;
            for(unsigned x=0;x<w;x++){
                const uint16_t old=player.front[base+x];
                if(old==player.back[base+x])continue;
                if(x<x0)x0=x;
                if(x>=x1)x1=x+1;
            }
        }
        if(x0<x1){
            damage.bands|=UINT32_C(1)<<(y/8);
            damage.x0[y/8]=x0;damage.x1[y/8]=x1;
        }
    }
    player.pending=true;
    if(!kobako_kasane_track_invalidate(&damage))kobako_ayatsuri_track_present_result(KSN_OK);
    return JS_TRUE;
}

JSValue kobako_ayatsuri_track_close(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;(void)argv;
    if(argc)return fail(ctx,"ayatsuri.trackClose",KOBAKO_ERR_INVALID_ARGUMENT,"expected no arguments");
    disp_join();
    release_track();
    return JS_UNDEFINED;
}
