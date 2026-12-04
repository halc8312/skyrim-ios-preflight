/* SPDX-License-Identifier: GPL-3.0-only */
/* LE 20.2.0.7 / 12 / 83. Copy only the graph reachable from each verified
 * part. Retain the original shader, UVs and skin data, rebuild private
 * bone links and replace the selected shape's positions with the snapshot. */
#include "mod_ece_head_mesh.h"
#include "mesh_opt_core.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {
using Bytes=std::vector<uint8_t>;
using Id=uint32_t;
constexpr Id none=UINT32_MAX;
struct Bad {int err;};
void require(bool ok,int error=EBADMSG) {if(!ok) throw Bad{error};}
using std::string;
static const string line="Gamebryo File Format, Version 20.2.0.7\n";
struct Cursor {
    const Bytes& b;
    size_t at=0;
    size_t take(size_t n){require(at<=b.size() && n<=b.size()-at);size_t o=at;at+=n;return o;}
    Id get(unsigned n=4){size_t o=take(n);Id x=0;for(unsigned i=0;i<n;++i)x|=Id(b[o+i])<<(8*i);return x;}
    string str(unsigned w=4){size_t n=get(w);require(n<=4096);size_t o=take(n);return string((const char*)b.data()+o,n);}
};
void put(Bytes& b,Id x,unsigned width=4){for(unsigned i=0;i<width;++i)b.push_back(uint8_t(x>>(8*i)));}
void patch(Bytes& b,size_t at,Id x){require(at+4<=b.size());for(unsigned i=0;i<4;++i)b[at+i]=uint8_t(x>>(8*i));}
void text(Bytes& b,const string& s){put(b,(Id)s.size());b.insert(b.end(),s.begin(),s.end());}
void number(Bytes& b,size_t at,float f){Id x; require(std::isfinite(f));std::memcpy(&x,&f,4);patch(b,at,x);}
Id intern(std::vector<string>& names,const string& n){
    auto it=std::find(names.begin(),names.end(),n);
    if(it!=names.end())return (Id)(it-names.begin());
    require(names.size()<4096,EFBIG);names.push_back(n);return (Id)names.size()-1;
}
struct Block {string type;Bytes bytes;};
struct File {
    std::vector<Block> blocks;
    std::vector<string> names;
    const Block& block(Id i)const{require(i<blocks.size());return blocks[i];}
    const string& name(Id i)const{require(i<names.size());return names[i];}
};
File parse(const Bytes& data){
    require(skyrim_classic_nif_layout(data.data(),data.size(),4096));
    Cursor c{data};require(data.size()>line.size() && std::equal(line.begin(),line.end(),data.begin()));c.take(line.size());
    require(c.get()==0x14020007 && c.get(1)==1 && c.get()==12);Id count=c.get();require(c.get()==83);
    for(int j=0;j<3;++j)c.str(1);
    Id nt=c.get(2);std::vector<string> types;for(Id i=0;i<nt;++i)types.push_back(c.str());
    File f;f.blocks.resize(count);
    for(auto& b:f.blocks){Id t=c.get(2);require(t<nt);b.type=types[t];}
    std::vector<Id> sizes;for(Id i=0;i<count;++i)sizes.push_back(c.get());
    Id names=c.get();require(names<=8192);c.get();
    for(Id i=0;i<names;++i)f.names.push_back(c.str());
    Id groups=c.get();c.take(4ull*groups);
    for(Id i=0;i<count;++i){size_t off=c.take(sizes[i]);f.blocks[i].bytes.assign(data.begin()+off,data.begin()+c.at);}
    return f;
}
Bytes encode(const File& f){
    std::vector<string> types;size_t largest=0,total=0;
    for(const auto& b:f.blocks){intern(types,b.type);total+=b.bytes.size();require(total<=ECE_HEAD_EXPORT_LIMIT,EFBIG);}
    Bytes o(line.begin(),line.end());put(o,0x14020007);put(o,1,1);put(o,12);put(o,(Id)f.blocks.size());put(o,83);
    for(int k=0;k<3;++k){put(o,1,1);put(o,0,1);}
    put(o,(Id)types.size(),2);for(const auto& t:types)text(o,t);
    for(const auto& b:f.blocks)put(o,intern(types,b.type),2);
    for(const auto& b:f.blocks)put(o,(Id)b.bytes.size());
    put(o,(Id)f.names.size());for(const auto& n:f.names)largest=std::max(largest,n.size());
    put(o,(Id)largest);for(const auto& n:f.names)text(o,n);put(o,0);
    for(const auto& b:f.blocks)o.insert(o.end(),b.bytes.begin(),b.bytes.end());
    put(o,1);put(o,0);require(o.size()<=ECE_HEAD_EXPORT_LIMIT,EFBIG);return o;
}
Block node(Id name,Id flags,const std::vector<Id>& children,bool root){
    Bytes b;put(b,name);put(b,0);put(b,none);put(b,flags);
    size_t pos=b.size();b.resize(pos+52);for(unsigned k:{12u,28u,44u,48u})number(b,pos+k,1.f);
    put(b,none);put(b,(Id)children.size());for(Id id:children)put(b,id);put(b,0);
    return {root?"BSFadeNode":"NiNode",std::move(b)};
}
/* Offsets in the LE NiGeometry/NiTriShapeData serializers. Every skip,
 * including optional arrays, is checked against that block alone. */
