#include "ayatsuri_model_skin.h"
#include "ayatsuri_transform.h"
#include "ayatsuri_visibility.h"
#include "ayatsuri_shade.h"
#include "../ui/kasane/ksn_shiki_frame.h"
#include "ayatsuri_model_provider.h"
#include <limits.h>

typedef struct {
    double opacity;
    uint32_t offset, color;
    uint8_t enabled, world_enabled;
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    bool world_valid;
#endif
} model_node_state;

static uint16_t m16(const uint8_t *p){return (uint16_t)((uint16_t)p[0]|(uint16_t)p[1]<<8);}
static uint32_t m32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static int parent_id(const uint8_t *p){const uint16_t x=m16(p);return x<=INT16_MAX?(int)x:(int)x-65536;}
static float mf(const uint8_t *p){uint32_t bits=m32(p);float f;memcpy(&f,&bits,4);return f;}
static double md(const uint8_t *p){uint64_t bits=(uint64_t)m32(p)|(uint64_t)m32(p+4)<<32;double d;memcpy(&d,&bits,8);return d;}
static bool unit(double n){return isfinite(n)&&n>=0&&n<=1;}
static void add_count(uint32_t *counter,uint32_t n){*counter=UINT32_MAX-*counter<n?UINT32_MAX:*counter+n;}
static bool overlaps(const void *a,size_t an,const void *b,size_t bn){
    const uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    return an&&bn&&(x<=y?y-x<an:x-y<bn);
}
static const uint8_t *row(const ayatsuri_model *m,unsigned section,uint32_t index,unsigned stride){
    return m->data+m->section[section-1].offset+index*stride;
}
static unsigned slot_bytes(const uint8_t *node){return node[2]==0?84:node[2]==1?264:316+108u*m16(node+6);}
static const uint8_t *node_region(const ayatsuri_model *m,unsigned id){
    for(uint32_t k=0;k<m->section[7].count;++k){const uint8_t *r=row(m,8,k,32);if(m16(r)==id)return r;}
    return NULL;
}
static bool mesh_double(const ayatsuri_model *m,const uint8_t *node){
    return node[2]==3&&m->section[12].count&&row(m,13,m16(node+8),4)[0]==1;
}
static unsigned mesh_legacy_bytes(unsigned nv){return (84u+sizeof(ksn_proc_gouraud_patch)+12u*nv+7u)&~7u;}
static uint16_t *mesh_back_colors(ayatsuri_model_instance *i,unsigned id,unsigned nv);
static unsigned node_slot_bytes(const ayatsuri_model *m,unsigned id,const uint8_t *node){
    if(node[2]==3){const uint8_t *d=row(m,9,m16(node+4),32);
        const unsigned nv=m16(d+2);
        return mesh_legacy_bytes(nv)+(mesh_double(m,node)?((4u*nv+8u+7u)&~7u):0u);}
    return slot_bytes(node)+(node[2]==2&&node_region(m,id)?24u:0u);
}
static bool float_rows_valid(const uint8_t *data,uint32_t count,unsigned floats,unsigned positive_start){
    for(uint32_t i=0;i<count;++i)for(unsigned k=0;k<floats;++k){
        const float value=mf(data+(i*floats+k)*4);
        if(!isfinite(value)||(k>=positive_start&&!(value>0)))return false;
    }
    return true;
}
/* Every mesh row is validated, including unused cold rows. Offsets are row
 * indices, not pointers; the original byte span may be unaligned. */
