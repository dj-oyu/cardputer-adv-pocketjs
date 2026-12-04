#include "ksn_mesh_depth.h"
#include <float.h>
#include <math.h>
#include <string.h>
#include <limits.h>
static bool mesh_overlap(const void *a,size_t an,const void *b,size_t bn){
    uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    return an&&bn&&(x<=y?y-x<an:x-y<bn);
}
bool ksn_mesh_sided_run(const ksn_proc_gouraud_patch *source,const uint16_t *colors,
        const uint8_t bits[8],unsigned *cursor,ksn_proc_gouraud_patch *out){
    if(!source||!colors||!bits||!cursor||!out||source->header.vertices<3||source->header.vertices>32||
       !source->header.triangles||source->header.triangles>64||source->header.holes>2)return false;
    const size_t colors_bytes=4u*source->header.vertices;
    if(mesh_overlap(out,sizeof *out,source,sizeof *source)||mesh_overlap(out,sizeof *out,colors,colors_bytes)||
       mesh_overlap(out,sizeof *out,bits,8)||mesh_overlap(out,sizeof *out,cursor,sizeof *cursor)||
       mesh_overlap(cursor,sizeof *cursor,source,sizeof *source)||mesh_overlap(cursor,sizeof *cursor,colors,colors_bytes)||
       mesh_overlap(cursor,sizeof *cursor,bits,8)||*cursor>=source->header.triangles)return false;
    const unsigned first=*cursor;const bool back=(bits[first/8]>>(first%8))&1u;unsigned end=first+1;
    while(end<source->header.triangles&&(((bits[end/8]>>(end%8))&1u)!=0)==back)++end;
    *out=*source;out->header.triangles=(uint8_t)(end-first);
    memset(out->indices,0,sizeof out->indices);
    memcpy(out->indices,source->indices+3*first,3*(end-first)*sizeof out->indices[0]);
    if(back)for(unsigned j=0;j<source->header.vertices;j++){
        out->vertices[j].color_a=colors[2*j];out->vertices[j].color_b=colors[2*j+1];
    }
    *cursor=end;return true;
}
bool ksn_mesh_append(ksn_mesh_snapshot *s,const ksn_proc_gouraud_patch *p,const float *depth,uint16_t node){
    int l,t,r,b;unsigned cost;
    if(!s||!s->enabled||!p||!depth||p->header.holes||
       !ksn_proc_gouraud_bounds(p,&l,&t,&r,&b,&cost)||
       s->work>s->work_limit||cost>s->work_limit-s->work)return false;
    co_vertex vertices[CO_MAX_VERTICES];
    for(unsigned j=0;j<p->header.vertices;j++){
        const ksn_proc_gouraud_vertex *v=p->vertices+j;
        vertices[j]=(co_vertex){v->x,v->y,v->mask,depth[j],v->color_a,v->color_b};
    }
    co_input in={vertices,p->indices,node,p->header.vertices,p->header.triangles};
    if(!co_append(&s->packets,&in))return false;
    s->work+=cost;return true;
}
bool ksn_mesh_append_sided(ksn_mesh_snapshot *s,const ksn_proc_gouraud_patch *p,const float *depth,
        const uint16_t *colors,const uint8_t bits[8],uint16_t node){
    int l,t,r,b;unsigned cost;
    if(!s||!s->enabled||!p||!depth||!colors||!bits||p->header.holes||
       !ksn_proc_gouraud_bounds(p,&l,&t,&r,&b,&cost)||s->work>s->work_limit||cost>s->work_limit-s->work)return false;
    co_vertex vertices[CO_MAX_VERTICES];
    for(unsigned j=0;j<p->header.vertices;j++){
        const ksn_proc_gouraud_vertex *v=p->vertices+j;
        vertices[j]=(co_vertex){v->x,v->y,v->mask,depth[j],v->color_a,v->color_b};
    }
    co_sided_input in={{vertices,p->indices,node,p->header.vertices,p->header.triangles},colors,bits};
    if(!co_append_sided(&s->packets,&in))return false;
    s->work+=cost;return true;
}
typedef struct {double a,b,c;int sign;bool closed;} gouraud_edge;
static gouraud_edge gouraud_make_edge(const co_vertex *a,const co_vertex *b){
    const double dx=(double)b->x-a->x,dy=(double)b->y-a->y;
    gouraud_edge edge={.sign=1,.closed=dy<0||(dy==0&&dx>0)};
    /* Both triangles evaluate a shared edge in the same canonical direction.
     * Reversing it only negates the result, including exact zero at ties. */
    if(a->x>b->x||(a->x==b->x&&a->y>b->y)){
        const co_vertex *swap=a;a=b;b=swap;edge.sign=-1;
    }
    edge.a=(double)a->y-b->y;edge.b=(double)b->x-a->x;
    edge.c=((double)b->y-a->y)*a->x-((double)b->x-a->x)*a->y;return edge;
}
static double gouraud_edge_value(const gouraud_edge *e,int x,int y){return e->sign*(e->a*x+e->b*y+e->c);}

