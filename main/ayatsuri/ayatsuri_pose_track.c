#include "ayatsuri_pose_track.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

enum { HEADER_BYTES=24, BAND_ROWS=8, MAX_WIDTH=240, MAX_HEIGHT=135,
       MAX_VERTICES=2048, MAX_FACES=3072, MAX_KEYS=256, MAX_POSES=4096 };

typedef struct { int16_t x,y,z; } point;
typedef struct { unsigned first,end; } span;

struct ay_pose_track {
    ay_pose_track_info info;
    unsigned vertices,faces,keys,colors,words,bands,visibility_bytes;
    const uint8_t *triangles,*poses,*positions,*palette,*visibility;
    const uint8_t *directory,*blocks;
    ay_pose_track_inflate inflate;
    void *inflate_context;
    struct { unsigned key; uint8_t *bytes; } cache[2];
    point *frame;
    uint16_t *shades;
    uint32_t *mask;
    float *depth;
};

static unsigned u16(const uint8_t *p){return p[0]+256u*p[1];}
static size_t u32(const uint8_t *p){return u16(p)+65536u*(uint32_t)u16(p+2);}
static int s16(const uint8_t *p){
    const unsigned x=u16(p);
    return x<32768?(int)x:(int)x-65536;
}
static int lo(int a,int b){return a<b?a:b;}
static int hi(int a,int b){return a>b?a:b;}
static int mix(int a,int b,unsigned blend){
    const int d=(b-a)*(int)blend;
    return a+(d+(d>=0?127:-127))/255;
}
static uint16_t mix_color(unsigned a,unsigned b,unsigned blend){
    if(a==b||!blend)return (uint16_t)a;
    return (uint16_t)((mix(a>>11,b>>11,blend)<<11)|
        (mix((a>>5)&63,(b>>5)&63,blend)<<5)|mix(a&31,b&31,blend));
}

void ay_pose_track_close(ay_pose_track *t){
    if(!t)return;
    free(t->cache[0].bytes);free(t->cache[1].bytes);
    free(t->frame);free(t->shades);free(t->mask);free(t->depth);free(t);
}

static bool valid_xy(const uint8_t *p){
    const int x=s16(p),y=s16(p+2);
    return x>= -4096&&x<=8191&&y>= -4096&&y<=8191;
}

ay_pose_track *ay_pose_track_open_with_inflate(const uint8_t *data,size_t bytes,ay_pose_track_info *out,
                                              ay_pose_track_inflate inflate,void *context){
    if(!data||!out||bytes<HEADER_BYTES||memcmp(data,"AYTR",4))return NULL;
    const unsigned version=u16(data+4);
    if(version!=1&&(version!=2||!inflate))return NULL;
    ay_pose_track t={
        .info={u16(data+6),u16(data+8),u16(data+18),u16(data+20),u16(data+22)},
        .vertices=u16(data+10),.faces=u16(data+12),.keys=u16(data+14),.colors=u16(data+16)
    };
    if(!t.info.width||t.info.width>MAX_WIDTH||!t.info.height||t.info.height>MAX_HEIGHT||
       !t.vertices||t.vertices>MAX_VERTICES||!t.faces||t.faces>MAX_FACES||
       !t.keys||t.keys>MAX_KEYS||!t.colors||t.colors>t.faces||
       !t.info.poses||t.info.poses>MAX_POSES||t.info.loop_start>=t.info.poses||
       !t.info.period_ms||t.info.period_ms>1000)return NULL;
    t.words=(t.faces+31u)/32u;
    t.bands=(t.info.height+BAND_ROWS-1)/BAND_ROWS;
    t.visibility_bytes=(t.faces+7u)/8u;
    const size_t faces_bytes=8u*t.faces,pose_bytes=6u*t.info.poses;
    const size_t positions_bytes=6u*t.vertices*t.keys,palette_bytes=2u*t.colors*t.keys;
    const size_t prefix=HEADER_BYTES+faces_bytes+pose_bytes;
    const size_t key_bytes=6u*t.vertices+2u*t.colors+t.visibility_bytes;
    const size_t directory_bytes=4u*(t.keys+1u);
    if(version==1&&bytes!=prefix+positions_bytes+palette_bytes+t.keys*t.visibility_bytes)return NULL;
    if(version==2&&bytes<=prefix+6u*t.vertices+directory_bytes)return NULL;
    t.triangles=data+HEADER_BYTES;t.poses=t.triangles+faces_bytes;
    t.positions=t.poses+pose_bytes;
    if(version==1){
        t.palette=t.positions+positions_bytes;
        t.visibility=t.palette+palette_bytes;
    }else{
        t.directory=t.positions+6u*t.vertices;
        t.blocks=t.directory+directory_bytes;
        const size_t block_bytes=bytes-(size_t)(t.blocks-data);
        if(u32(t.directory)||u32(t.directory+4u*t.keys)!=block_bytes)return NULL;
        for(unsigned i=0;i<t.keys;i++)
            if(u32(t.directory+4u*i)>=u32(t.directory+4u*(i+1u)))return NULL;
        t.inflate=inflate;t.inflate_context=context;
    }
    for(unsigned i=0;i<t.faces;i++){
        const uint8_t *f=t.triangles+8u*i;
        if(u16(f)>=t.vertices||u16(f+2)>=t.vertices||u16(f+4)>=t.vertices||u16(f+6)>=t.colors)
            return NULL;
    }
    for(unsigned i=0;i<t.info.poses;i++){
        const uint8_t *p=t.poses+6u*i;
        if(u16(p)>=t.keys||u16(p+2)>=t.keys||u16(p+4)>255)return NULL;
    }
    for(unsigned i=0;i<(version==1?t.keys:1u)*t.vertices;i++)
        if(!valid_xy(t.positions+6u*i))return NULL;
    ay_pose_track *track=malloc(sizeof *track);
    if(!track)return NULL;
    *track=t;
    track->frame=malloc(t.vertices*sizeof *t.frame);
    track->shades=malloc(t.colors*sizeof *t.shades);
    track->mask=malloc(t.bands*t.words*sizeof *t.mask);
    track->depth=malloc(t.info.width*BAND_ROWS*sizeof *t.depth);
    if(version==2)for(unsigned i=0;i<2;i++){
        track->cache[i].key=t.keys;
        track->cache[i].bytes=malloc(key_bytes);
    }
    if(!track->frame||!track->shades||!track->mask||!track->depth||
       (version==2&&(!track->cache[0].bytes||!track->cache[1].bytes))){
        ay_pose_track_close(track);return NULL;
    }
    *out=t.info;
    return track;
}