static bool meshes_valid(const ayatsuri_model *m,bool provider_only){
    for(uint32_t k=0;k<m->section[9].count;k++){
        const uint8_t *v=row(m,10,k,28);double length=0;
        for(unsigned j=0;j<7;j++){
            const float x=mf(v+4*j);if(!isfinite(x)||fabsf(x)>4096)return false;
            if(j>=3&&j<6)length+=(double)x*x;
        }
        if(fabs(length-1)>1e-4)return false;
    }
    for(uint32_t k=0;k<m->section[10].count;k++)for(unsigned j=0;j<3;j++)
        if(m16(row(m,11,k,6)+2*j)>=32)return false;
    for(uint32_t k=0;k<m->section[11].count;k++)for(unsigned j=0;j<3;j++){
        const float x=mf(row(m,12,k,12)+4*j);if(!isfinite(x)||fabsf(x)>4096)return false;
    }
    for(uint32_t k=0;k<m->section[8].count;k++){
        const uint8_t *d=row(m,9,k,32);const unsigned first=m16(d),nv=m16(d+2),tri=m16(d+4),nt=m16(d+6),hole=m16(d+8);
        if(nv<3||nv>32||!nt||nt>64||d[10]>2||d[11]>1||
           first>m->section[9].count||nv>m->section[9].count-first||
           tri>m->section[10].count||nt>m->section[10].count-tri)return false;
        unsigned holes=0;
        for(unsigned j=0;j<2;j++){
            if(j<d[10]){if(d[12+j]<3||d[12+j]>8)return false;holes+=d[12+j];}
            else if(d[12+j])return false;
        }
        if(hole>m->section[11].count||holes>m->section[11].count-hole)return false;
        for(unsigned j=19;j<32;j++)if(d[j])return false;
        for(unsigned j=0;j<nt;j++){
            const uint8_t *t=row(m,11,tri+j,6);const unsigned a=m16(t),b=m16(t+2),c=m16(t+4);
            if(a>=nv||b>=nv||c>=nv||a==b||a==c||b==c)return false;
            const uint8_t *va=row(m,10,first+a,28),*vb=row(m,10,first+b,28),*vc=row(m,10,first+c,28);
            const double ux=(double)mf(vb)-mf(va),uy=(double)mf(vb+4)-mf(va+4),uz=(double)mf(vb+8)-mf(va+8),
                vx=(double)mf(vc)-mf(va),vy=(double)mf(vc+4)-mf(va+4),vz=(double)mf(vc+8)-mf(va+8),
                x=uy*vz-uz*vy,y=uz*vx-ux*vz,z=ux*vy-uy*vx;
            if(!provider_only&&x==0&&y==0&&z==0)return false;
        }
    }
    return true;
}
static ayatsuri_model_status model_open(const void *data,size_t bytes,ayatsuri_model *out,bool provider_only){
    const uint32_t endian=1;
    if(*(const uint8_t *)&endian!=1)return AYATSURI_MODEL_ENDIAN;
    if(!data||!out||bytes<32||bytes>AYATSURI_MODEL_MAX_BYTES||overlaps(out,sizeof *out,data,bytes))
        return AYATSURI_MODEL_INVALID;
    const uint8_t *p=data;const uint32_t sections=m32(p+12);
    if(memcmp(p,"AYNM",4)||m16(p+4)!=1||m16(p+6)!=32||m32(p+8)!=bytes||
       sections<7||sections>AYATSURI_MODEL_MAX_SECTIONS||m32(p+16)!=32||m32(p+20)!=20||m32(p+24)||m32(p+28)||
       sections>(bytes-32)/20)return AYATSURI_MODEL_INVALID;
    const uint32_t directory_end=32+20*sections;
    ayatsuri_model candidate={.data=p,.bytes=(uint32_t)bytes,.provider_only=provider_only};unsigned seen=0;
    static const uint32_t strides[13]={16,36,12,24,72,8,1,32,32,28,6,12,4};
    for(uint32_t i=0;i<sections;++i){
        const uint8_t *d=p+32+20*i;const uint16_t type=m16(d),flags=m16(d+2);
        const uint32_t offset=m32(d+4),length=m32(d+8),count=m32(d+12),stride=m32(d+16);
        if(flags>1||(offset&7)||offset<directory_end||offset>bytes||length>bytes-offset)
            return AYATSURI_MODEL_INVALID;
        for(uint32_t j=0;j<i;++j){
            const uint8_t *prior=p+32+20*j;
            if(overlaps(p+offset,length,p+m32(prior+4),m32(prior+8)))return AYATSURI_MODEL_INVALID;
        }
        if(type>=1&&type<=13){
            const unsigned bit=1u<<(type-1);
            if(flags!=1||(seen&bit)||stride!=strides[type-1]||(uint64_t)count*stride!=length)
                return AYATSURI_MODEL_INVALID;
            candidate.section[type-1]=(ayatsuri_model_section){offset,count};seen|=bit;
        }else if(flags&1)return AYATSURI_MODEL_INVALID;
        else if(stride&&(uint64_t)count*stride>length)return AYATSURI_MODEL_INVALID;
    }
    if((seen&127)!=127||((seen&0xf00)&&(seen&0xf00)!=0xf00))return AYATSURI_MODEL_INVALID;
    const uint32_t count=candidate.section[0].count;
    if(!count||count>AYATSURI_MODEL_MAX_NODES||candidate.section[1].count!=count||candidate.section[5].count!=count||
       candidate.section[2].count>count||candidate.section[3].count>8*count||candidate.section[4].count>count||
       candidate.section[6].count>127*count||
       ((seen&128)&&(!candidate.section[7].count||candidate.section[7].count>count))||
       ((seen&0xf00)&&(!candidate.section[8].count||candidate.section[8].count>count||
        candidate.section[9].count>32*count||candidate.section[10].count>64*count||candidate.section[11].count>16*count)))return AYATSURI_MODEL_INVALID;
    if(seen&(1u<<12)){
        if(!candidate.section[12].count||candidate.section[12].count!=candidate.section[4].count)return AYATSURI_MODEL_INVALID;
        for(uint32_t j=0;j<candidate.section[12].count;j++){
            const uint8_t *v=row(&candidate,13,j,4);
            if(v[0]>1||v[1]||v[2]||v[3])return AYATSURI_MODEL_INVALID;
        }
    }
    candidate.node_count=(uint16_t)count;
    if(!meshes_valid(&candidate,provider_only))return AYATSURI_MODEL_INVALID;
    for(uint32_t k=0;k<candidate.section[6].count;++k){const uint8_t c=*row(&candidate,7,k,1);
        if(c<32||c>126)return AYATSURI_MODEL_INVALID;}
    if(!float_rows_valid(row(&candidate,2,0,36),count,9,9)||
       !float_rows_valid(row(&candidate,3,0,12),candidate.section[2].count,3,0)||
       !float_rows_valid(row(&candidate,4,0,24),candidate.section[3].count,6,3))return AYATSURI_MODEL_INVALID;
    for(uint32_t i=0;i<candidate.section[4].count;++i){
        const uint8_t *material=row(&candidate,5,i,72);
        for(unsigned k=0;k<11;++k){
            const float value=mf(material+4*k);
            if(k==3){if(!isfinite(value)||value<1||value>128)return AYATSURI_MODEL_INVALID;}
            else if(!unit(value))return AYATSURI_MODEL_INVALID;
        }
        if(m32(material+44)>0xffffff||!unit(md(material+48))||!unit(md(material+56))||!unit(md(material+64)))
            return AYATSURI_MODEL_INVALID;
    }
    for(uint32_t i=0;i<count;++i){
        const uint8_t *n=row(&candidate,1,i,16),*pose=row(&candidate,2,i,36);
        const int parent=parent_id(n);const uint16_t shape=m16(n+4),lobes=m16(n+6),material=m16(n+8),binding=m16(n+10);
        const float blend=mf(n+12);
        if(parent< -1||parent>=(int)i||n[2]>3||n[3]>1||binding>=count||!isfinite(blend))return AYATSURI_MODEL_INVALID;
        for(unsigned k=6;k<9;++k)if(mf(pose+4*k)==0)return AYATSURI_MODEL_INVALID;
        if(!n[2]){if(shape!=UINT16_MAX||material!=UINT16_MAX||lobes||blend!=0)return AYATSURI_MODEL_INVALID;}
        else{
            if(material>=candidate.section[4].count)return AYATSURI_MODEL_INVALID;
            if(n[2]!=3&&candidate.section[12].count&&row(&candidate,13,material,4)[0])return AYATSURI_MODEL_INVALID;
            if(n[2]==1){if(shape>=candidate.section[2].count||lobes||blend!=0)return AYATSURI_MODEL_INVALID;}
            else if(n[2]==2){if(!lobes||lobes>8||shape>candidate.section[3].count||lobes>candidate.section[3].count-shape||blend<0||blend>128)
                return AYATSURI_MODEL_INVALID;}
            else{
                if(!(seen&0xf00)||shape>=candidate.section[8].count||lobes||blend!=0)return AYATSURI_MODEL_INVALID;
                const uint8_t *fixed=row(&candidate,5,material,72);
                if(md(fixed+48)!=1||md(fixed+56)!=1||md(fixed+64)!=0)return AYATSURI_MODEL_INVALID;
            }
            ++candidate.packet_count;
        }
        const uint8_t *b=row(&candidate,6,binding,8);const uint16_t length=m16(b+2);const uint32_t start=m32(b+4);
        if(m16(b)!=i||!length||length>127||start>candidate.section[6].count||length>candidate.section[6].count-start)
            return AYATSURI_MODEL_INVALID;
        const uint8_t *name=row(&candidate,7,start,1);
        for(unsigned k=0;k<length;++k)if(name[k]<32||name[k]>126)return AYATSURI_MODEL_INVALID;
        for(uint32_t j=0;j<i;++j){
            const uint8_t *prior_node=row(&candidate,1,j,16),*prior=row(&candidate,6,m16(prior_node+10),8);
            if(m16(prior+2)==length&&!memcmp(name,row(&candidate,7,m32(prior+4),1),length))return AYATSURI_MODEL_INVALID;
        }
        candidate.slot_bytes+=n[2]==3?node_slot_bytes(&candidate,i,n):slot_bytes(n);
    }
    /* Validate all cold region rows before publishing any model metadata.
     * A normal is already unit length on the wire; never silently normalize. */
    for(uint32_t k=0;k<candidate.section[7].count;++k){
        const uint8_t *region=row(&candidate,8,k,32);const uint16_t id=m16(region);
        const double x=mf(region+4),y=mf(region+8),z=mf(region+12);
        const float offset=mf(region+16),feather=mf(region+20);
        if(id>=count)return AYATSURI_MODEL_INVALID;
        const unsigned kind=row(&candidate,1,id,16)[2];
        const float limit=region[2]==5?4096:2;
        if(!((kind==1&&region[2]==4)||(kind==2&&region[2]==5))||region[3]||m32(region+28)||
           !isfinite(x)||!isfinite(y)||!isfinite(z)||fabs(x*x+y*y+z*z-1)>1e-4||
           !isfinite(offset)||offset< -limit||offset>limit||!isfinite(feather)||
           (feather!=0&&(feather<1e-4f||feather>limit))||m32(region+24)>0xffffff)return AYATSURI_MODEL_INVALID;
        for(uint32_t j=0;j<k;++j)if(m16(row(&candidate,8,j,32))==id)return AYATSURI_MODEL_INVALID;
        if(region[2]==5)candidate.slot_bytes+=24;
    }
    *out=candidate;return AYATSURI_MODEL_OK;
}
ayatsuri_model_status ayatsuri_model_open(const void *data,size_t bytes,ayatsuri_model *out){
    return model_open(data,bytes,out,false);
}
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
ayatsuri_model_status ayatsuri_model_open_provider(const void *data,size_t bytes,ayatsuri_model *out){
    return model_open(data,bytes,out,true);
}
#endif
ayatsuri_model_status ayatsuri_model_find_node(const ayatsuri_model *m,const char *name,size_t bytes,uint16_t *out){
    if(!m||!m->data||!name||!out||!bytes||bytes>127||overlaps(out,sizeof *out,m,sizeof *m)||
       overlaps(out,sizeof *out,m->data,m->bytes))return AYATSURI_MODEL_INVALID;
    for(unsigned i=0;i<m->node_count;++i){const uint8_t *b=row(m,6,i,8);
        if(m16(b+2)==bytes&&!memcmp(row(m,7,m32(b+4),1),name,bytes)){*out=m16(b);return AYATSURI_MODEL_OK;}}
    return AYATSURI_MODEL_DONE;
}
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
/* Used only by the separately compiled, explicitly opt-in streaming TU. */
#include "../ui/kasane/ksn_mesh_depth.h"
typedef struct {
    ayatsuri_model_geometry_provider provider;void *user;ksn_mesh_snapshot *pending;
    const ayatsuri_stream_routes *routes;ayatsuri_stream_attributed_sink sink;void *sink_context;
    size_t route_cursor;
    ayatsuri_stream_position_provider positions;bool unlit;
    const ayatsuri_visibility_faces *faces;
} model_stream_request;
static bool stream_dispatch(void*,unsigned,unsigned,ayatsuri_skin_result*);
static __attribute__((noinline)) bool model_stream_notify(model_stream_request*r,
    const ayatsuri_model*m,unsigned id,bool enabled,const ayatsuri_skin_result*geometry,
    const ksn_proc_gouraud_patch*p,const float*depth){
    const ayatsuri_stream_route*route=&r->routes->routes[r->route_cursor++];
    const uint8_t*d=row(m,9,route->mesh_id,32);unsigned nt=m16(d+6);
    uint16_t source[64];bool used[64]={0};
    /* Selection preserves each authored triple and stable ordering for equal
     * centroid keys. First-unused matching therefore preserves duplicate faces
     * and their source IDs, rather than collapsing identical index triples. */
    unsigned first=0;
    for(unsigned t=0;t<p->header.triangles;t++){
        unsigned original=nt;
        for(unsigned j=first;j<nt;j++)if(!used[j]){
            const uint8_t*cold=row(m,11,m16(d+4)+j,6);
            if(p->indices[3*t]==m16(cold)&&p->indices[3*t+1]==m16(cold+2)&&p->indices[3*t+2]==m16(cold+4)){original=j;break;}
        }
        if(original==nt)return false;
        used[original]=true;source[t]=(uint16_t)original;
        /* Authored order is a stable subsequence of the cold index triples. */
        if(d[11]==AYATSURI_VISIBILITY_AUTHORED&&!d[10])first=original+1;
    }
    ayatsuri_stream_attributed_mesh view={
        (uint16_t)id,route->mesh_id,route->material_id,route->lane,enabled,
        p->header.vertices,enabled?p->header.triangles:0,nt,geometry,p->vertices,depth,
        enabled?p->indices:NULL,enabled?source:NULL};
    return r->sink(r->sink_context,&view);
}
static size_t model_stream_shared_offset(const ayatsuri_model*m){
    return ((sizeof(model_node_state)*m->node_count+7u)&~(size_t)7u)+88u*m->node_count;
}
#endif
size_t ayatsuri_model_instance_bytes(const ayatsuri_model *m){
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    if(!m||!m->data||!m->provider_only)return 0;
    size_t maximum=0;
    for(unsigned j=0;j<m->node_count;j++){
        const uint8_t *node=row(m,1,j,16);
        if(node[2]!=0&&node[2]!=3)return 0;
        if(node[2]==3){
            const uint8_t*d=row(m,9,m16(node+4),32);
            if(mesh_double(m,node)||d[10]||m16(d+2)>32)return 0;
            size_t bytes=node_slot_bytes(m,j,node);if(bytes>maximum)maximum=bytes;
        }
    }
    size_t base=model_stream_shared_offset(m);
    return maximum>SIZE_MAX-base?0:base+maximum;
#else
    return m&&m->data?((sizeof(model_node_state)*m->node_count+7u)&~(size_t)7u)+m->slot_bytes:0;
#endif
}
static model_node_state *states(ayatsuri_model_instance *i){return i->arena;}
static float *work(ayatsuri_model_instance *i,unsigned node){return (float *)((uint8_t *)i->arena+states(i)[node].offset);}
static bool update_world_transform(ayatsuri_model_instance *instance,unsigned node,int parent){
    float *world=work(instance,node);
    ayatsuri_pose local;
    ayatsuri_transform parent_world,result;
    memcpy(&local,world+12,sizeof local);
    if(parent>=0)memcpy(&parent_world,work(instance,(unsigned)parent),sizeof parent_world);
    if(ayatsuri_transform_evaluate(&local,parent<0?NULL:&parent_world,&result)!=AYATSURI_OK)return false;
    memcpy(world,&result,sizeof result);
    return true;
}
static void update_world_visible(ayatsuri_model_instance *instance,unsigned node,int parent){
    model_node_state *state=states(instance);
    state[node].world_enabled=state[node].enabled&&(parent<0||state[parent].world_enabled);
}
static ayatsuri_model_status enter(ayatsuri_model_instance *i,const void *owner,uint32_t generation){
    if(!i||!i->alive||!owner||i->owner!=owner||i->generation!=generation)return AYATSURI_MODEL_STATE;
    if(i->busy)return AYATSURI_MODEL_BUSY;
    i->busy=true;return AYATSURI_MODEL_OK;
}
static ayatsuri_model_status leave(ayatsuri_model_instance *i,ayatsuri_model_status status){i->busy=false;return status;}
ayatsuri_model_status ayatsuri_model_instance_init(const ayatsuri_model *m,void *arena,size_t bytes,
        const void *owner,uint32_t generation,ayatsuri_model_instance *out){
    const size_t need=ayatsuri_model_instance_bytes(m);
    if(!need||!arena||!owner||!out||!generation||((uintptr_t)arena&7)||bytes<need||
       overlaps(arena,need,m->data,m->bytes)||overlaps(arena,need,m,sizeof *m)||
       overlaps(arena,need,out,sizeof *out)||overlaps(out,sizeof *out,m,sizeof *m)||
       overlaps(out,sizeof *out,m->data,m->bytes))return AYATSURI_MODEL_INVALID;
    memset(arena,0,need);
    ayatsuri_model_instance result={.model=m,.arena=arena,.owner=owner,.arena_bytes=need,.generation=generation,.alive=true};
    uint32_t offset=(uint32_t)((sizeof(model_node_state)*m->node_count+7u)&~(size_t)7u);
    for(unsigned j=0;j<m->node_count;++j){
        const uint8_t *node=row(m,1,j,16);model_node_state *s=states(&result)+j;
        s->offset=offset;s->enabled=node[3];memcpy(work(&result,j)+12,row(m,2,j,36),36);
        add_count(&result.stats.init_copy_bytes,36);
        if(node[2]&&node[2]!=3){
            const uint8_t *material=row(m,5,m16(node+8),72);
            s->color=m32(material+44);s->opacity=md(material+56);
            memcpy((uint8_t *)work(&result,j)+(node[2]==1?164:264),material,node[2]==1?32:44);
            add_count(&result.stats.init_copy_bytes,node[2]==1?32:44);
            if(node[2]==1){work(&result,j)[63]=work(&result,j)[64]=1;}
            else work(&result,j)[77]=mf(node+12);
        }
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
        offset+=88;
#else
        offset+=node_slot_bytes(m,j,node);
#endif
    }
    *out=result;return AYATSURI_MODEL_OK;
}
ayatsuri_model_status ayatsuri_model_instance_dispose(ayatsuri_model_instance *i,const void *owner,uint32_t generation){
    if(!i||!owner||i->owner!=owner||i->generation!=generation)return AYATSURI_MODEL_STATE;
    if(i->busy)return AYATSURI_MODEL_BUSY;
    i->alive=false;i->evaluated=false;i->arena=NULL;i->arena_bytes=0;return AYATSURI_MODEL_OK;
}
ayatsuri_model_status ayatsuri_model_instance_targets(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const ayatsuri_model_targets *t){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    const size_t count=i->model->node_count;
    if(!t||t->count!=count||!t->dirty||!t->pose||!t->color||!t->opacity||
       overlaps(t->dirty,count,i->arena,i->arena_bytes)||overlaps(t->pose,count*36,i->arena,i->arena_bytes)||
       overlaps(t->color,count*4,i->arena,i->arena_bytes)||overlaps(t->opacity,count*8,i->arena,i->arena_bytes))
        return leave(i,AYATSURI_MODEL_INVALID);
    for(unsigned j=0;j<count;++j){
        const unsigned flags=t->dirty[j];const uint8_t *node=row(i->model,1,j,16);
        if(flags>127||(flags&24)==24||((!node[2]||node[2]==3)&&(flags&96)))return leave(i,AYATSURI_MODEL_INVALID);
        for(unsigned k=0;k<9;++k)if(flags&(1u<<(k/3))){const float v=t->pose[j*9+k];
            if(!isfinite(v)||(k>=6&&v==0))return leave(i,AYATSURI_MODEL_INVALID);}
        if((flags&32)&&t->color[j]>0xffffff)return leave(i,AYATSURI_MODEL_INVALID);
        if((flags&64)&&!unit(md((const uint8_t *)t->opacity+8*j)))return leave(i,AYATSURI_MODEL_INVALID);
    }
    bool changed=false;
    for(unsigned j=0;j<count;++j){
        const unsigned flags=t->dirty[j];model_node_state *s=states(i)+j;float *pose=work(i,j)+12;
        bool node_changed=false;
        for(unsigned k=0;k<9;++k)if((flags&(1u<<(k/3)))&&pose[k]!=t->pose[j*9+k]){
            pose[k]=t->pose[j*9+k];node_changed=true;add_count(&i->stats.target_copy_bytes,4);}
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
        /* Nodes are parent-first. Invalidate descendants here, before evaluation
         * can fail in a provider or sink midway through the hierarchy. */
        const int parent=parent_id(row(i->model,1,j,16));
        if(node_changed||(parent>=0&&!states(i)[parent].world_valid))s->world_valid=false;
#endif
        if((flags&24)&&s->enabled!=!!(flags&8)){s->enabled=!!(flags&8);node_changed=true;add_count(&i->stats.target_copy_bytes,1);}
        if((flags&32)&&s->color!=t->color[j]){s->color=t->color[j];node_changed=true;add_count(&i->stats.target_copy_bytes,4);}
        if(flags&64){const double value=md((const uint8_t *)t->opacity+8*j);
            if(s->opacity!=value){s->opacity=value;node_changed=true;add_count(&i->stats.target_copy_bytes,8);}}
        if(node_changed){changed=true;add_count(&i->stats.target_changed,1);}
    }
    if(changed){add_count(&i->mutation_epoch,1);i->evaluated=false;i->evaluation_outputs=0;}
    return leave(i,AYATSURI_MODEL_OK);
}
ayatsuri_model_status ayatsuri_model_instance_node_kind(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,uint16_t node,uint8_t *out){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!out||node>=i->model->node_count||overlaps(out,1,i,sizeof *i)||
       overlaps(out,1,i->model,sizeof *i->model)||overlaps(out,1,i->arena,i->arena_bytes)||
       overlaps(out,1,i->model->data,i->model->bytes))return leave(i,AYATSURI_MODEL_INVALID);
    *out=row(i->model,1,node,16)[2];return leave(i,AYATSURI_MODEL_OK);
}
ayatsuri_model_status ayatsuri_model_instance_read_pose(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,uint16_t node,float out[9]){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!out||node>=i->model->node_count||overlaps(out,36,i,sizeof *i)||
       overlaps(out,36,i->model,sizeof *i->model)||overlaps(out,36,i->arena,i->arena_bytes)||
       overlaps(out,36,i->model->data,i->model->bytes))return leave(i,AYATSURI_MODEL_INVALID);
    memcpy(out,work(i,node)+12,36);return leave(i,AYATSURI_MODEL_OK);
}
ayatsuri_model_status ayatsuri_model_instance_stats(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,ayatsuri_model_stats *out){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!out||overlaps(out,sizeof *out,i,sizeof *i)||overlaps(out,sizeof *out,i->model,sizeof *i->model)||
       overlaps(out,sizeof *out,i->arena,i->arena_bytes)||
       overlaps(out,sizeof *out,i->model->data,i->model->bytes))return leave(i,AYATSURI_MODEL_INVALID);
    *out=i->stats;return leave(i,AYATSURI_MODEL_OK);
}