typedef struct {float a,b,c,error;} opaque_edge;

static inline bool opaque_inside(float value,const opaque_edge *edge,const gouraud_edge *exact,int x,int y){
    if(value>edge->error)return true;
    if(value< -edge->error)return false;
    const double w=gouraud_edge_value(exact,x,y);
    return w>0||(w==0&&exact->closed);
}

/* The approximate crossing only proposes a bound. Check the skipped side
 * with the same monotone edge expression and guard used by opaque_inside. */
static inline void clip_edge_run(const opaque_edge *edge,float row,float reciprocal,int *lo,int *hi){
    if(*lo>*hi)return;
    const float crossing=(-edge->error-row)*reciprocal;
    if(edge->a>0&&crossing>(float)*lo+1){
        const int probe=crossing>(float)*hi+1?*hi:(int)crossing-1;
        if(edge->a*probe+row < -edge->error)*lo=probe+1;
    }else if(edge->a<0&&crossing<(float)*hi-1){
        const int probe=crossing<(float)*lo-1?*lo:(int)ceilf(crossing)+1;
        if(probe<=*hi&&edge->a*probe+row < -edge->error)*hi=probe-1;
    }else if(edge->a==0&&row < -edge->error){
        *lo=*hi+1;
    }
}

static inline unsigned opaque_channel(float value,unsigned maximum){
    if(value<=0)return 0;
    if(value>=(float)maximum)return maximum;
    return (unsigned)(value+.5f);
}

/* CAD faces use one shade per vertex. Keep the shared-edge rule from the
 * exact path and use hardware float for the work away from edge boundaries. */