ay_pose_track *ay_pose_track_open(const uint8_t *data,size_t bytes,ay_pose_track_info *out){
    return ay_pose_track_open_with_inflate(data,bytes,out,NULL,NULL);
}

static const uint8_t *load_key(ay_pose_track *t,unsigned key,unsigned slot){
    uint8_t *out=t->cache[slot].bytes;
    if(t->cache[slot].key==key)return out;
    t->cache[slot].key=t->keys;
    const size_t start=u32(t->directory+4u*key),end=u32(t->directory+4u*(key+1u));
    const size_t positions=6u*t->vertices;
    if(!t->inflate(t->inflate_context,out,positions+2u*t->colors+t->visibility_bytes,
                   t->blocks+start,end-start))return NULL;
    for(size_t i=0;i<positions;i+=2){
        const unsigned value=u16(t->positions+i)+u16(out+i);
        out[i]=(uint8_t)value;out[i+1]=(uint8_t)(value>>8);
    }
    for(unsigned i=0;i<t->vertices;i++)
        if(!valid_xy(out+6u*i))return NULL;
    t->cache[slot].key=key;
    return out;
}
static int edge(point a,point b,int x,int y){
    return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);
}

/* Coordinates are Q4. At the validated limits the integer edge products and
 * their difference fit in int32. Include ties using the shared-edge rule. */
static span bounds(int a,int b,int c,int extent){
    const int min=lo(lo(a,b),c),max=hi(hi(a,b),c);
    if(max<0||min>(extent-1)*16)return (span){0};
    return (span){(unsigned)((hi(min,0)+15)/16),(unsigned)lo(max/16+1,extent)};
}

static bool index_frame(ay_pose_track *t,unsigned pose,const ay_pose_track_view *view){
    const uint8_t *key=t->poses+6u*pose;
    const unsigned first=u16(key),second=u16(key+2),blend=u16(key+4);
    const uint8_t *a,*b,*pa,*pb,*visible;
    if(t->directory){
        const unsigned slot=t->cache[0].key!=first&&
            (t->cache[1].key==first||t->cache[0].key==second)?1u:0u;
        a=load_key(t,first,slot);
        b=blend&&first!=second?load_key(t,second,slot^1u):a;
        if(!a||!b)return false;
        pa=a+6u*t->vertices;pb=b+6u*t->vertices;
        visible=(blend<128?pa:pb)+2u*t->colors;
    }else{
        a=t->positions+6u*t->vertices*first;
        b=t->positions+6u*t->vertices*second;
        pa=t->palette+2u*t->colors*first;pb=t->palette+2u*t->colors*second;
        visible=t->visibility+t->visibility_bytes*(blend<128?first:second);
    }
    for(unsigned i=0;i<t->vertices;i++,a+=6,b+=6){
        const int x=s16(a),y=s16(a+2),z=s16(a+4);
        if(!blend||first==second)t->frame[i]=(point){x,y,z};
        else t->frame[i]=(point){mix(x,s16(b),blend),mix(y,s16(b+2),blend),mix(z,s16(b+4),blend)};
    }
    if(view){
        const int scale=(int)view->scale_percent;
        const int cx=(int)view->center_x*16,cy=(int)view->center_y*16;
        const int midx=t->info.width*8,midy=t->info.height*8;
        for(unsigned i=0;i<t->vertices;i++){
            point *p=&t->frame[i];
            p->x=(p->x-cx)*scale/100+midx;
            p->y=(p->y-cy)*scale/100+midy;
        }
    }
    for(unsigned i=0;i<t->colors;i++)
        t->shades[i]=mix_color(u16(pa+2u*i),u16(pb+2u*i),blend);
    memset(t->mask,0,t->bands*t->words*sizeof *t->mask);
    for(unsigned i=0;i<t->faces;i++){
        if(!(visible[i/8]&(1u<<(i%8))))continue;
        const uint8_t *f=t->triangles+8u*i;
        const point a=t->frame[u16(f)],b=t->frame[u16(f+2)],c=t->frame[u16(f+4)];
        if(!edge(a,b,c.x,c.y))continue;
        const span xs=bounds(a.x,b.x,c.x,t->info.width),ys=bounds(a.y,b.y,c.y,t->info.height);
        if(xs.first>=xs.end||ys.first>=ys.end)continue;
        for(unsigned band=ys.first/BAND_ROWS;band<=(ys.end-1)/BAND_ROWS;band++)
            t->mask[band*t->words+i/32]|=UINT32_C(1)<<(i%32);
    }
    return true;
}