/* QuickJS Math.hypot folds the platform hypot left-to-right. The camera's
 * double basis is narrowed only at the same typed-array stores as the JS. */
static double hypot3(double x,double y,double z){return hypot(hypot(x,y),z);}
static bool narrow(double v,float *out){
    const double magnitude=fabs(v),midpoint=(double)FLT_MAX+0x1p103;
    if(!isfinite(v)||magnitude>=midpoint)return false;
    *out=magnitude>(double)FLT_MAX?(v<0?-FLT_MAX:FLT_MAX):(float)v;return true;
}
static uint16_t pack_rgb(uint32_t color){
    return (uint16_t)(floor((color>>16)*31.0/255+0.5)*2048+
        floor(((color>>8)&255)*63.0/255+0.5)*32+floor((color&255)*31.0/255+0.5));
}
static void surface_write(float *storage,unsigned offset,unsigned index,uint16_t value){
    memcpy((uint8_t *)storage+offset+2*index,&value,2);
}
static bool ellipse_packet(ayatsuri_model_instance *i,unsigned id,const float right[3],const float down[3]){
    const ayatsuri_model *model=i->model;const uint8_t *node=row(model,1,id,16),*r=row(model,3,m16(node+4),12);
    const uint8_t *material=row(model,5,m16(node+8),72);float *w=work(i,id);
    double m[12];for(unsigned k=0;k<12;++k)m[k]=w[k];
    const double radii[3]={mf(r),mf(r+4),mf(r+8)},
        a=m[0]*radii[0],b=m[1]*radii[1],c=m[2]*radii[2],d=m[4]*radii[0],e=m[5]*radii[1],f=m[6]*radii[2],
        g=m[8]*radii[0],h=m[9]*radii[1],j=m[10]*radii[2],det=a*(e*j-f*h)-b*(d*j-f*g)+c*(d*h-e*g);
    if(!isfinite(det)||fabs(det)<1e-12)return false;
    const double normal[9]={(e*j-f*h)/det,(f*g-d*j)/det,(d*h-e*g)/det,(c*h-b*j)/det,(a*j-c*g)/det,
        (b*g-a*h)/det,(b*f-c*e)/det,(c*d-a*f)/det,(a*e-b*d)/det};
    for(unsigned k=0;k<9;++k)if(!narrow(normal[k],w+32+k))return false;
    const double zoom=i->camera[6];
    for(unsigned k=0;k<3;++k){
        if(!narrow(zoom*(right[0]*m[k]+right[1]*m[4+k]+right[2]*m[8+k])*radii[k],w+24+k)||
           !narrow(zoom*(down[0]*m[k]+down[1]*m[4+k]+down[2]*m[8+k])*radii[k],w+28+k))return false;
    }
    const double x=m[3]-i->camera[3],y=m[7]-i->camera[4],z=m[11]-i->camera[5];
    if(!narrow(i->camera[7]+zoom*(right[0]*x+right[1]*y+right[2]*z),w+27)||
       !narrow(i->camera[8]+zoom*(down[0]*x+down[1]*y+down[2]*z),w+31))return false;
    const uint16_t color=pack_rgb(states(i)[id].color),opacity=(uint16_t)floor(states(i)[id].opacity*255+0.5),
        thickness=(uint16_t)floor(fmin(1,md(material+48)*hypot3(m[2],m[6],m[10]))*255+0.5);
    surface_write(w,232,0,color);surface_write(w,232,1,color);surface_write(w,232,2,opacity);
    surface_write(w,232,3,thickness);surface_write(w,232,4,0);
    /* No UV overrides. Match default JS arithmetic,
     * including the negative zero produced by -sin(0). */
    w[49]=1;w[50]=-0.0f;w[51]=0;w[52]=0;w[53]=1;w[54]=0;
    if(!narrow(md(material+64),w+55))return false;
    w[56]=0;w[57]=1;
    for(uint32_t k=0;k<model->section[7].count;++k){
        const uint8_t *region=row(model,8,k,32);
        if(m16(region)!=id)continue;
        surface_write(w,232,1,pack_rgb(m32(region+24)));surface_write(w,232,4,4);
        for(unsigned j=0;j<5;++j)w[49+j]=mf(region+4+4*j);
        w[54]=0;break;
    }
    return true;
}
static bool blend_plane(ayatsuri_model_instance *i,unsigned id,const uint8_t *region,
        const float right[3],const float down[3],const float forward[3]){
    float *w=work(i,id);double q[9],t[3];const float *basis[3]={right,down,forward};
    /* Invert the actual stored camera basis, not its assumed orthonormal
     * transpose. The final blended depth is in this common affine frame. */
    for(unsigned r=0;r<3;++r){
        const double zoom=r<2?i->camera[6]:1;
        for(unsigned c=0;c<3;++c)q[3*r+c]=zoom*((double)basis[r][0]*w[c]+(double)basis[r][1]*w[4+c]+(double)basis[r][2]*w[8+c]);
        t[r]=zoom*((double)basis[r][0]*((double)w[3]-i->camera[3])+
            (double)basis[r][1]*((double)w[7]-i->camera[4])+(double)basis[r][2]*((double)w[11]-i->camera[5]));
        if(r<2)t[r]+=i->camera[7+r];
    }
    const double a=q[0],b=q[1],c=q[2],d=q[3],e=q[4],f=q[5],g=q[6],h=q[7],j=q[8],
        det=a*(e*j-f*h)-b*(d*j-f*g)+c*(d*h-e*g);
    if(!isfinite(det)||det==0)return false;
    const double inv[9]={(e*j-f*h)/det,(c*h-b*j)/det,(b*f-c*e)/det,
        (f*g-d*j)/det,(a*j-c*g)/det,(c*d-a*f)/det,
        (d*h-e*g)/det,(b*g-a*h)/det,(a*e-b*d)/det};
    double plane[4];
    for(unsigned k=0;k<3;++k)plane[k]=mf(region+4)*inv[k]+mf(region+8)*inv[3+k]+mf(region+12)*inv[6+k];
    plane[3]=-plane[0]*t[0]-plane[1]*t[1]-plane[2]*t[2]-mf(region+16);
    const unsigned at=slot_bytes(row(i->model,1,id,16));float *out=w+at/4;
    for(unsigned k=0;k<4;++k)if(!narrow(plane[k],out+k)||fabs(out[k])>1e6)return false;
    if(out[0]==0&&out[1]==0&&out[2]==0)return false;
    out[4]=mf(region+20);surface_write(w,at+20,0,pack_rgb(m32(region+24)));surface_write(w,at+20,1,0);
    return true;
}
static bool blend_packet(ayatsuri_model_instance *i,unsigned id,const float right[3],const float down[3],const float forward[3]){
    const ayatsuri_model *model=i->model;const uint8_t *node=row(model,1,id,16),*material=row(model,5,m16(node+8),72);
    const unsigned count=m16(node+6);float *w=work(i,id),*packet=w+79+6*count;
    double m[12];for(unsigned k=0;k<12;++k)m[k]=w[k];
    const double zoom=i->camera[6];
    for(unsigned l=0;l<count;++l){
        const uint8_t *local=row(model,4,m16(node+4)+l,24);
        const double x=mf(local),y=mf(local+4),z=mf(local+8),rx=mf(local+12),ry=mf(local+16),rz=mf(local+20),
            a=m[0]*rx,b=m[1]*ry,c=m[2]*rz,d=m[4]*rx,e=m[5]*ry,f=m[6]*rz,g=m[8]*rx,h=m[9]*ry,j=m[10]*rz,
            wx=m[0]*x+m[1]*y+m[2]*z+m[3]-i->camera[3],wy=m[4]*x+m[5]*y+m[6]*z+m[7]-i->camera[4],
            wz=m[8]*x+m[9]*y+m[10]*z+m[11]-i->camera[5],det=a*(e*j-f*h)-b*(d*j-f*g)+c*(d*h-e*g);
        if(!isfinite(det)||fabs(det)<1e-12)return false;
        const double values[21]={
            zoom*(right[0]*a+right[1]*d+right[2]*g),zoom*(right[0]*b+right[1]*e+right[2]*h),
            zoom*(right[0]*c+right[1]*f+right[2]*j),i->camera[7]+zoom*(right[0]*wx+right[1]*wy+right[2]*wz),
            zoom*(down[0]*a+down[1]*d+down[2]*g),zoom*(down[0]*b+down[1]*e+down[2]*h),
            zoom*(down[0]*c+down[1]*f+down[2]*j),i->camera[8]+zoom*(down[0]*wx+down[1]*wy+down[2]*wz),
            (e*j-f*h)/det,(f*g-d*j)/det,(d*h-e*g)/det,(c*h-b*j)/det,(a*j-c*g)/det,(b*g-a*h)/det,
            (b*f-c*e)/det,(c*d-a*f)/det,(a*e-b*d)/det,
            forward[0]*a+forward[1]*d+forward[2]*g,forward[0]*b+forward[1]*e+forward[2]*h,
            forward[0]*c+forward[1]*f+forward[2]*j,forward[0]*wx+forward[1]*wy+forward[2]*wz};
        for(unsigned k=0;k<21;++k){
            if(!narrow(values[k],packet+21*l+k)||fabs(packet[21*l+k])>(k>=8&&k<17?1e6:4096))return false;
        }
    }
    surface_write(w,252,0,pack_rgb(states(i)[id].color));
    surface_write(w,252,1,(uint16_t)floor(states(i)[id].opacity*255+0.5));
    surface_write(w,252,2,(uint16_t)floor(fmin(1,md(material+48)*hypot3(m[2],m[6],m[10]))*255+0.5));
    if(!narrow(md(material+64),w+78))return false;
    const uint8_t *region=node_region(model,id);
    return !region||blend_plane(i,id,region,right,down,forward);
}
/* Same bounded convex predicate as the packet consumer, kept independent of
 * renderer linkage. A folded/nonconvex projected hole invalidates evaluation. */