static bool opaque_triangle(const co_vertex v[3],const gouraud_edge exact[3],double inverse,
                            int left,int top,int right,int bottom,unsigned y,uint16_t *pixels,float *z){
    opaque_edge e[3];
    float r[3],g[3],b[3];
    double depth_a=0,depth_b=0,depth_c=0;
    for(unsigned i=0;i<3;i++){
        e[i]=(opaque_edge){.a=(float)(exact[i].sign*exact[i].a),
            .b=(float)(exact[i].sign*exact[i].b),.c=(float)(exact[i].sign*exact[i].c)};
        /* Bound rounding of the float coefficients, multiplies and
         * additions for integer LCD coordinates. Near an edge use the
         * canonical double calculation, including its exact tie rule. */
        e[i].error=8*FLT_EPSILON*(fabsf(e[i].a)*KSN_PROC_W+
                                 fabsf(e[i].b)*KSN_PROC_H+fabsf(e[i].c));
        const uint16_t color=v[i].color_a;
        r[i]=(float)(color>>11);g[i]=(float)((color>>5)&63);b[i]=(float)(color&31);
        const double weighted_depth=exact[i].sign*(double)v[i].depth*inverse;
        depth_a+=exact[i].a*weighted_depth;
        depth_b+=exact[i].b*weighted_depth;
        depth_c+=exact[i].c*weighted_depth;
    }
    const float scale=(float)inverse;
    /* For narrow rows the bound calculation costs more than scanning. */
    const bool clip=right-left>=12;
    float reciprocal[3]={0};
    if(clip)for(unsigned i=0;i<3;i++)if(e[i].a!=0)reciprocal[i]=1/e[i].a;
    const bool flat=v[0].color_a==v[1].color_a&&v[0].color_a==v[2].color_a;
    const float depth_guard=1e-6f+8*FLT_EPSILON*
        fmaxf(fabsf(v[0].depth),fmaxf(fabsf(v[1].depth),fabsf(v[2].depth)));
    for(int yy=top;yy<=bottom;yy++){
        const float row0=e[0].b*yy+e[0].c,row1=e[1].b*yy+e[1].c,row2=e[2].b*yy+e[2].c;
        const double depth_row=depth_b*yy+depth_c;
        const unsigned base=(unsigned)(yy-(int)y)*KSN_PROC_W;
        int lo=left,hi=right;
        if(clip){
            clip_edge_run(e,row0,reciprocal[0],&lo,&hi);
            clip_edge_run(e+1,row1,reciprocal[1],&lo,&hi);
            clip_edge_run(e+2,row2,reciprocal[2],&lo,&hi);
        }
        for(int x=lo;x<=hi;x++){
            float w0=e[0].a*x+row0;
            if(!opaque_inside(w0,e,exact,x,yy))continue;
            float w1=e[1].a*x+row1;
            if(!opaque_inside(w1,e+1,exact+1,x,yy))continue;
            float w2=e[2].a*x+row2;
            if(!opaque_inside(w2,e+2,exact+2,x,yy))continue;
            float depth=(float)(depth_a*x+depth_row);
            const unsigned at=base+(unsigned)x;
            if(fabsf(depth-z[at])<=depth_guard){
                /* Plane association can round a depth tie to either side.
                 * Use the original barycentric order near a competing face. */
                const double d0=gouraud_edge_value(exact,x,yy)*inverse;
                const double d1=gouraud_edge_value(exact+1,x,yy)*inverse;
                const double d2=gouraud_edge_value(exact+2,x,yy)*inverse;
                depth=(float)(d0*v[0].depth+d1*v[1].depth+d2*v[2].depth);
            }
            if(!isfinite(depth))return false;
            if(depth<=z[at])continue;
            z[at]=depth;
            w0*=scale;w1*=scale;w2*=scale;
            /* 63 is the largest RGB565 channel. The sum error contributes
             * less than .252 of one step and the absolute sum bounds the
             * remaining multiply/add rounding well below half a step. */
            if(flat&&fabsf(w0+w1+w2-1)<.004f&&fabsf(w0)+fabsf(w1)+fabsf(w2)<2){
                pixels[at]=v[0].color_a;
                continue;
            }
            const unsigned red=opaque_channel(w0*r[0]+w1*r[1]+w2*r[2],31);
            const unsigned green=opaque_channel(w0*g[0]+w1*g[1]+w2*g[2],63);
            const unsigned blue=opaque_channel(w0*b[0]+w1*b[1]+w2*b[2],31);
            pixels[at]=(uint16_t)((red<<11)|(green<<5)|blue);
        }
    }
    return true;
}

static bool render_triangle(const co_vertex v[3],uint16_t *pixels,unsigned y,unsigned height,
                            float *z,bool fast){
    double area=((double)v[1].x-v[0].x)*((double)v[2].y-v[0].y)-((double)v[1].y-v[0].y)*((double)v[2].x-v[0].x);
    if(!(area>1e-5))return false;
    /* Match painter arithmetic exactly: division per weight can flip
     * the authored mask sign at a material boundary. */
    const double inverse=1/area;
    int left=(int)ceil(fmin(v[0].x,fmin(v[1].x,v[2].x))),right=(int)floor(fmax(v[0].x,fmax(v[1].x,v[2].x)));
    int top=(int)ceil(fmin(v[0].y,fmin(v[1].y,v[2].y))),bottom=(int)floor(fmax(v[0].y,fmax(v[1].y,v[2].y)));
    if(left<0)left=0;
    if(right>=KSN_PROC_W)right=KSN_PROC_W-1;
    if(top<(int)y)top=(int)y;
    if(bottom>=(int)(y+height))bottom=(int)(y+height)-1;
    const gouraud_edge edge[3]={gouraud_make_edge(v+1,v+2),gouraud_make_edge(v+2,v),gouraud_make_edge(v,v+1)};
    if(fast&&area>=.125&&v[0].color_a==v[0].color_b&&
       v[1].color_a==v[1].color_b&&v[2].color_a==v[2].color_b){
        return opaque_triangle(v,edge,inverse,left,top,right,bottom,y,pixels,z);
    }
    for(int yy=top;yy<=bottom;yy++)for(int x=left;x<=right;x++){
        double w[3];bool inside=true;
        for(unsigned k=0;k<3;k++){w[k]=gouraud_edge_value(edge+k,x,yy);if(w[k]<0||(w[k]==0&&!edge[k].closed))inside=false;}
        if(!inside)continue;
        for(unsigned k=0;k<3;k++)w[k]*=inverse;
        const float depth=(float)(w[0]*v[0].depth+w[1]*v[1].depth+w[2]*v[2].depth);
        if(!isfinite(depth))return false;
        const unsigned at=(unsigned)(yy-(int)y)*KSN_PROC_W+(unsigned)x;
        if(depth<=z[at])continue;
        z[at]=depth;
        const bool second=w[0]*v[0].mask+w[1]*v[1].mask+w[2]*v[2].mask>=0;
        const uint16_t a=second?v[0].color_b:v[0].color_a,b=second?v[1].color_b:v[1].color_a,c=second?v[2].color_b:v[2].color_a;
        const float cw[3]={(float)w[0],(float)w[1],(float)w[2]};
        const unsigned red=(unsigned)lroundf(fmaxf(0,fminf(31,cw[0]*(a>>11)+cw[1]*(b>>11)+cw[2]*(c>>11)))),
            green=(unsigned)lroundf(fmaxf(0,fminf(63,cw[0]*((a>>5)&63)+cw[1]*((b>>5)&63)+cw[2]*((c>>5)&63)))),
            blue=(unsigned)lroundf(fmaxf(0,fminf(31,cw[0]*(a&31)+cw[1]*(b&31)+cw[2]*(c&31))));
        pixels[at]=(uint16_t)((red<<11)|(green<<5)|blue);
    }
    return true;
}