static int edge_min(point a,point b){return !(b.y<a.y||(b.y==a.y&&b.x>a.x));}

static void raster_face(const ay_pose_track *t,unsigned face,unsigned y,unsigned end,
                        uint16_t *pixels,float *depth){
    const uint8_t *f=t->triangles+8u*face;
    const point a=t->frame[u16(f)];
    point b=t->frame[u16(f+2)],c=t->frame[u16(f+4)];
    int area=edge(a,b,c.x,c.y);
    if(area<0){const point swap=b;b=c;c=swap;area=-area;}
    const span xs=bounds(a.x,b.x,c.x,t->info.width),ys=bounds(a.y,b.y,c.y,t->info.height);
    const unsigned top=ys.first>y?ys.first:y,bottom=ys.end<end?ys.end:end;
    const int x=(int)xs.first*16,py=(int)top*16;
    int w0=edge(b,c,x,py),w1=edge(c,a,x,py),w2=edge(a,b,x,py);
    const int dx0=(b.y-c.y)*16,dx1=(c.y-a.y)*16,dx2=(a.y-b.y)*16;
    const int dy0=(c.x-b.x)*16,dy1=(a.x-c.x)*16,dy2=(b.x-a.x)*16;
    const int limit0=edge_min(b,c),limit1=edge_min(c,a),limit2=edge_min(a,b);
    const float inv=1.0f/(float)area,z1=(b.z-a.z)*inv,z2=(c.z-a.z)*inv;
    const uint16_t color=t->shades[u16(f+6)];
    for(unsigned row=top;row<bottom;row++){
        int e0=w0,e1=w1,e2=w2;
        unsigned at=(row-y)*t->info.width+xs.first;
        for(unsigned col=xs.first;col<xs.end;col++,at++){
            if(e0>=limit0&&e1>=limit1&&e2>=limit2){
                const float z=(float)a.z+e1*z1+e2*z2;
                if(z>depth[at]){depth[at]=z;pixels[at]=color;}
            }
            e0+=dx0;e1+=dx1;e2+=dx2;
        }
        w0+=dy0;w1+=dy1;w2+=dy2;
    }
}

bool ay_pose_track_render_view(ay_pose_track *t,unsigned pose,const ay_pose_track_view *view,
                              uint16_t clear,uint16_t *pixels,size_t capacity){
    if(!t||!pixels||pose>=t->info.poses||capacity<(size_t)t->info.width*t->info.height)return false;
    /* At 250% the largest supported vertex span in Q4 is 30,718.
     * Twice its square still fits in a signed 32-bit edge calculation. */
    if(view&&(view->scale_percent<100||view->scale_percent>250||
              view->center_x>=t->info.width||view->center_y>=t->info.height))return false;
    if(!index_frame(t,pose,view))return false;
    for(unsigned y=0;y<t->info.height;y+=BAND_ROWS){
        const unsigned end=(unsigned)lo((int)(y+BAND_ROWS),t->info.height);
        uint16_t *row=pixels+y*t->info.width;
        for(unsigned i=0;i<(end-y)*t->info.width;i++){row[i]=clear;t->depth[i]=-FLT_MAX;}
        const uint32_t *mask=t->mask+(y/BAND_ROWS)*t->words;
        for(unsigned i=0;i<t->words;i++)for(uint32_t bits=mask[i];bits;bits&=bits-1){
            const unsigned face=32*i+(unsigned)__builtin_ctz(bits);
            raster_face(t,face,y,end,row,t->depth);
        }
    }
    return true;
}

bool ay_pose_track_render(ay_pose_track *t,unsigned pose,uint16_t clear,uint16_t *pixels,size_t capacity){
    return ay_pose_track_render_view(t,pose,NULL,clear,pixels,capacity);
}