static bool mesh_hole_valid(const ksn_proc_ellipsoid_clip *p){
    int orientation=0;
    for(unsigned i=0;i<p->count;i++){
        const unsigned next=(i+1)%p->count;const double ax=p->xy[2*i],ay=p->xy[2*i+1],
            dx=(double)p->xy[2*next]-ax,dy=(double)p->xy[2*next+1]-ay;
        if(dx==0&&dy==0)return false;
        for(unsigned j=0;j<p->count;j++)if(j!=i&&j!=next){
            const double cross=dx*((double)p->xy[2*j+1]-ay)-dy*((double)p->xy[2*j]-ax);
            const int sign=(cross>0)-(cross<0);
            if(!sign||(orientation&&sign!=orientation))return false;
            orientation=sign;
        }
    }
    return true;
}
static bool mesh_project_xyz(const float projection[12],float a,float b,float c,float *x,float *y,float *depth){
    /* Deliberate binary32 operations, matching hone.project's orthographic path. */
    *x=projection[0]*a+projection[1]*b+projection[2]*c+projection[3];
    *y=projection[4]*a+projection[5]*b+projection[6]*c+projection[7];
    *depth=projection[8]*a+projection[9]*b+projection[10]*c+projection[11];
    return isfinite(*x)&&isfinite(*y)&&fabsf(*x)<=4096&&fabsf(*y)<=4096&&isfinite(*depth);
}
static bool mesh_project(const float projection[12],const uint8_t *xyz,float *x,float *y,float *depth){
    return mesh_project_xyz(projection,mf(xyz),mf(xyz+4),mf(xyz+8),x,y,depth);
}
static uint16_t *mesh_back_colors(ayatsuri_model_instance *i,unsigned id,unsigned nv){
    return (uint16_t *)((uint8_t *)work(i,id)+mesh_legacy_bytes(nv));
}
/* Side classification is separate from raster winding. Static import already
 * bakes determinant correction; runtime world determinant is applied once. */