static bool strip(const ksn_mesh_snapshot *s,uint16_t *pixels,unsigned y,unsigned height,float *z,bool fast){
    for(unsigned j=0;j<height*KSN_PROC_W;j++)z[j]=-INFINITY;
    size_t offset=0;
    while(offset<s->packets.size){
        co_view view;if(!co_read(s->packets.data+offset,s->packets.size-offset,&view))return false;
        for(unsigned face=0;face<view.triangle_count;face++){
            uint8_t indices[3];co_vertex v[3];
            if(!co_triangle_at(&view,face,indices))return false;
            bool back;if(!co_triangle_side(&view,face,&back))return false;
            for(unsigned j=0;j<3;j++)if(!co_vertex_at_side(&view,indices[j],back,v+j))return false;
            if(fast){
                const float first=(float)y,last=(float)(y+height-1);
                if((v[0].y<first&&v[1].y<first&&v[2].y<first)||
                   (v[0].y>last&&v[1].y>last&&v[2].y>last))continue;
            }
            if(!render_triangle(v,pixels,y,height,z,fast))return false;
        }
        offset+=view.size;
    }
    return true;
}
static bool render(const ksn_mesh_snapshot *s,uint16_t *pixels,unsigned y,unsigned height,float *scratch,unsigned rows,bool fast){
    if(!s||!s->enabled||!pixels||!scratch||(rows!=1&&rows!=8)||y>KSN_PROC_H||height>KSN_PROC_H-y)return false;
    for(unsigned at=0;at<height;at+=rows){unsigned n=height-at;if(n>rows)n=rows;
        if(!strip(s,pixels+at*KSN_PROC_W,y+at,n,scratch,fast))return false;}
    return true;
}
bool ksn_mesh_render(const ksn_mesh_snapshot *s,uint16_t *pixels,unsigned y,unsigned height,float *scratch,unsigned rows){
    return render(s,pixels,y,height,scratch,rows,false);
}
bool ksn_mesh_render_opaque_fast(const ksn_mesh_snapshot *s,uint16_t *pixels,unsigned y,unsigned height,float *scratch,unsigned rows){
    return render(s,pixels,y,height,scratch,rows,true);
}

/* Small, transient index for a buffered frame. Packet and face order are
 * retained so ties still select the first submitted face. */
enum {
    MESH_INDEX_VERTICES=320,
    MESH_INDEX_FACES=272,
    MESH_INDEX_ROWS=8,
    MESH_INDEX_BANDS=(KSN_PROC_H+MESH_INDEX_ROWS-1)/MESH_INDEX_ROWS,
    MESH_INDEX_WORDS=(MESH_INDEX_FACES+31)/32
};
typedef struct { co_vertex front; uint16_t back[2]; } mesh_index_vertex;
typedef struct { uint16_t vertices[3]; bool back; } mesh_index_face;
struct ksn_mesh_band_index {
    mesh_index_vertex vertices[MESH_INDEX_VERTICES];
    mesh_index_face faces[MESH_INDEX_FACES];
    uint32_t bands[MESH_INDEX_BANDS][MESH_INDEX_WORDS];
    unsigned words;
};