void net(Cursor& c){c.get();Id extras=c.get();require(extras<=1024);c.take(4*extras);c.get();}
struct G {Id n,nt;size_t verts,normals=0,normal_arrays=0,bounds,more,indices;};
G geometry(const Bytes& b){
    Cursor c{b};G g{};c.get();g.n=c.get(2);c.take(2);require(c.get(1)==1 && g.n);g.verts=c.take(g.n*12);
    Id flags=c.get(2);c.get();if(c.get(1)){g.normal_arrays=(flags&4096)?3:1;g.normals=c.take(g.n*12*g.normal_arrays);}
    g.bounds=c.take(16);if(c.get(1))c.take(g.n*16);if(flags&1)c.take(g.n*8);
    c.take(2);g.more=c.take(4);g.nt=c.get(2);
    require(c.get()==3*g.nt && c.get(1)==1);g.indices=c.take(6*g.nt);
    Id groups=c.get(2);for(Id i=0;i<groups;++i)c.take(2*c.get(2));require(c.at==b.size());return g;
}
Id shape_data(const Bytes& b){Cursor c{b};net(c);c.take(60);return c.get();}
Id choose(const File& f,const EceHeadExportShape& s) {
    Id best=none;unsigned score=0;bool tie=false;
    for(Id i=0;i<f.blocks.size();++i){
        const Block& b=f.blocks[i];if(b.type!="NiTriShape")continue;
        Cursor c{b.bytes};Id name=c.get();
        const Block& d=f.block(shape_data(b.bytes));if(d.type!="NiTriShapeData")continue;
        G g=geometry(d.bytes);
        if(g.n!=s.vertices || g.nt!=s.triangles || std::memcmp(d.bytes.data()+g.indices,s.indices,g.nt*6))continue;
        unsigned rank=name!=none && f.name(name)==s.name?2u:1u;
        if(rank>score){score=rank;best=i;tie=false;}else if(rank==score)tie=true;
    }
    require(best!=none && !tie,ESTALE);return best;
}
struct Output {File file;std::map<string,Id> bones;std::vector<Id> shapes,bone_order;size_t retained_bytes=0;};
struct Clone {
    const File& src;Output& dst;const EceHeadExportShape& shape;
    std::map<Id,Id> ids;
    std::vector<Id> busy;
    Id reserve(){require(dst.file.blocks.size()<4096,EFBIG);Id id=(Id)dst.file.blocks.size();dst.file.blocks.emplace_back();return id;}
    Id name(Id id){return id==none?none:intern(dst.file.names,src.name(id));}
    Id bone(Id id){
        if(id==none)return none;
        const auto& srcnode=src.block(id);require(srcnode.type=="NiNode",ENOTSUP);
        Cursor c{srcnode.bytes};auto label=src.name(c.get());require(!label.empty());
        auto old=dst.bones.find(label);if(old!=dst.bones.end())return old->second;
        c.at=0;net(c);Id flags=c.get();Id i=reserve();
        dst.file.blocks[i]=node(intern(dst.file.names,label),flags,{},false);
        dst.bones[label]=i;dst.bone_order.push_back(i);return i;
    }
    Id copy(Id source){
        if(source==none)return none;
        require(std::find(busy.begin(),busy.end(),source)==busy.end() && busy.size()<24);
        auto old=ids.find(source);if(old!=ids.end())return old->second;
        Id id=reserve();ids[source]=id;busy.push_back(source);
        const auto& original=src.block(source);
        require(original.bytes.size()<=ECE_HEAD_EXPORT_LIMIT-dst.retained_bytes,EFBIG);
        dst.retained_bytes+=original.bytes.size();
        Block b=original;Cursor c{b.bytes};
        auto rel=[&](){size_t at=c.at;Id n=c.get();patch(b.bytes,at,copy(n));};
        auto stringref=[&](){size_t at=c.at;patch(b.bytes,at,name(c.get()));};
        auto no_link=[&](){require(c.get()==none,ENOTSUP);};
        auto base=[&](){stringref();Id n=c.get();require(n<=128);for(Id i=0;i<n;++i)rel();no_link();};
        if(b.type=="NiTriShape"){
            base();patch(b.bytes,0,intern(dst.file.names,shape.name));c.take(4);size_t transform=c.take(52);
            for(unsigned k=0;k<3;++k)number(b.bytes,transform+4*k,shape.local[9+k]);
            for(unsigned k=0;k<9;++k)number(b.bytes,transform+12+4*k,shape.local[k]);
            number(b.bytes,transform+48,shape.local[12]);no_link();rel();rel();
            Id materials=c.get();require(materials<=64);for(Id j=0;j<materials;++j)stringref();
            c.take(materials*4+5);rel();rel();require(c.at==b.bytes.size());
        }else if(b.type=="NiTriShapeData"){
            G g=geometry(b.bytes);require(g.n==shape.vertices);
            c.at=g.more;rel();
            float center[3]={};double radius=0;
            for(Id j=0;j<g.n*3;++j){float v=shape.xyz[j];require(std::isfinite(v)&&std::fabs(v)<1.e6f);
                number(b.bytes,g.verts+4*j,v);center[j%3]+=(v/(float)g.n);}
            for(Id j=0;j<g.n;++j){double r=0;for(unsigned k=0;k<3;++k){double d=double(shape.xyz[j*3+k])-center[k];r+=d*d;}radius=std::max(radius,r);}
            if(shape.normals && g.normal_arrays) {
                require(shape.normal_arrays>=g.normal_arrays,ESTALE);
                for(size_t j=0;j<g.n*3*g.normal_arrays;++j)number(b.bytes,g.normals+4*j,shape.normals[j]);
            }
            for(unsigned k=0;k<3;++k)number(b.bytes,g.bounds+4*k,center[k]);
            number(b.bytes,g.bounds+12,std::nextafter((float)std::sqrt(radius),std::numeric_limits<float>::infinity()));
        }else if(b.type=="NiSkinInstance" || b.type=="BSDismemberSkinInstance"){
            rel();rel();size_t at=c.at;c.get();patch(b.bytes,at,1);
            Id n=c.get();require(n<=256);for(Id k=0;k<n;++k){at=c.at;patch(b.bytes,at,bone(c.get()));}
            if(b.type=="BSDismemberSkinInstance"){Id nParts=c.get();require(nParts<=4096);c.take(nParts*4);}
            require(c.at==b.bytes.size());
        }else if(b.type=="BSLightingShaderProperty"){
            Id kind=c.get();base();c.take(24);rel();
            if(shape.tint_kind){
                require((kind==5 || kind==6) && kind==shape.tint_kind && c.at+12<=b.bytes.size(),ESTALE);
                for(unsigned k=0;k<3;++k)number(b.bytes,b.bytes.size()-12+4*k,shape.tint[k]);
            }
        }
        else if(b.type=="NiAlphaProperty"){base();c.take(3);require(c.at==b.bytes.size());}
        else if(b.type=="NiStringExtraData"){stringref();stringref();require(c.at==b.bytes.size());}
        else if(b.type=="BSXFlags" || b.type=="NiIntegerExtraData"){stringref();c.take(4);require(c.at==b.bytes.size());}
        else if(b.type=="BSWArray"){
            // NiExtraData name, then a counted array of uint32 values (no links).
            stringref();Id count=c.get();c.take(size_t(count)*4);require(c.at==b.bytes.size());
        }
        else if(b.type=="BSShaderTextureSet"){
            Id n=c.get();require(n<=32);Bytes updated;put(updated,n);
            for(Id i=0;i<n;++i){string path=c.str();if(shape.has_textures && i<9 && shape.textures[i][0]) {
                    require(std::memchr(shape.textures[i],0,sizeof shape.textures[i]));path=shape.textures[i];}
                text(updated,path);}
            require(c.at==b.bytes.size());b.bytes=std::move(updated);
        }else if(b.type!="NiSkinPartition" && b.type!="NiSkinData" && b.type!="NiAdditionalGeometryData")throw Bad{ENOTSUP};
        dst.file.blocks[id]=std::move(b);busy.pop_back();return id;
    }
};
}
extern "C" int skyrim_ece_encode_head_nif(const EceHeadExportMesh *mesh,EceHeadExportRead reader,void *ctx,
                                        uint8_t **result,size_t *size){
    if(!result || !size)return EINVAL;
    *result=nullptr;*size=0;
    if(!mesh || !reader || !mesh->count || mesh->count>ECE_HEAD_EXPORT_PARTS)return EINVAL;
    try{
        Output out;out.file.blocks.resize(2);unsigned faces=0;
        std::vector<string> labels;
        for(unsigned i=0;i<mesh->count;++i){
            const auto& s=mesh->shapes[i];
            require(s.xyz && s.indices && s.vertices && s.vertices<=65535 && s.triangles && s.triangles<=65535,EINVAL);
            require(s.local[12]>0 && s.name[0] && s.model[0] && std::memchr(s.name,0,sizeof s.name) && std::memchr(s.model,0,sizeof s.model),EINVAL);
            require(std::find(labels.begin(),labels.end(),s.name)==labels.end(),ESTALE);labels.emplace_back(s.name);
            for(unsigned j=0;j<3*s.triangles;++j)require(s.indices[j]<s.vertices);
            uint8_t *raw=nullptr;size_t length=0;int err=reader(ctx,s.model,&raw,&length);
            std::unique_ptr<uint8_t,decltype(&std::free)> hold(raw,std::free);if(err)throw Bad{err};
            require(raw && length && length<=ECE_HEAD_EXPORT_LIMIT,EFBIG);
            File f=parse(Bytes(raw,raw+length));Clone clone{f,out,s,{},{}};
            out.shapes.push_back(clone.copy(choose(f,s)));faces+=s.is_face;
        }
        require(faces==1,ESTALE);
        out.file.blocks[0]=node(intern(out.file.names,"Scene Root"),14,{1},true);
        auto children=out.shapes;children.insert(children.end(),out.bone_order.begin(),out.bone_order.end());
        out.file.blocks[1]=node(intern(out.file.names,"BSFaceGenNiNodeSkinned"),14,children,false);
        Bytes file=encode(out.file);require(skyrim_classic_nif_layout(file.data(),file.size(),4096));
        auto *ret=(uint8_t*)std::malloc(file.size());if(!ret)return ENOMEM;
        std::memcpy(ret,file.data(),file.size());*result=ret;*size=file.size();return 0;
    }catch(const Bad& e){return e.err;}catch(const std::bad_alloc&){return ENOMEM;}catch(...){return EINVAL;}
}
extern "C" void skyrim_ece_free_head_mesh(EceHeadExportMesh *mesh){
    if(!mesh)return;
    for(unsigned i=0;i<mesh->count && i<ECE_HEAD_EXPORT_PARTS;++i){std::free(mesh->shapes[i].xyz);std::free(mesh->shapes[i].indices);std::free(mesh->shapes[i].normals);}
    std::free(mesh);
}