static void mesh_select_sided(const float *xy,const float *depth,const uint16_t *in,
        unsigned nt,unsigned order,bool reflected,ksn_proc_gouraud_patch *out,uint8_t bits[8]){
    uint8_t ids[64],flags[64];double keys[64];unsigned count=0;
    memset(bits,0,8);
    for(unsigned t=0;t<nt;t++){
        const uint16_t *v=in+3*t;const double ax=xy[2*v[0]],ay=xy[2*v[0]+1],
            bx=xy[2*v[1]],by=xy[2*v[1]+1],cx=xy[2*v[2]],cy=xy[2*v[2]+1],
            area=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
        if(fabs(area)<=1e-5)continue;
        flags[t]=(uint8_t)((area<0?1:0)|((area<0)!=reflected?2:0));
        const double key=(double)depth[v[0]]+depth[v[1]]+depth[v[2]];unsigned at=count++;
        if(order==AYATSURI_VISIBILITY_CENTROID_DEPTH)
            while(at&&keys[at-1]>key){keys[at]=keys[at-1];ids[at]=ids[at-1];--at;}
        keys[at]=key;ids[at]=(uint8_t)t;
    }
    for(unsigned t=0;t<count;t++){
        unsigned id=ids[t];const uint16_t *v=in+3*id;uint16_t *dst=out->indices+3*t;
        dst[0]=v[0];dst[1]=v[(flags[id]&1)?2:1];dst[2]=v[(flags[id]&1)?1:2];
        if(flags[id]&2)bits[t/8]|=(uint8_t)(1u<<(t%8));
    }
    out->header.triangles=(uint8_t)count;
}
typedef struct {
    float world[12], projection[12];
    bool valid, reflected;
} mesh_projection_cache;
static bool mesh_prepare_projection(const ayatsuri_model_instance *i,const float m[12],
        const float right[3],const float down[3],const float forward[3],
        float projection[12],double *normal,bool *reflected){
    const double a=m[0],b=m[1],c=m[2],e=m[4],f=m[5],g=m[6],h=m[8],j=m[9],k=m[10],
        det=a*(f*k-g*j)-b*(e*k-g*h)+c*(e*j-f*h);
    if(!isfinite(det)||det==0)return false;
    /* Inverse-transpose preserves authored outward normals under any nonsingular
     * TRS. Reflection never rewrites winding; selection can cull the whole sheet. */
    *reflected=det<0;
    if(normal){
        const double inverse_transpose[9]={(f*k-g*j)/det,(g*h-e*k)/det,(e*j-f*h)/det,
            (c*j-b*k)/det,(a*k-c*h)/det,(b*h-a*j)/det,
            (b*g-c*f)/det,(c*e-a*g)/det,(a*f-b*e)/det};
        memcpy(normal,inverse_transpose,sizeof inverse_transpose);
    }
    const float *basis[3]={right,down,forward};
    for(unsigned r=0;r<3;r++){
        const float zoom=r<2?i->camera[6]:1;
        for(unsigned col=0;col<3;col++)projection[4*r+col]=zoom*(basis[r][0]*m[col]+basis[r][1]*m[4+col]+basis[r][2]*m[8+col]);
        projection[4*r+3]=zoom*(basis[r][0]*(m[3]-i->camera[3])+basis[r][1]*(m[7]-i->camera[4])+basis[r][2]*(m[11]-i->camera[5]));
        if(r<2)projection[4*r+3]+=i->camera[7+r];
    }
    for(unsigned r=0;r<12;r++)if(!isfinite(projection[r]))return false;
    return true;
}
enum { MODEL_PALETTE_NODES=32, MODEL_PALETTE_MAX_BYTES=4096 };
typedef struct {
    float linear[3][3];
    uint16_t colors[KSN_PROC_GOURAUD_VERTICES];
} model_palette_entry;
struct ayatsuri_model_palette {
    float light[6];
    uint32_t valid;
    model_palette_entry nodes[];
};
_Static_assert(sizeof(ayatsuri_model_palette)+MODEL_PALETTE_NODES*sizeof(model_palette_entry)<=
               MODEL_PALETTE_MAX_BYTES,"mesh palette must fit in 4 KiB");

/* Specular depends on the view. A single RGB565 value can represent both
 * channels only for matching albedos on a single-sided cold mesh. */
static bool mesh_palette_eligible(bool sided,const uint8_t *descriptor,const uint8_t *material){
    return !sided&&mf(material+8)==0&&m16(descriptor+14)==m16(descriptor+16);
}

size_t ayatsuri_model_palette_bytes(const ayatsuri_model *model){
    if(!model||!model->section[8].count)return 0;
    unsigned nodes=model->node_count<MODEL_PALETTE_NODES?model->node_count:MODEL_PALETTE_NODES;
    for(;nodes;--nodes){
        const uint8_t *node=row(model,1,nodes-1,16);
        if(node[2]==3&&mesh_palette_eligible(mesh_double(model,node),
                row(model,9,m16(node+4),32),row(model,5,m16(node+8),72)))
            return sizeof(ayatsuri_model_palette)+nodes*sizeof(model_palette_entry);
    }
    return 0;
}

/* The optional projection cache belongs to one unlit evaluation. The camera
 * basis is fixed throughout that evaluation and the key includes signed zero. */