size_t ksn_mesh_band_index_bytes(void){
    return sizeof(ksn_mesh_band_index);
}

static bool mesh_index_has_capacity(const co_view *view,unsigned vertices,unsigned faces){
    return view->vertex_count<=MESH_INDEX_VERTICES-vertices&&
           view->triangle_count<=MESH_INDEX_FACES-faces;
}

bool ksn_mesh_band_index_fits(const ksn_mesh_snapshot *mesh){
    if(!mesh||!mesh->enabled||!mesh->packets.size)return false;
    unsigned vertices=0,faces=0;
    for(size_t offset=0;offset<mesh->packets.size;){
        co_view view;
        if(!co_read(mesh->packets.data+offset,mesh->packets.size-offset,&view)||
           !mesh_index_has_capacity(&view,vertices,faces))return false;
        vertices+=view.vertex_count;
        faces+=view.triangle_count;
        offset+=view.size;
    }
    return true;
}

bool ksn_mesh_band_index_build(ksn_mesh_band_index *index,const ksn_mesh_snapshot *mesh){
    if(!index||!mesh||!mesh->enabled)return false;
    memset(index->bands,0,sizeof index->bands);
    index->words=0;
    unsigned vertex_count=0,face_count=0;
    for(size_t offset=0;offset<mesh->packets.size;){
        co_view view;
        if(!co_read(mesh->packets.data+offset,mesh->packets.size-offset,&view)||
           !mesh_index_has_capacity(&view,vertex_count,face_count))return false;
        for(unsigned i=0;i<view.vertex_count;i++){
            mesh_index_vertex *v=&index->vertices[vertex_count+i];
            if(!co_vertex_at(&view,i,&v->front))return false;
            if(view.mode==2){
                co_vertex back;
                if(!co_vertex_at_side(&view,i,true,&back))return false;
                v->back[0]=back.color_a;v->back[1]=back.color_b;
            }
        }
        for(unsigned i=0;i<view.triangle_count;i++){
            uint8_t vertices[3];
            mesh_index_face *face=&index->faces[face_count];
            bool back;
            if(!co_triangle_at(&view,i,vertices)||!co_triangle_side(&view,i,&back))return false;
            const unsigned a=vertex_count+vertices[0],b=vertex_count+vertices[1],c=vertex_count+vertices[2];
            *face=(mesh_index_face){{a,b,c},back};
            const float ya=index->vertices[a].front.y,yb=index->vertices[b].front.y,yc=index->vertices[c].front.y;
            const int top=(int)fmaxf(0,ceilf(fminf(ya,fminf(yb,yc))));
            const int bottom=(int)fminf(KSN_PROC_H-1,floorf(fmaxf(ya,fmaxf(yb,yc))));
            if(top<=bottom){
                for(unsigned band=top/MESH_INDEX_ROWS;band<=(unsigned)bottom/MESH_INDEX_ROWS;band++)
                    index->bands[band][face_count/32]|=UINT32_C(1)<<(face_count%32);
            }
            face_count++;
        }
        vertex_count+=view.vertex_count;
        offset+=view.size;
    }
    index->words=(face_count+31)/32;
    return true;
}

bool ksn_mesh_band_index_render(const ksn_mesh_band_index *index,uint16_t *pixels,
                                unsigned y,unsigned height,float *scratch){
    if(!index||!pixels||!scratch||y>=KSN_PROC_H||!height||height>KSN_PROC_H-y||
       height>MESH_INDEX_ROWS-y%MESH_INDEX_ROWS)return false;
    for(unsigned j=0;j<height*KSN_PROC_W;j++)scratch[j]=-INFINITY;
    const uint32_t *band=index->bands[y/MESH_INDEX_ROWS];
    for(unsigned word=0;word<index->words;word++){
        for(uint32_t bits=band[word];bits;bits&=bits-1){
            const mesh_index_face *face=&index->faces[word*32+(unsigned)__builtin_ctz(bits)];
            co_vertex v[3];
            for(unsigned j=0;j<3;j++){
                const mesh_index_vertex *vertex=&index->vertices[face->vertices[j]];
                v[j]=vertex->front;
                if(face->back){v[j].color_a=vertex->back[0];v[j].color_b=vertex->back[1];}
            }
            if(!render_triangle(v,pixels,y,height,scratch,true))return false;
        }
    }
    return true;
}