static __attribute__((noinline)) bool mesh_packet(ayatsuri_model_instance *i,unsigned id,const float right[3],const float down[3],const float forward[3],const ayatsuri_skin_result *geometry,mesh_projection_cache *cache,ayatsuri_visibility_faces faces,
        ayatsuri_model_palette *palette_cache){
    const ayatsuri_model *model=i->model;const uint8_t *node=row(model,1,id,16),*d=row(model,9,m16(node+4),32),
        *material=row(model,5,m16(node+8),72);
    const unsigned nv=m16(d+2),nt=m16(d+6);const bool sided=mesh_double(model,node),unlit=cache!=NULL;float *m=work(i,id);
    model_palette_entry *palette=NULL;
    uint32_t palette_bit=0;
    if(palette_cache&&id<MODEL_PALETTE_NODES&&!geometry&&!unlit&&
       mesh_palette_eligible(sided,d,material)){
        palette=palette_cache->nodes+id;
        palette_bit=UINT32_C(1)<<id;
    }
    /* Translation changes projected positions, but normals and diffuse
     * shading depend only on the linear part of the world transform. */
    const bool cached=palette&&(palette_cache->valid&palette_bit)&&
        !memcmp(palette->linear[0],m,3*sizeof(float))&&
        !memcmp(palette->linear[1],m+4,3*sizeof(float))&&
        !memcmp(palette->linear[2],m+8,3*sizeof(float));
    if(palette&&!cached)palette_cache->valid&=~palette_bit;
    ksn_proc_gouraud_patch *p=(ksn_proc_gouraud_patch *)((uint8_t *)m+84);
    float *xy=(float *)((uint8_t *)p+sizeof *p),*depth=xy+2*nv;
    double normal[9];
    float local_projection[12],coeff[8],*projection=cache?cache->projection:local_projection;
    bool reflected;
    if(cache&&cache->valid&&!memcmp(cache->world,m,sizeof cache->world)){
        reflected=cache->reflected;
    }else{
        if(!mesh_prepare_projection(i,m,right,down,forward,projection,unlit||cached?NULL:normal,&reflected))return false;
        if(cache){memcpy(cache->world,m,sizeof cache->world);cache->reflected=reflected;cache->valid=true;}
    }
    ayatsuri_shade_basis shade={0};
    if(!unlit&&!cached){
        for(unsigned r=0;r<8;r++)coeff[r]=mf(material+4*r);
        if(!ayatsuri_shade_prepare(i->lighting,&shade))return false;
    }
    /* The unlit material callback borrows only declared vertices/depth and
     * selected indices. Each is fully written below. No full patch escapes. */
    if(unlit)memset(&p->header,0,sizeof p->header);
    else memset(p,0,sizeof *p);
    p->header.vertices=(uint8_t)nv;p->header.holes=d[10];
    for(unsigned v=0;v<nv;v++){
        const uint8_t *cold=row(model,10,m16(d)+v,28);ksn_proc_gouraud_vertex *out=p->vertices+v;
        if(geometry){
            const float *xyz=geometry[v].position;
            if(!mesh_project_xyz(projection,xyz[0],xyz[1],xyz[2],xy+2*v,xy+2*v+1,depth+v))return false;
        }else if(!mesh_project(projection,cold,xy+2*v,xy+2*v+1,depth+v))return false;
        out->x=xy[2*v];out->y=xy[2*v+1];out->mask=mf(cold+24);
        if(unlit){
            out->color_a=out->color_b=0;
            if(sided){uint16_t *back=mesh_back_colors(i,id,nv)+2*v;back[0]=back[1]=0;}
            continue;
        }
        if(cached){
            out->color_a=out->color_b=palette->colors[v];
            continue;
        }
        const float nx=geometry?geometry[v].normal[0]:mf(cold+12),
            ny=geometry?geometry[v].normal[1]:mf(cold+16),nz=geometry?geometry[v].normal[2]:mf(cold+20);
        const double x=normal[0]*nx+normal[1]*ny+normal[2]*nz,
            y=normal[3]*nx+normal[4]*ny+normal[5]*nz,
            z=normal[6]*nx+normal[7]*ny+normal[8]*nz,length=hypot3(x,y,z);
        if(!(length>0)||!isfinite(length))return false;
        int16_t snorm[3];const double components[3]={x,y,z};
        for(unsigned r=0;r<3;r++)snorm[r]=(int16_t)fmax(-32767,fmin(32767,floor(components[r]*32767/length+0.5)));
        if(!snorm[0]&&!snorm[1]&&!snorm[2])return false;
        out->color_a=ayatsuri_shade_sample(snorm,m16(d+14),d[18],i->lighting,coeff,&shade);
        if(palette)palette->colors[v]=out->color_b=out->color_a;
        else out->color_b=ayatsuri_shade_sample(snorm,m16(d+16),d[18],i->lighting,coeff,&shade);
        if(sided){
            // Reverse before SNORM rounding, not after asymmetric tie rounding.
            for(unsigned r=0;r<3;r++)snorm[r]=(int16_t)fmax(-32767,fmin(32767,floor(-components[r]*32767/length+0.5)));
            uint16_t *back=mesh_back_colors(i,id,nv)+2*v;
            back[0]=ayatsuri_shade_sample(snorm,m16(d+14),d[18],i->lighting,coeff,&shade);
            back[1]=ayatsuri_shade_sample(snorm,m16(d+16),d[18],i->lighting,coeff,&shade);
        }
    }
    if(palette&&!cached){
        for(unsigned row=0;row<3;++row)memcpy(palette->linear[row],m+4*row,3*sizeof(float));
        palette_cache->valid|=palette_bit;
    }
    /* A hidden unlit mesh still supplies validated local/projected vertices
     * to its sink. The view always has zero visible triangles and no indices. */
    if(unlit&&!states(i)[id].world_enabled&&!sided&&!d[10])return true;
    /* Decode cold U16 indices instead of assuming the caller's span alignment. */
    uint16_t indices[3*KSN_PROC_GOURAUD_TRIANGLES];uint32_t counts[3];
    for(unsigned t=0;t<nt;t++)for(unsigned v=0;v<3;v++)indices[3*t+v]=m16(row(model,11,m16(d+4)+t,6)+2*v);
    if(sided){
        uint8_t *bits=(uint8_t *)(mesh_back_colors(i,id,nv)+2*nv);
        mesh_select_sided(xy,depth,indices,nt,d[11],reflected,p,bits);counts[0]=p->header.triangles;
    }else{
        if(ayatsuri_visibility_select_faces(xy,depth,nv,indices,nt,(ayatsuri_visibility_order)d[11],
                                           faces,p->indices,3*nt,counts)!=AYATSURI_VISIBILITY_OK)return false;
        p->header.triangles=(uint8_t)counts[0];
    }
    unsigned hole_at=m16(d+8);
    for(unsigned hole=0;hole<d[10];hole++){
        ksn_proc_ellipsoid_clip *clip=p->clips+hole;clip->count=d[12+hole];
        for(unsigned v=0;v<clip->count;v++){
            float unused;
            if(!mesh_project(projection,row(model,12,hole_at++,12),clip->xy+2*v,clip->xy+2*v+1,&unused))return false;
        }
        if(counts[0]&&!mesh_hole_valid(clip))return false;
    }
    return true;
}
/* Caller has entered the instance and prevalidated every override. */
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
static ayatsuri_model_status evaluate_meshes_core(ayatsuri_model_instance *i,
        const float camera[9],const float light[6],const ayatsuri_model_mesh_geometry *meshes,size_t count,
        ayatsuri_model_palette *palette,ayatsuri_model_geometry_provider provider,void *context,ayatsuri_skin_result *slot){
#else
static ayatsuri_model_status evaluate_meshes(ayatsuri_model_instance *i,
        const float camera[9],const float light[6],const ayatsuri_model_mesh_geometry *meshes,size_t count,ayatsuri_model_palette *palette){
#endif
    add_count(&i->stats.eval_calls,1);
#ifndef AYATSURI_MODEL_STREAM_INTERNAL
    const bool world_ready=(i->evaluation_outputs&AYATSURI_OUTPUT_DRAWABLES)!=0;
#endif
    i->evaluation_outputs=0;
    bool same=i->evaluated&&!count&&!i->mesh_overridden;
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
    same=same&&!provider;
#endif
    if(!camera||!light){i->evaluated=false;return leave(i,AYATSURI_MODEL_INVALID);}
    for(unsigned k=0;k<9;++k){if(!isfinite(camera[k])){i->evaluated=false;return leave(i,AYATSURI_MODEL_INVALID);}if(camera[k]!=i->camera[k])same=false;}
    for(unsigned k=0;k<6;++k){if(!isfinite(light[k])||(k>=3&&!unit(light[k]))){i->evaluated=false;return leave(i,AYATSURI_MODEL_INVALID);}if(light[k]!=i->light[k])same=false;}
    if(!(camera[6]>0)){i->evaluated=false;return leave(i,AYATSURI_MODEL_INVALID);}
    if(same)return leave(i,AYATSURI_MODEL_OK);
    if(palette&&memcmp(palette->light,light,sizeof palette->light)){
        memcpy(palette->light,light,sizeof palette->light);
        palette->valid=0;
    }
    i->evaluated=false;memcpy(i->camera,camera,36);memcpy(i->light,light,24);
    double fx=(double)camera[0]-camera[3],fy=(double)camera[1]-camera[4],fz=(double)camera[2]-camera[5];
    const double distance=hypot3(fx,fy,fz);
    if(!(distance>0)||!isfinite(distance))return leave(i,AYATSURI_MODEL_INVALID);
    fx/=distance;fy/=distance;fz/=distance;
    double rx=fz,rz=-fx,length=hypot(rx,rz);
    if(length<1e-6){rx=1;rz=0;length=1;}rx/=length;rz/=length;
    const float forward[3]={(float)fx,(float)fy,(float)fz};
    float right[3]={(float)rx,0,(float)rz},
        down[3]={(float)(fy*rz),(float)(fz*rx-fx*rz),(float)(-fy*rx)};
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    model_stream_request *request=context;
    if(request&&request->faces){
        /* Blender world Z points up. Right × forward points down in the
         * image, and depth still increases toward the viewer. */
        const double horizontal=hypot(fx,fy);
        const double x=horizontal<1e-6?1:-fy/horizontal;
        const double y=horizontal<1e-6?0:fx/horizontal;
        right[0]=(float)x;right[1]=(float)y;right[2]=0;
        down[0]=(float)(y*fz);down[1]=(float)(-x*fz);down[2]=(float)(x*fy-y*fx);
    }
#endif
    for(unsigned k=0;k<3;++k){i->lighting[k]=light[k];i->lighting[3+k]=forward[k];i->lighting[6+k]=light[3+k];}
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    int previous_parent=-2;
    mesh_projection_cache projection_cache={0};
#endif
    for(unsigned j=0;j<i->model->node_count;++j){
        const uint8_t *node=row(i->model,1,j,16);const int parent=parent_id(node);
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
        float *world=work(i,j);
        if(!states(i)[j].world_valid){
            /* Split draws often have identical local poses and parent. Compare
             * the stored binary32 bytes, including the sign of zero. */
            if(previous_parent==parent&&!memcmp(world+12,work(i,j-1)+12,sizeof(ayatsuri_pose))){
                memcpy(world,work(i,j-1),sizeof(ayatsuri_transform));
            }else if(!update_world_transform(i,j,parent))return leave(i,AYATSURI_MODEL_RANGE);
            states(i)[j].world_valid=true;
        }
        previous_parent=parent;
#else
        if(!world_ready&&!update_world_transform(i,j,parent))return leave(i,AYATSURI_MODEL_RANGE);
#endif
        add_count(&i->stats.geometry_updates,1);
        update_world_visible(i,j,parent);
        const ayatsuri_skin_result *geometry=NULL;
        for(size_t k=0;k<count;++k)if(meshes[k].node_id==j){geometry=meshes[k].vertices;break;}
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
        if(provider&&node[2]==3){
            const uint8_t *d=row(i->model,9,m16(node+4),32);unsigned nv=m16(d+2);
            if(!provider(context,j,nv,slot))return leave(i,AYATSURI_MODEL_INVALID);
            bool validate_normals=true;
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
            validate_normals=!((model_stream_request*)context)->unlit;
            /* This adapter validates every position before copying any of them
             * to slot. There is no callback between that copy and mesh_packet. */
            if(validate_normals||provider!=stream_dispatch)
#endif
            for(unsigned v=0;v<nv;v++){
                double length=0;
                for(unsigned r=0;r<3;r++){
                    if(!isfinite(slot[v].position[r])||fabsf(slot[v].position[r])>4096||(validate_normals&&!isfinite(slot[v].normal[r])))
                        return leave(i,AYATSURI_MODEL_INVALID);
                    if(validate_normals)length+=(double)slot[v].normal[r]*slot[v].normal[r];
                }
                if(validate_normals&&fabs(length-1)>1e-4)return leave(i,AYATSURI_MODEL_INVALID);
            }
            geometry=slot;
        }
#endif
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
        (void)ellipse_packet;(void)blend_packet; /* Unsupported types rejected at init. */
        if(node[2]==3){
            const uint32_t saved_offset=states(i)[j].offset;
            const size_t shared=model_stream_shared_offset(i->model);
            memcpy((uint8_t*)i->arena+shared,work(i,j),84);
            states(i)[j].offset=(uint32_t)shared;
            const ayatsuri_visibility_faces faces=request->faces?
                request->faces[request->route_cursor]:AYATSURI_VISIBILITY_POSITIVE;
            bool ok=mesh_packet(i,j,right,down,forward,geometry,request->unlit?&projection_cache:NULL,faces,palette);
            if(ok){
                const ksn_proc_gouraud_patch *patch=(const void*)((const uint8_t*)work(i,j)+84);
                const float *xy=(const void*)((const uint8_t*)patch+sizeof *patch);
                bool append=true;
                if(request->sink){
                    append=request->routes->routes[request->route_cursor].lane==AYATSURI_STREAM_OPAQUE;
                    ok=model_stream_notify(request,i->model,j,states(i)[j].world_enabled,geometry,patch,xy+2*patch->header.vertices);
                }
                if(ok&&append&&states(i)[j].world_enabled&&patch->header.triangles)
                    ok=ksn_mesh_append(request->pending,patch,xy+2*patch->header.vertices,j);
            }
            states(i)[j].offset=saved_offset;
            if(!ok)return leave(i,AYATSURI_MODEL_RANGE);
            add_count(&i->stats.projection_updates,1);
            if(!((model_stream_request*)context)->unlit)add_count(&i->stats.shade_updates,1);
        }
#else
        if((node[2]==1&&!ellipse_packet(i,j,right,down))||(node[2]==2&&!blend_packet(i,j,right,down,forward))||
           (node[2]==3&&!mesh_packet(i,j,right,down,forward,geometry,NULL,AYATSURI_VISIBILITY_POSITIVE,palette)))
            return leave(i,AYATSURI_MODEL_RANGE);
        if(node[2]){add_count(&i->stats.projection_updates,1);add_count(&i->stats.shade_updates,1);}
#endif
    }
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
    i->mesh_overridden=count!=0||provider!=NULL;i->evaluated=true;return leave(i,AYATSURI_MODEL_OK);
#else
    i->mesh_overridden=count!=0;i->evaluated=true;return leave(i,AYATSURI_MODEL_OK);
#endif
}
#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
/* Existing public entry points retain their original behavior. */
static ayatsuri_model_status evaluate_meshes(ayatsuri_model_instance *i,
        const float camera[9],const float light[6],const ayatsuri_model_mesh_geometry *meshes,size_t count,ayatsuri_model_palette *palette){
    return evaluate_meshes_core(i,camera,light,meshes,count,palette,NULL,NULL,NULL);
}
#endif
ayatsuri_model_status ayatsuri_model_instance_evaluate(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const float camera[9],const float light[6]){
    return ayatsuri_model_evaluate_cached(i,owner,generation,camera,light,NULL);
}
ayatsuri_model_status ayatsuri_model_evaluate_cached(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const float camera[9],const float light[6],ayatsuri_model_palette *palette){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(i->model->provider_only)return leave(i,AYATSURI_MODEL_INVALID);
    return evaluate_meshes(i,camera,light,NULL,0,palette);
}
static bool geometry_span(const ayatsuri_model_instance *i,const void *p,size_t bytes,size_t align){
    return p&&!((uintptr_t)p%align)&&bytes<=UINTPTR_MAX-(uintptr_t)p&&
        !overlaps(p,bytes,i,sizeof *i)&&!overlaps(p,bytes,i->arena,i->arena_bytes);
}
ayatsuri_model_status ayatsuri_model_instance_evaluate_meshes(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const float camera[9],const float light[6],
        const ayatsuri_model_mesh_geometry *meshes,size_t count){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(i->model->provider_only)return leave(i,AYATSURI_MODEL_INVALID);
    if(count>i->model->node_count||(count&&!geometry_span(i,meshes,count*sizeof *meshes,_Alignof(ayatsuri_model_mesh_geometry))))
        return leave(i,AYATSURI_MODEL_INVALID);
    for(size_t k=0;k<count;++k){
        const unsigned id=meshes[k].node_id,nv=meshes[k].vertex_count;
        if(id>=i->model->node_count)return leave(i,AYATSURI_MODEL_INVALID);
        const uint8_t *node=row(i->model,1,id,16);
        if(node[2]!=3||mesh_double(i->model,node))return leave(i,AYATSURI_MODEL_INVALID);
        const uint8_t *descriptor=row(i->model,9,m16(node+4),32);
        if(nv!=m16(descriptor+2)||descriptor[10]||
           !geometry_span(i,meshes[k].vertices,nv*sizeof *meshes[k].vertices,_Alignof(ayatsuri_skin_result)))
            return leave(i,AYATSURI_MODEL_INVALID);
        for(size_t prior=0;prior<k;++prior)if(meshes[prior].node_id==id)return leave(i,AYATSURI_MODEL_INVALID);
        for(unsigned v=0;v<nv;++v){
            const ayatsuri_skin_result *input=meshes[k].vertices+v;double length=0;
            for(unsigned r=0;r<3;++r){
                if(!isfinite(input->position[r])||fabsf(input->position[r])>4096||!isfinite(input->normal[r]))
                    return leave(i,AYATSURI_MODEL_INVALID);
                length+=(double)input->normal[r]*input->normal[r];
            }
            if(fabs(length-1)>1e-4)return leave(i,AYATSURI_MODEL_INVALID);
        }
    }
    return evaluate_meshes(i,camera,light,meshes,count,NULL);
}
ayatsuri_model_status ayatsuri_model_instance_next(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,uint32_t *cursor,ayatsuri_model_packet *out){
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    (void)cursor;(void)out;
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    return leave(i,AYATSURI_MODEL_INVALID);
#else
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!i->evaluated)return leave(i,AYATSURI_MODEL_STATE);
    if(!cursor||!out||overlaps(cursor,sizeof *cursor,out,sizeof *out)||
       overlaps(cursor,sizeof *cursor,i,sizeof *i)||overlaps(cursor,sizeof *cursor,i->model,sizeof *i->model)||
       overlaps(cursor,sizeof *cursor,i->arena,i->arena_bytes)||overlaps(cursor,sizeof *cursor,i->model->data,i->model->bytes)||
       overlaps(out,sizeof *out,i,sizeof *i)||overlaps(out,sizeof *out,i->model,sizeof *i->model)||
       overlaps(out,sizeof *out,i->arena,i->arena_bytes)||overlaps(out,sizeof *out,i->model->data,i->model->bytes)||
       *cursor>i->model->node_count)return leave(i,AYATSURI_MODEL_INVALID);
    for(unsigned j=*cursor;j<i->model->node_count;++j){const uint8_t *node=row(i->model,1,j,16);
        if(node[2]&&states(i)[j].world_enabled){
            if(node[2]==3&&!((const ksn_proc_gouraud_patch *)((const uint8_t *)work(i,j)+84))->header.triangles)continue;
            const unsigned bytes=node_slot_bytes(i->model,j,node);
            *out=(ayatsuri_model_packet){(const uint8_t *)work(i,j),i->lighting,(uint16_t)j,(uint16_t)bytes,
                (uint8_t)(node[2]==3?(mesh_double(i->model,node)?5:4):node[2]==2&&bytes>slot_bytes(node)?3:node[2]),(uint8_t)m16(node+6)};
            *cursor=j+1;return leave(i,AYATSURI_MODEL_OK);
        }}
    *cursor=i->model->node_count;return leave(i,AYATSURI_MODEL_DONE);
#endif
}

ayatsuri_model_status ayatsuri_model_instance_mesh_view(ayatsuri_model_instance *i,
        const void *owner,uint32_t generation,uint16_t id,ayatsuri_model_mesh_view *out){
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    (void)id;(void)out;
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    return leave(i,AYATSURI_MODEL_INVALID);
#else
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!i->evaluated)return leave(i,AYATSURI_MODEL_STATE);
    if(!out||id>=i->model->node_count||
       overlaps(out,sizeof *out,i,sizeof *i)||overlaps(out,sizeof *out,i->model,sizeof *i->model)||
       overlaps(out,sizeof *out,i->arena,i->arena_bytes)||overlaps(out,sizeof *out,i->model->data,i->model->bytes))
        return leave(i,AYATSURI_MODEL_INVALID);
    const uint8_t *node=row(i->model,1,id,16);
    if(node[2]!=3||mesh_double(i->model,node)||!states(i)[id].world_enabled)return leave(i,AYATSURI_MODEL_INVALID);
    const ksn_proc_gouraud_patch *p=(const ksn_proc_gouraud_patch *)((const uint8_t *)work(i,id)+84);
    const float *xy=(const float *)((const uint8_t *)p+sizeof *p);
    *out=(ayatsuri_model_mesh_view){p,xy+2*p->header.vertices,id,p->header.vertices};
    return leave(i,AYATSURI_MODEL_OK);
#endif
}

ayatsuri_model_status ayatsuri_model_instance_sided_mesh_view(ayatsuri_model_instance *i,
        const void *owner,uint32_t generation,uint16_t id,ayatsuri_model_sided_mesh_view *out){
#ifdef AYATSURI_MODEL_STREAM_INTERNAL
    (void)id;(void)out;
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    return leave(i,AYATSURI_MODEL_INVALID);
#else
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!i->evaluated)return leave(i,AYATSURI_MODEL_STATE);
    if(!out||id>=i->model->node_count||overlaps(out,sizeof *out,i,sizeof *i)||
       overlaps(out,sizeof *out,i->model,sizeof *i->model)||overlaps(out,sizeof *out,i->arena,i->arena_bytes)||
       overlaps(out,sizeof *out,i->model->data,i->model->bytes))return leave(i,AYATSURI_MODEL_INVALID);
    const uint8_t *node=row(i->model,1,id,16);
    if(!mesh_double(i->model,node)||!states(i)[id].world_enabled)return leave(i,AYATSURI_MODEL_INVALID);
    const ksn_proc_gouraud_patch *p=(const ksn_proc_gouraud_patch *)((const uint8_t *)work(i,id)+84);
    const float *xy=(const float *)((const uint8_t *)p+sizeof *p);
    const uint16_t *back=mesh_back_colors(i,id,p->header.vertices);
    *out=(ayatsuri_model_sided_mesh_view){p,xy+2*p->header.vertices,back,(const uint8_t *)(back+2*p->header.vertices),id,p->header.vertices};
    return leave(i,AYATSURI_MODEL_OK);
#endif
}

#ifdef AYATSURI_MODEL_EXPERIMENTAL_PROVIDER
/* Opt-in trusted native experiment; never route a JS callback here.
 * Candidate instance is disposable; ready snapshots belong to the caller. */
ayatsuri_model_status ayatsuri_model_candidate_evaluate_provider(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const float camera[9],const float light[6],
        ayatsuri_model_geometry_provider provider,void *context,ayatsuri_skin_result *slot){
    ayatsuri_model_status status=enter(i,owner,generation);if(status)return status;
    if(!provider||!geometry_span(i,slot,32*sizeof *slot,_Alignof(ayatsuri_skin_result))||
       overlaps(slot,32*sizeof *slot,i->model,sizeof *i->model)||
       overlaps(slot,32*sizeof *slot,i->model->data,i->model->bytes)||
       overlaps(slot,32*sizeof *slot,camera,9*sizeof(float))||
       overlaps(slot,32*sizeof *slot,light,6*sizeof(float)))return leave(i,AYATSURI_MODEL_INVALID);
    for(unsigned j=0;j<i->model->node_count;j++){
        const uint8_t *node=row(i->model,1,j,16);
        if(node[2]==3){const uint8_t *d=row(i->model,9,m16(node+4),32);
            if(mesh_double(i->model,node)||d[10]||m16(d+2)>32)return leave(i,AYATSURI_MODEL_INVALID);
        }
    }
    return evaluate_meshes_core(i,camera,light,NULL,0,NULL,provider,context,slot);
}

#endif /* AYATSURI_MODEL_EXPERIMENTAL_PROVIDER */

/* The stream candidate uses a different arena and a geometry provider; its
 * per-mesh results expire during the callback, before a frame is complete. */
#ifndef AYATSURI_MODEL_STREAM_INTERNAL
enum { CONTROLS_PER_NODE=AYATSURI_CONTROL_VISIBLE+1 };

ayatsuri_model_caps ayatsuri_model_capabilities(void){
    return (ayatsuri_model_caps){
        .format_version=1,.max_nodes=AYATSURI_MODEL_MAX_NODES,.max_mesh_vertices=32,
        .max_mesh_triangles=64,.max_asset_bytes=AYATSURI_MODEL_MAX_BYTES,
        .outputs=AYATSURI_OUTPUT_BOTH,.clips_supported=false
    };
}
static bool model_output(const ayatsuri_model *m,const void *out,size_t bytes){
    return m&&m->data&&out&&bytes<=UINTPTR_MAX-(uintptr_t)out&&
        !overlaps(out,bytes,m,sizeof *m)&&!overlaps(out,bytes,m->data,m->bytes);
}
ayatsuri_model_status ayatsuri_model_describe(const ayatsuri_model *m,ayatsuri_model_info *out){
    if(!model_output(m,out,sizeof *out))return AYATSURI_MODEL_INVALID;
    *out=(ayatsuri_model_info){.nodes=m->node_count,.controls=m->node_count*CONTROLS_PER_NODE,.clips=0};
    return AYATSURI_MODEL_OK;
}
ayatsuri_model_status ayatsuri_model_describe_node(const ayatsuri_model *m,uint16_t id,ayatsuri_model_node_info *out){
    if(!model_output(m,out,sizeof *out)||id>=m->node_count)return AYATSURI_MODEL_INVALID;
    const uint8_t *node=row(m,1,id,16);
    const uint8_t *binding=row(m,6,m16(node+10),8);
    *out=(ayatsuri_model_node_info){
        .id=id,.kind=node[2],.parent_id=parent_id(node),
        .name=(const char *)row(m,7,m32(binding+4),1),.name_bytes=m16(binding+2)
    };
    return AYATSURI_MODEL_OK;
}
ayatsuri_model_status ayatsuri_model_describe_control(const ayatsuri_model *m,uint16_t id,ayatsuri_model_control_info *out){
    const uint16_t node=id/CONTROLS_PER_NODE;
    if(!model_output(m,out,sizeof *out)||node>=m->node_count)return AYATSURI_MODEL_INVALID;
    ayatsuri_model_control_info info={.id=id,.node_id=node,.property=id%CONTROLS_PER_NODE};
    if(info.property==AYATSURI_CONTROL_VISIBLE)info.default_value.visible=row(m,1,node,16)[3];
    else memcpy(info.default_value.xyz,row(m,2,node,36)+12*info.property,12);
    *out=info;
    return AYATSURI_MODEL_OK;
}
static bool valid_controls(const ayatsuri_model *model,const ayatsuri_model_control *controls,size_t count){
    uint8_t seen[(AYATSURI_MODEL_MAX_NODES*CONTROLS_PER_NODE+7)/8]={0};
    for(size_t j=0;j<count;j++){
        const unsigned id=controls[j].id,property=id%CONTROLS_PER_NODE;
        if(id>=model->node_count*CONTROLS_PER_NODE)return false;
        const uint8_t bit=(uint8_t)(1u<<(id%8));
        if(seen[id/8]&bit)return false;
        seen[id/8]|=bit;
        if(property==AYATSURI_CONTROL_VISIBLE){
            if(controls[j].value.visible>1)return false;
        }else for(unsigned axis=0;axis<3;axis++){
            const float v=controls[j].value.xyz[axis];
            if(!isfinite(v)||(property==AYATSURI_CONTROL_SCALE&&v==0))return false;
        }
    }
    return true;
}
ayatsuri_model_status ayatsuri_model_evaluate_input(ayatsuri_model_instance *i,const void *owner,
        uint32_t generation,const ayatsuri_model_input *input,ayatsuri_model_evaluation *out){
    ayatsuri_model_status status=enter(i,owner,generation);
    if(status)return status;
    if(!geometry_span(i,input,sizeof *input,_Alignof(ayatsuri_model_input))||
       !geometry_span(i,out,sizeof *out,_Alignof(ayatsuri_model_evaluation))||
       !model_output(i->model,out,sizeof *out)||overlaps(input,sizeof *input,out,sizeof *out)||
       !isfinite(input->time_seconds)||!input->outputs||(input->outputs&~AYATSURI_OUTPUT_BOTH))
        return leave(i,AYATSURI_MODEL_INVALID);
    if(i->model->provider_only||input->clip_id!=AYATSURI_NO_CLIP)return leave(i,AYATSURI_MODEL_UNSUPPORTED);
    if(input->control_count>(size_t)i->model->node_count*CONTROLS_PER_NODE)return leave(i,AYATSURI_MODEL_INVALID);
    const size_t bytes=input->control_count*sizeof *input->controls;
    if(bytes&&(!geometry_span(i,input->controls,bytes,_Alignof(ayatsuri_model_control))||
               overlaps(input->controls,bytes,out,sizeof *out)||
               !valid_controls(i->model,input->controls,input->control_count)))
        return leave(i,AYATSURI_MODEL_INVALID);
    if(i->evaluation_serial==UINT64_MAX)return leave(i,AYATSURI_MODEL_RANGE);
    i->evaluation_outputs=0;
    i->evaluated=false;
    ++i->evaluation_serial;
    add_count(&i->stats.eval_calls,1);
    add_count(&i->mutation_epoch,1);
    for(unsigned j=0;j<i->model->node_count;j++){
        const uint8_t *node=row(i->model,1,j,16);
        model_node_state *s=states(i)+j;
        memcpy(work(i,j)+12,row(i->model,2,j,36),36);
        s->enabled=node[3];
        if(node[2]==1||node[2]==2){
            const uint8_t *material=row(i->model,5,m16(node+8),72);
            s->color=m32(material+44);
            s->opacity=md(material+56);
        }
    }
    for(size_t j=0;j<input->control_count;j++){
        const ayatsuri_model_control *control=input->controls+j;
        const unsigned node=control->id/CONTROLS_PER_NODE,property=control->id%CONTROLS_PER_NODE;
        if(property==AYATSURI_CONTROL_VISIBLE)states(i)[node].enabled=control->value.visible;
        else memcpy(work(i,node)+12+3*property,control->value.xyz,12);
    }
    for(unsigned j=0;j<i->model->node_count;j++){
        const int parent=parent_id(row(i->model,1,j,16));
        update_world_visible(i,j,parent);
        if(input->outputs&AYATSURI_OUTPUT_DRAWABLES){
            if(!update_world_transform(i,j,parent))return leave(i,AYATSURI_MODEL_RANGE);
            add_count(&i->stats.geometry_updates,1);
        }
    }
    i->evaluation_outputs=input->outputs;
    *out=(ayatsuri_model_evaluation){i,owner,generation,i->evaluation_serial};
    return leave(i,AYATSURI_MODEL_OK);
}
static ayatsuri_model_status enter_evaluation(const ayatsuri_model_evaluation *e,unsigned output){
    if(!e)return AYATSURI_MODEL_INVALID;
    ayatsuri_model_status status=enter(e->instance,e->owner,e->generation);
    if(status)return status;
    if(e->instance->evaluation_serial!=e->serial||!(e->instance->evaluation_outputs&output))
        return leave(e->instance,AYATSURI_MODEL_STATE);
    return AYATSURI_MODEL_OK;
}
static bool evaluation_output(const ayatsuri_model_evaluation *e,void *out,size_t size,size_t align){
    return model_output(e->instance->model,out,size)&&geometry_span(e->instance,out,size,align)&&
        !overlaps(e,sizeof *e,out,size);
}
ayatsuri_model_status ayatsuri_model_evaluation_project(const ayatsuri_model_evaluation *e,
        const float camera[9],const float light[6]){
    ayatsuri_model_status status=enter_evaluation(e,AYATSURI_OUTPUT_DRAWABLES);
    if(status)return status;
    ayatsuri_model_instance *i=e->instance;
    if(!geometry_span(i,camera,9*sizeof *camera,_Alignof(float))||
       !geometry_span(i,light,6*sizeof *light,_Alignof(float)))return leave(i,AYATSURI_MODEL_INVALID);
    const uint8_t outputs=i->evaluation_outputs;
    status=evaluate_meshes(i,camera,light,NULL,0,NULL);
    /* Projection reuses the evaluation's world matrices and only writes
     * view-dependent scratch, so a failed projection also preserves it. */
    i->evaluation_outputs=outputs;
    return status;
}
ayatsuri_model_status ayatsuri_model_evaluation_pose(const ayatsuri_model_evaluation *e,uint16_t node,
        ayatsuri_model_pose_view *out){
    ayatsuri_model_status status=enter_evaluation(e,AYATSURI_OUTPUT_POSE);
    if(status)return status;
    ayatsuri_model_instance *i=e->instance;
    if(node>=i->model->node_count||!evaluation_output(e,out,sizeof *out,_Alignof(ayatsuri_model_pose_view)))
        return leave(i,AYATSURI_MODEL_INVALID);
    *out=(ayatsuri_model_pose_view){work(i,node)+12,states(i)[node].enabled,states(i)[node].world_enabled};
    return leave(i,AYATSURI_MODEL_OK);
}
static ayatsuri_model_rows model_rows(const ayatsuri_model *m,unsigned section,unsigned first,
        uint16_t count,uint16_t stride){
    return (ayatsuri_model_rows){count?row(m,section,first,stride):NULL,count,stride};
}
static void describe_mesh(const ayatsuri_model *m,const uint8_t *node,ayatsuri_model_drawable *out){
    const uint8_t *d=row(m,9,m16(node+4),32);
    out->vertices=model_rows(m,10,m16(d),m16(d+2),28);
    out->triangles=model_rows(m,11,m16(d+4),m16(d+6),6);
    out->hole_points=model_rows(m,12,m16(d+8),d[12]+d[13],12);
    memcpy(out->hole_sizes,d+12,2);
    out->triangle_order=d[11];
    out->albedo_rgb565[0]=m16(d+14);
    out->albedo_rgb565[1]=m16(d+16);
    out->mesh_thickness=d[18];
    out->double_sided=mesh_double(m,node);
}
ayatsuri_model_status ayatsuri_model_evaluation_next(const ayatsuri_model_evaluation *e,uint32_t *cursor,
        ayatsuri_model_drawable *out){
    ayatsuri_model_status status=enter_evaluation(e,AYATSURI_OUTPUT_DRAWABLES);
    if(status)return status;
    ayatsuri_model_instance *i=e->instance;
    const ayatsuri_model *m=i->model;
    if(!evaluation_output(e,out,sizeof *out,_Alignof(ayatsuri_model_drawable))||
       !evaluation_output(e,cursor,sizeof *cursor,_Alignof(uint32_t))||
       overlaps(cursor,sizeof *cursor,out,sizeof *out)||*cursor>m->node_count)
        return leave(i,AYATSURI_MODEL_INVALID);
    for(unsigned j=*cursor;j<m->node_count;j++){
        const uint8_t *node=row(m,1,j,16);
        if(!node[2]||!states(i)[j].world_enabled)continue;
        const uint16_t material_id=m16(node+8);
        const uint8_t *mat=row(m,5,material_id,72);
        ayatsuri_model_drawable drawable={
            .node_id=j,.material_id=material_id,.kind=node[2],.to_model=work(i,j),
            .rgb=m32(mat+44),.thickness=md(mat+48),.opacity=md(mat+56),.edge_softness=md(mat+64)
        };
        memcpy(drawable.lighting,mat,sizeof drawable.lighting);
        if(node[2]==3)describe_mesh(m,node,&drawable);
        else{
            if(node[2]==1)drawable.shape=model_rows(m,3,m16(node+4),1,12);
            else{
                drawable.shape=model_rows(m,4,m16(node+4),m16(node+6),24);
                drawable.blend=mf(node+12);
            }
            const uint8_t *plane=node_region(m,j);
            if(plane)drawable.local_plane=(ayatsuri_model_rows){plane,1,32};
        }
        *out=drawable;
        *cursor=j+1;
        return leave(i,AYATSURI_MODEL_OK);
    }
    *cursor=m->node_count;
    return leave(i,AYATSURI_MODEL_DONE);
}
#endif
