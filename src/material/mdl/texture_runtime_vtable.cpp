// The native texture runtime's callback table: the texture, BSDF data and
// scene data lookups the generated CPU code calls per shading point.

#include "texture_runtime.h"
#include "core/render_profile.h"
#include "core/math_utils.h"
#include "core/df_table_filter.h"
#include "core/exit_guard.h"
#include "core/utf8_path.h"
#include "shared/texture_levels.h"
#include "texture/texture_size_limit.h"

#include <cstdlib>
#include <string_view>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>

namespace mdl {
namespace {
using Base = mi::neuraylib::Texture_handler_base;
using Deriv2 = mi::neuraylib::tct_deriv_float2;

NativeTextureRuntime const *Self(Base const *base)
{
    auto const *handler=reinterpret_cast<NativeTextureRuntime::Handler const *>(base);
    return handler ? handler->owner : nullptr;
}

// What a Recorder's scene data differs by from the defaults: `value`, and for
// integers a whole number that differs between values an eighth apart.
float Recorded(Base const *base) { return reinterpret_cast<NativeTextureRuntime::Recorder const *>(base)->value; }
int RecordedInteger(Base const *base) { return 1 + int(8.0f * Recorded(base)); }

template <int N>
void Offset(float *out, Base const *base, float const *defaults)
{
    for (int i=0;i<N;++i) out[i]=defaults[i]+Recorded(base);
}
template <int N>
void Offset(int *out, Base const *base, int const *defaults)
{
    for (int i=0;i<N;++i) out[i]=defaults[i]+RecordedInteger(base);
}

prism::TextureWrap Wrap(mi::neuraylib::Tex_wrap_mode mode)
{
    using M = mi::neuraylib::Tex_wrap_mode;
    switch (mode) {
    case M::TEX_WRAP_CLAMP: return prism::TextureWrap::Clamp;
    case M::TEX_WRAP_REPEAT: return prism::TextureWrap::Periodic;
    case M::TEX_WRAP_MIRRORED_REPEAT: return prism::TextureWrap::Mirror;
    // Clip rejects outside coordinates before lookup; valid edge coordinates
    // still clamp their interpolation neighbors, as in the MDL runtime.
    case M::TEX_WRAP_CLIP: return prism::TextureWrap::Clamp;
    default: return prism::TextureWrap::Default;
    }
}

// MDL applies wrapping to the lookup coordinate before mapping it into the
// cropped interval. Doing this explicitly also keeps UDIM tile selection based
// on the uncropped coordinate, as required by the native texture ABI.
bool Remap(float &x, float &dx, float &dy, mi::neuraylib::Tex_wrap_mode mode)
{
    using M = mi::neuraylib::Tex_wrap_mode;
    if (mode == M::TEX_WRAP_CLIP && (x < 0.0f || x > 1.0f)) return false;
    if (mode == M::TEX_WRAP_CLAMP || mode == M::TEX_WRAP_CLIP) {
        if (x <= 0.0f || x >= 1.0f) dx=dy=0.0f;
        x=std::clamp(x,0.0f,1.0f);
    } else if (mode == M::TEX_WRAP_MIRRORED_REPEAT) {
        const float cell=std::floor(x);
        x-=cell;
        if (std::fmod(std::abs(cell),2.0f)!=0) { x=1.0f-x; dx=-dx; dy=-dy; }
    } else { // repeat and the ABI's default wrap mode
        x-=std::floor(x);
    }
    return true;
}

// MDL expands scalar images to RGB and supplies opaque alpha for images
// without an alpha channel. OIIO instead fills absent lookup channels with 0.
void ExpandChannels(int channels, float out[4])
{
    if (channels == 1) { out[1]=out[2]=out[0]; out[3]=1.0f; }
    else if (channels == 2) { out[3]=out[1]; out[1]=out[2]=out[0]; }
    else if (channels == 3) out[3]=1.0f;
}

// The whole image: croppedResource returns the source itself.
bool FullCrop(float const cropS[2],float const cropT[2])
{
    return cropS[0]==0 && cropS[1]==1 && cropT[0]==0 && cropT[1]==1;
}

bool CropAxis(float const crop[2],size_t size,size_t* offset,size_t* resolution)
{
    // The whole axis, which MDL passes for every BSDF data table: the result
    // of the general case below without its arithmetic.
    if(crop && crop[0]==0.0f && crop[1]==1.0f && size) { *offset=0; *resolution=size; return true; }
    if(!crop || !isFinite(crop[0]) || !isFinite(crop[1]) ||
       crop[0]<0.0f || crop[1]>1.0f || crop[1]<crop[0] || !size)return false;
    *offset=static_cast<size_t>(float(size-1)*crop[0]);
    *resolution=std::max<size_t>(static_cast<size_t>(float(size)*(crop[1]-crop[0])),1);
    if(*offset>=size)*offset=size-1;
    *resolution=std::min(*resolution,size-*offset);
    return true;
}

bool RemapTexel(float coordinate,size_t size,mi::neuraylib::Tex_wrap_mode mode,
                size_t offset,int64_t* lower,int64_t* upper,float* fraction)
{
    using M=mi::neuraylib::Tex_wrap_mode;
    if(!isFinite(coordinate) || !size)return false;
    if(mode==M::TEX_WRAP_CLIP && (coordinate<0.0f || coordinate>=1.0f))return false;
    const double tex=double(coordinate)*double(size)-0.5;
    if(tex<double(std::numeric_limits<int64_t>::min()+2) ||
       tex>double(std::numeric_limits<int64_t>::max()-2))return false;
    // floor(tex), exact in this range: truncation, one less below zero.
    int64_t base=static_cast<int64_t>(tex);
    if(double(base)>tex)--base;
    *fraction=static_cast<float>(tex-double(base));
    auto map=[&](int64_t value)->int64_t {
        const int64_t n=static_cast<int64_t>(size);
        if(mode==M::TEX_WRAP_CLAMP || mode==M::TEX_WRAP_CLIP)
            return std::clamp<int64_t>(value,0,n-1)+static_cast<int64_t>(offset);
        int64_t cell=value/n;
        int64_t local=value%n;
        if(local<0){local+=n;--cell;}
        if(mode==M::TEX_WRAP_MIRRORED_REPEAT && (std::abs(cell)%2)==1)
            local=n-1-local;
        return local+static_cast<int64_t>(offset);
    };
    *lower=map(base);*upper=map(base+1);return true;
}

void LoadDfTexel(const float* values,size_t width,size_t height,size_t depth,
                 size_t components,int64_t x,int64_t y,int64_t z,float out[4])
{
    out[0]=out[1]=out[2]=0.0f;out[3]=1.0f;
    if(x<0||y<0||z<0||size_t(x)>=width||size_t(y)>=height||size_t(z)>=depth)return;
    const size_t index=((size_t(z)*height+size_t(y))*width+size_t(x))*components;
    if(components==1)out[0]=out[1]=out[2]=values[index];
    else {out[0]=values[index];out[1]=values[index+1];out[2]=values[index+2];}
}

inline float Lerp(float a,float b,float t){return (1.0f-t)*a+t*b;}

// The trilinear blend of eight corner values, in the order of the per-channel
// loop it replaces (same operations, so the same float result).
inline float Trilerp(float const c[8],float fx,float fy,float fz)
{
    const float a=Lerp(Lerp(c[0],c[1],fx),Lerp(c[2],c[3],fx),fy);
    const float b=Lerp(Lerp(c[4],c[5],fx),Lerp(c[6],c[7],fx),fy);
    return Lerp(a,b,fz);
}

// A BSDF data table's filtered lookup (the native ABI's 3D lookups, which
// layered BSDFs call at every layer, per sample and per evaluate). The same
// arithmetic as reading the eight corners with LoadDfTexel and blending four
// channels, channel by channel, so the results are bit-identical; faster in
// three ways: the wrapped and cropped texel coordinates are always inside
// the table (CropAxis keeps offset + resolution <= size and RemapTexel stays
// in [offset, offset + n)), so texels are read without bounds checks; a
// scalar table's channel is blended once and copied; and `channels` 3 (the
// float3 entry) skips the alpha, the blend of eight ones. out keeps its
// zeros where the lookup fails.
void LookupDfTable(const float* values,size_t width,size_t height,size_t depth,size_t components,
                   float const coord[3],mi::neuraylib::Tex_wrap_mode wu,mi::neuraylib::Tex_wrap_mode wv,
                   mi::neuraylib::Tex_wrap_mode ww,float const cu[2],float const cv[2],float const cw[2],
                   int channels,float out[4])
{
    size_t ox=0,oy=0,oz=0,nx=0,ny=0,nz=0;
    if(!CropAxis(cu,width,&ox,&nx) || !CropAxis(cv,height,&oy,&ny) || !CropAxis(cw,depth,&oz,&nz))return;
    int64_t x0=0,x1=0,y0=0,y1=0,z0=0,z1=0;float fx=0,fy=0,fz=0;
    if(!RemapTexel(coord[0],nx,wu,ox,&x0,&x1,&fx) ||
       !RemapTexel(coord[1],ny,wv,oy,&y0,&y1,&fy) ||
       !RemapTexel(coord[2],nz,ww,oz,&z0,&z1,&fz))return;
    // As the MDL SDK's runtime filters 3D textures (smootherstep in x and y),
    // the same expression as the GPU runtime's: the default;
    // PRISM_DF_TABLE_FILTER=trilinear filters them trilinearly.
    static const bool sdkFilter=prism::core::DfTableSdkFilter();
    if(sdkFilter){
        fx*=fx*fx*(fx*(fx*6.0f-15.0f)+10.0f);
        fy*=fy*fy*(fy*(fy*6.0f-15.0f)+10.0f);
    }
    auto at=[&](int64_t x,int64_t y,int64_t z){
        return values+((size_t(z)*height+size_t(y))*width+size_t(x))*components;
    };
    float const* corner[8]={at(x0,y0,z0),at(x1,y0,z0),at(x0,y1,z0),at(x1,y1,z0),
                            at(x0,y0,z1),at(x1,y0,z1),at(x0,y1,z1),at(x1,y1,z1)};
    float c[8];
    if(components==1) {
        for(int i=0;i<8;++i)c[i]=corner[i][0];
        out[0]=out[1]=out[2]=Trilerp(c,fx,fy,fz);
    } else {
        for(int channel=0;channel<3;++channel) {
            for(int i=0;i<8;++i)c[i]=corner[i][channel];
            out[channel]=Trilerp(c,fx,fy,fz);
        }
    }
    if(channels==4) {
        for(int i=0;i<8;++i)c[i]=1.0f;
        out[3]=Trilerp(c,fx,fy,fz);
    }
}
}

void NativeTextureRuntime::lookupForTesting(float s,float t,float dsdx,float dtdx,
    float dsdy,float dtdy,float out[4]) const
{
    const float crop[2]={0,1};
    lookupForTesting(s,t,dsdx,dtdx,dsdy,dtdy,out,
        mi::neuraylib::TEX_WRAP_CLAMP,mi::neuraylib::TEX_WRAP_CLAMP,crop,crop);
}

void NativeTextureRuntime::lookup3dForTesting(float s,float t,float r,float out[4],
    mi::neuraylib::Tex_wrap_mode wrapS,mi::neuraylib::Tex_wrap_mode wrapT,
    mi::neuraylib::Tex_wrap_mode wrapR,float const cropS[2],float const cropT[2],
    float const cropR[2]) const
{
    const float coord[3]={s,t,r};
    Vtable().m_tex_lookup_float4_3d(out,
        reinterpret_cast<Base const*>(&m_handler),1,coord,wrapS,wrapT,wrapR,
        cropS,cropT,cropR,0.0f);
}

void NativeTextureRuntime::lookupForTesting(float s,float t,float dsdx,float dtdx,
    float dsdy,float dtdy,float out[4],mi::neuraylib::Tex_wrap_mode wrapS,
    mi::neuraylib::Tex_wrap_mode wrapT,float const cropS[2],float const cropT[2]) const
{
    Deriv2 coord{}; coord.val={s,t}; coord.dx={dsdx,dtdx}; coord.dy={dsdy,dtdy};
    Vtable().m_tex_lookup_float4_2d(out,
        reinterpret_cast<Base const*>(&m_handler),1,&coord,
        wrapS,wrapT,cropS,cropT,0);
}

std::shared_ptr<const prism::TextureResource> NativeTextureRuntime::croppedResource(
    std::shared_ptr<const prism::TextureResource> const& source,
    float const cropS[2],float const cropT[2]) const
{
    if (FullCrop(cropS,cropT)) return source;
    if (!isFinite(cropS[0]) || !isFinite(cropS[1]) ||
        !isFinite(cropT[0]) || !isFinite(cropT[1])) return {};
    // MDL defines cropping as an integer texel rectangle, not a continuous
    // coordinate scale. Generate the crop's own mips so border filtering does
    // not pull colors from the excluded part of the source image.
    const float s0=std::clamp(cropS[0],0.0f,1.0f), s1=std::clamp(cropS[1],s0,1.0f);
    const float t0=std::clamp(cropT[0],0.0f,1.0f), t1=std::clamp(cropT[1],t0,1.0f);
    const int x=int((source->width()-1)*s0), bottom=int((source->height()-1)*t0);
    const int width=std::min(source->width()-x,std::max(1,int(source->width()*(s1-s0))));
    const int height=std::min(source->height()-bottom,std::max(1,int(source->height()*(t1-t0))));
    const int y=source->height()-bottom-height;
    const CropKey key{source.get(),x,y,width,height};
    std::lock_guard lock(m_cropMutex);
    if (auto found=m_crops.find(key);found!=m_crops.end()) {
        found->second.lastUse=++m_cropClock;
        return found->second.resource;
    }
    const int channels=source->channels();
    std::vector<float> pixels(size_t(width)*height*channels);
    if(!m_service->readPixels(*source,x,y,x+width,y+height,0,channels,pixels.data())) return {};
    OIIO::ImageSpec spec(width,height,channels,OIIO::TypeDesc::FLOAT);
    if(channels==2 || channels==4) spec.alpha_channel=channels-1;
    OIIO::ImageBuf image(spec);
    if(!image.set_pixels(OIIO::ROI(0,width,0,height,0,1,0,channels),
                         OIIO::TypeDesc::FLOAT,pixels.data())) return {};
    auto prepared=m_service->prepare(image);
    // Crop parameters can be varying expressions. Bound retained handles;
    // disk entries and OIIO tiles remain subject to the shared cache budgets.
    if(m_crops.size()>=64) {
        auto oldest=std::min_element(m_crops.begin(),m_crops.end(),
            [](auto const& a,auto const& b){return a.second.lastUse<b.second.lastUse;});
        m_crops.erase(oldest);
    }
    if(prepared) m_crops.emplace(key,CropEntry{prepared,++m_cropClock});
    return prepared;
}

mi::neuraylib::Texture_handler_deriv_vtable const &NativeTextureRuntime::Vtable()
{
    static const auto table=[] {
        mi::neuraylib::Texture_handler_deriv_vtable v{};
        v.m_tex_lookup_float4_2d=[](float out[4],Base const *base,unsigned index,
            Deriv2 const *coord,mi::neuraylib::Tex_wrap_mode wu,
            mi::neuraylib::Tex_wrap_mode wv,float const cu[2],float const cv[2],float) {
            prism::profiling::Scope timer(prism::profiling::TextureLookup);
            out[0]=out[1]=out[2]=out[3]=0.0f;
            auto const *self=Self(base);
            if (!self || index>=self->m_textures.size() || !coord) return;
            auto const &texture=self->m_textures[index];
            const float sourceS=coord->val.x,sourceT=coord->val.y;
            if(!isFinite(sourceS) || !isFinite(sourceT)) return;
            if(texture.tiled && (sourceS < -2147483648.0 || sourceS >= 2147483648.0 ||
                                 sourceT < -2147483648.0 || sourceT >= 2147483648.0)) return;
            int tileU=texture.tiled ? int(std::floor(sourceS)) : 0;
            int tileV=texture.tiled ? int(std::floor(sourceT)) : 0;
            auto found=texture.tiles.find({tileU,tileV});
            if (found==texture.tiles.end()) return;
            float s=texture.tiled ? sourceS-tileU : sourceS;
            float t=texture.tiled ? sourceT-tileV : sourceT;
            float dsdx=coord->dx.x,dsdy=coord->dy.x;
            float dtdx=coord->dx.y,dtdy=coord->dy.y;
            if (!Remap(s,dsdx,dsdy,wu) || !Remap(t,dtdx,dtdy,wv)) return;
            // The uncropped image (the common case) is read through a raw
            // pointer: m_textures owns it for the runtime's lifetime, and the
            // runtime outlives every call of its materials' code (the bound
            // target holds it). Copying the shared_ptr here cost two atomic
            // operations on one control block per lookup from every thread.
            // A crop's resource is pinned by `cropped` for the lookup, since
            // the crop cache may evict it meanwhile.
            prism::TextureResource const* resource=found->second.get();
            std::shared_ptr<const prism::TextureResource> cropped;
            if (!FullCrop(cu,cv)) {
                try { cropped=self->croppedResource(found->second,cu,cv); }
                catch(std::exception const& error) {
                    if(!self->m_reportedLookupFailure.exchange(true))
                        std::cerr << "MDL texture crop preparation failed: " << error.what() << '\n';
                }
                resource=cropped.get();
            }
            if(!resource) { out[0]=out[2]=out[3]=1.0f; return; }
            prism::TextureLookup q;
            // MDL canvas coordinates start at the lower-left; OIIO texture
            // coordinates start at the upper-left. Flip derivatives as well.
            q.s=s; q.t=1.0f-t;
            q.dsdx=dsdx; q.dtdx=-dtdx;
            q.dsdy=dsdy; q.dtdy=-dtdy;
            // Wrapping is already applied in the MDL coordinate domain above.
            q.wrapS=Wrap(wu); q.wrapT=Wrap(wv);
            q.filtering=(dsdx==0 && dsdy==0 && dtdx==0 && dtdy==0)
                ? prism::TextureFiltering::Bilinear : prism::TextureFiltering::Filtered;
            // By the whole image's size, also for a crop of it, as on the GPU.
            q.finestLevel=prism::FinestLevelWithin(found->second->width(),found->second->height(),
                                                   Thread().textureSizeLimit);
            if (!self->m_service->lookup(*resource,q,4,out)) {
                out[0]=out[2]=out[3]=1.0f; out[1]=0.0f;
                // A host's exit drops textures still being written: not a failure to report.
                if (!prism::exit_guard::HostExiting() && !self->m_reportedLookupFailure.exchange(true))
                    std::cerr << "MDL TextureSystem lookup failed; affected texels are magenta ("
                              << prism::Utf8(resource->preparedPath()) << ": "
                              << prism::TextureService::lastError() << ")\n";
            } else ExpandChannels(resource->channels(),out);
        };
        v.m_tex_lookup_float3_2d=[](float out[3],Base const *base,unsigned index,
            Deriv2 const *coord,mi::neuraylib::Tex_wrap_mode wu,
            mi::neuraylib::Tex_wrap_mode wv,float const cu[2],float const cv[2],float frame) {
            float tmp[4]{};
            Vtable().m_tex_lookup_float4_2d(tmp,base,index,coord,wu,wv,cu,cv,frame);
            out[0]=tmp[0];out[1]=tmp[1];out[2]=tmp[2];
        };
        v.m_tex_lookup_float4_3d=[](float out[4],Base const *base,unsigned index,
            float const coord[3],mi::neuraylib::Tex_wrap_mode wu,
            mi::neuraylib::Tex_wrap_mode wv,mi::neuraylib::Tex_wrap_mode ww,
            float const cu[2],float const cv[2],float const cw[2],float) {
            prism::profiling::Scope timer(prism::profiling::BsdfDataLookup);
            out[0]=out[1]=out[2]=out[3]=0.0f;
            auto const *self=Self(base);
            if(!self || !coord || index>=self->m_textures.size())return;
            auto const* table=self->m_textures[index].dfData.get();
            if(!table)return;
            LookupDfTable(table->values.data(),table->width,table->height,table->depth,table->components,
                          coord,wu,wv,ww,cu,cv,cw,4,out);
        };
        v.m_tex_lookup_float3_3d=[](float out[3],Base const *base,unsigned index,
            float const coord[3],mi::neuraylib::Tex_wrap_mode wu,
            mi::neuraylib::Tex_wrap_mode wv,mi::neuraylib::Tex_wrap_mode ww,
            float const cu[2],float const cv[2],float const cw[2],float) {
            prism::profiling::Scope timer(prism::profiling::BsdfDataLookup);
            float value[4]{};
            auto const *self=Self(base);
            if(self && coord && index<self->m_textures.size())
                if(auto const* table=self->m_textures[index].dfData.get())
                    LookupDfTable(table->values.data(),table->width,table->height,table->depth,
                                  table->components,coord,wu,wv,ww,cu,cv,cw,3,value);
            out[0]=value[0];out[1]=value[1];out[2]=value[2];
        };
        v.m_tex_texel_float4_3d=[](float out[4],Base const *base,unsigned index,
            int const coord[3],float) {
            out[0]=out[1]=out[2]=out[3]=0.0f;
            auto const *self=Self(base);
            if(!self || !coord || index>=self->m_textures.size())return;
            auto const& table=self->m_textures[index].dfData;
            if(!table)return;
            LoadDfTexel(table->values.data(),table->width,table->height,table->depth,
                        table->components,coord[0],coord[1],coord[2],out);
        };
        v.m_tex_texel_float4_2d=[](float out[4],Base const *base,unsigned index,
            int const coord[2],int const uvTile[2],float) {
            out[0]=out[1]=out[2]=out[3]=0.0f;
            auto const *self=Self(base);
            if(!self || index>=self->m_textures.size()) return;
            auto found=self->m_textures[index].tiles.find({uvTile[0],uvTile[1]});
            if(found==self->m_textures[index].tiles.end()) return;
            if(coord[0]<0 || coord[1]<0 || coord[0]>=found->second->width() ||
               coord[1]>=found->second->height()) return;
            const int width=found->second->width(),height=found->second->height();
            prism::TextureLookup q;
            q.s=(coord[0]+0.5f)/width;
            q.t=1.0f-(coord[1]+0.5f)/height;
            q.nearest=true; q.filtering=prism::TextureFiltering::Bilinear;
            q.finestLevel=prism::FinestLevelWithin(width,height,Thread().textureSizeLimit);
            if(q.finestLevel>0) {
                // The centre of the texel the GPU reads (gpu_image_texel).
                const int loadedWidth=std::max(1,width>>q.finestLevel);
                const int loadedHeight=std::max(1,height>>q.finestLevel);
                q.s=(loadedTexel(unsigned(coord[0]),unsigned(loadedWidth),unsigned(width))+0.5f)/loadedWidth;
                q.t=(loadedTexel(unsigned(height-1-coord[1]),unsigned(loadedHeight),unsigned(height))+0.5f)/loadedHeight;
            }
            if(self->m_service->lookup(*found->second,q,4,out))
                ExpandChannels(found->second->channels(),out);
        };
        v.m_tex_texture_isvalid=[](Base const *base,unsigned index) {
            auto const *self=Self(base);
            return self && index<self->m_textures.size() &&
                (!self->m_textures[index].tiles.empty() ||
                 bool(self->m_textures[index].dfData));
        };
        v.m_tex_resolution_2d=[](int out[2],Base const *base,unsigned index,
            int const tile[2],float) {
            out[0]=out[1]=0; auto const *self=Self(base);
            if (!self || index>=self->m_textures.size()) return;
            auto found=self->m_textures[index].tiles.find({tile[0],tile[1]});
            if(found==self->m_textures[index].tiles.end()) return;
            out[0]=found->second->width();out[1]=found->second->height();
        };
        v.m_tex_resolution_3d=[](int out[3],Base const *base,unsigned index,float) {
            out[0]=out[1]=out[2]=0;auto const *self=Self(base);
            if(!self || index>=self->m_textures.size())return;
            auto const& table=self->m_textures[index].dfData;if(!table)return;
            out[0]=static_cast<int>(table->width);out[1]=static_cast<int>(table->height);
            out[2]=static_cast<int>(table->depth);
        };
        v.m_tex_frame=[](int out[2],Base const*,unsigned){out[0]=out[1]=0;};
        // MDL's adapt_normal hook (backend option use_renderer_adapt_normal).
        v.m_adapt_normal=[](float out[3],Base const*,
            mi::neuraylib::Shading_state_material_with_derivs* state,float const n[3]) {
            NativeTextureRuntime::AdaptNormal(out,state,n); };
        // Scene data: the texture coordinates under their usual primvar
        // names; other primvars return the defaults. States carry derivatives;
        // a named mesh primvar's come from the hit's barycentric differentials.
        v.m_scene_data_isvalid=[](Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned id){
            float probe[4];
            return Self(base)->isTexcoordSceneData(id) || Self(base)->isCameraPositionSceneData(id) ||
                Self(base)->lookupPrimvar(id,probe,4);};
        v.m_scene_data_lookup_float=[](Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned id,float d,bool){
            float out=d;Self(base)->lookupPrimvar(id,&out,1);return out;};
        v.m_scene_data_lookup_float2=[](float out[2],Base const* base,
            mi::neuraylib::Shading_state_material* state,unsigned id,float const d[2],bool){
            if(state && Self(base)->isTexcoordSceneData(id)) {
                auto const* uv=reinterpret_cast<mi::neuraylib::Shading_state_material_with_derivs*>(
                    state)->text_coords;
                out[0]=uv[0].val.x;out[1]=uv[0].val.y;return;
            }
            if(Self(base)->lookupPrimvar(id,out,2))return;
            out[0]=d[0];out[1]=d[1];};
        v.m_scene_data_lookup_float3=[](float out[3],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned id,float const d[3],bool){
            const bool view=Self(base)->isCameraPositionSceneData(id);
            if(!view&&Self(base)->lookupPrimvar(id,out,3))return;
            for(int i=0;i<3;++i)out[i]=view?Thread().viewOrigin[i]:d[i];};
        v.m_scene_data_lookup_float4=[](float out[4],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned id,float const d[4],bool){
            if(Self(base)->lookupPrimvar(id,out,4))return;
            for(int i=0;i<4;++i)out[i]=d[i];};
        v.m_scene_data_lookup_int=[](Base const*,
            mi::neuraylib::Shading_state_material*,unsigned,int d,bool){return d;};
        v.m_scene_data_lookup_int2=[](int out[2],Base const*,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[2],bool){
            out[0]=d[0];out[1]=d[1];};
        v.m_scene_data_lookup_int3=[](int out[3],Base const*,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[3],bool){
            for(int i=0;i<3;++i)out[i]=d[i];};
        v.m_scene_data_lookup_int4=[](int out[4],Base const*,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[4],bool){
            for(int i=0;i<4;++i)out[i]=d[i];};
        v.m_scene_data_lookup_color=[](float out[3],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned id,float const d[3],bool){
            if(Self(base)->lookupPrimvar(id,out,3))return;
            for(int i=0;i<3;++i)out[i]=d[i];};
        v.m_scene_data_lookup_float4x4=[](float out[16],Base const*,
            mi::neuraylib::Shading_state_material*,unsigned,float const d[16],bool){
            for(int i=0;i<16;++i)out[i]=d[i];};
        v.m_scene_data_lookup_deriv_float=[](
            mi::neuraylib::tct_deriv_float *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned id,
            mi::neuraylib::tct_deriv_float const *d,bool){
            *out=*d;
            float value,dx,dy;
            if(Self(base)->lookupPrimvarDerivatives(id,&value,&dx,&dy,1)){out->val=value;out->dx=dx;out->dy=dy;}};
        v.m_scene_data_lookup_deriv_float2=[](
            mi::neuraylib::tct_deriv_arr_float_2 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs* state,unsigned id,
            mi::neuraylib::tct_deriv_arr_float_2 const *d,bool){
            if(state && Self(base)->isTexcoordSceneData(id)) {
                auto const& uv=state->text_coords[0];
                out->val[0]=uv.val.x;out->val[1]=uv.val.y;
                out->dx[0]=uv.dx.x;out->dx[1]=uv.dx.y;
                out->dy[0]=uv.dy.x;out->dy[1]=uv.dy.y;
                return;
            }
            float value[2],dx[2],dy[2];
            if(Self(base)->lookupPrimvarDerivatives(id,value,dx,dy,2)) {
                for(int i=0;i<2;++i){out->val[i]=value[i];out->dx[i]=dx[i];out->dy[i]=dy[i];}
                return;
            }
            *out=*d;};
        v.m_scene_data_lookup_deriv_float3=[](
            mi::neuraylib::tct_deriv_arr_float_3 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned id,
            mi::neuraylib::tct_deriv_arr_float_3 const *d,bool){
            *out=*d;
            float value[3],dx[3],dy[3];
            if(Self(base)->isCameraPositionSceneData(id))
                for(int i=0;i<3;++i){out->val[i]=Thread().viewOrigin[i];out->dx[i]=0.0f;out->dy[i]=0.0f;}
            else if(Self(base)->lookupPrimvarDerivatives(id,value,dx,dy,3))
                for(int i=0;i<3;++i){out->val[i]=value[i];out->dx[i]=dx[i];out->dy[i]=dy[i];}};
        v.m_scene_data_lookup_deriv_float4=[](
            mi::neuraylib::tct_deriv_arr_float_4 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned id,
            mi::neuraylib::tct_deriv_arr_float_4 const *d,bool){
            *out=*d;
            float value[4],dx[4],dy[4];
            if(Self(base)->lookupPrimvarDerivatives(id,value,dx,dy,4))
                for(int i=0;i<4;++i){out->val[i]=value[i];out->dx[i]=dx[i];out->dy[i]=dy[i];}};
        v.m_scene_data_lookup_deriv_color=[](
            mi::neuraylib::tct_deriv_arr_float_3 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned id,
            mi::neuraylib::tct_deriv_arr_float_3 const *d,bool){
            *out=*d;
            float value[3],dx[3],dy[3];
            if(Self(base)->lookupPrimvarDerivatives(id,value,dx,dy,3))
                for(int i=0;i<3;++i){out->val[i]=value[i];out->dx[i]=dx[i];out->dy[i]=dy[i];}};
        return v;
    }();
    return table;
}

mi::neuraylib::Texture_handler_deriv_vtable const &NativeTextureRuntime::RecordingVtable()
{
    static const auto table=[] {
        mi::neuraylib::Texture_handler_deriv_vtable v=Vtable();
        v.m_tex_lookup_float4_2d=[](float out[4],Base const *base,unsigned index,
            Deriv2 const *coord,mi::neuraylib::Tex_wrap_mode,mi::neuraylib::Tex_wrap_mode,
            float const cu[2],float const cv[2],float) {
            auto *recorder=const_cast<Recorder *>(reinterpret_cast<Recorder const *>(base));
            out[0]=out[1]=out[2]=out[3]=recorder->value;
            if(coord) recorder->lookups.push_back({index,coord->val.x,coord->val.y,coord->dx.x,coord->dx.y,
                                                   coord->dy.x,coord->dy.y,!FullCrop(cu,cv)});
        };
        v.m_tex_lookup_float3_2d=[](float out[3],Base const *base,unsigned index,
            Deriv2 const *coord,mi::neuraylib::Tex_wrap_mode wu,
            mi::neuraylib::Tex_wrap_mode wv,float const cu[2],float const cv[2],float frame) {
            float value[4];
            RecordingVtable().m_tex_lookup_float4_2d(value,base,index,coord,wu,wv,cu,cv,frame);
            out[0]=value[0];out[1]=value[1];out[2]=value[2];
        };
        v.m_tex_texel_float4_2d=[](float out[4],Base const *base,unsigned index,
            int const[2],int const[2],float) {
            auto *recorder=const_cast<Recorder *>(reinterpret_cast<Recorder const *>(base));
            out[0]=out[1]=out[2]=out[3]=recorder->value;
            recorder->lookups.push_back({index,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,true});
        };
        // A mesh may have any primvar, with any value.
        v.m_scene_data_isvalid=[](Base const*,mi::neuraylib::Shading_state_material*,unsigned){return true;};
        v.m_scene_data_lookup_float=[](Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,float d,bool){return d+Recorded(base);};
        v.m_scene_data_lookup_float2=[](float out[2],Base const* base,
            mi::neuraylib::Shading_state_material* state,unsigned id,float const d[2],bool uniform){
            if(state && Self(base)->isTexcoordSceneData(id)) {
                Vtable().m_scene_data_lookup_float2(out,base,state,id,d,uniform);return;}
            Offset<2>(out,base,d);};
        v.m_scene_data_lookup_float3=[](float out[3],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,float const d[3],bool){Offset<3>(out,base,d);};
        v.m_scene_data_lookup_float4=[](float out[4],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,float const d[4],bool){Offset<4>(out,base,d);};
        v.m_scene_data_lookup_color=v.m_scene_data_lookup_float3;
        v.m_scene_data_lookup_float4x4=[](float out[16],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,float const d[16],bool){Offset<16>(out,base,d);};
        v.m_scene_data_lookup_int=[](Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,int d,bool){return d+RecordedInteger(base);};
        v.m_scene_data_lookup_int2=[](int out[2],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[2],bool){Offset<2>(out,base,d);};
        v.m_scene_data_lookup_int3=[](int out[3],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[3],bool){Offset<3>(out,base,d);};
        v.m_scene_data_lookup_int4=[](int out[4],Base const* base,
            mi::neuraylib::Shading_state_material*,unsigned,int const d[4],bool){Offset<4>(out,base,d);};
        v.m_scene_data_lookup_deriv_float=[](
            mi::neuraylib::tct_deriv_float *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned,
            mi::neuraylib::tct_deriv_float const *d,bool){
            *out=*d;out->val+=Recorded(base);};
        v.m_scene_data_lookup_deriv_float2=[](
            mi::neuraylib::tct_deriv_arr_float_2 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs* state,unsigned id,
            mi::neuraylib::tct_deriv_arr_float_2 const *d,bool uniform){
            if(state && Self(base)->isTexcoordSceneData(id)) {
                Vtable().m_scene_data_lookup_deriv_float2(out,base,state,id,d,uniform);return;}
            *out=*d;Offset<2>(out->val,base,d->val);};
        v.m_scene_data_lookup_deriv_float3=[](
            mi::neuraylib::tct_deriv_arr_float_3 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned,
            mi::neuraylib::tct_deriv_arr_float_3 const *d,bool){
            *out=*d;Offset<3>(out->val,base,d->val);};
        v.m_scene_data_lookup_deriv_float4=[](
            mi::neuraylib::tct_deriv_arr_float_4 *out,Base const* base,
            mi::neuraylib::Shading_state_material_with_derivs*,unsigned,
            mi::neuraylib::tct_deriv_arr_float_4 const *d,bool){
            *out=*d;Offset<4>(out->val,base,d->val);};
        v.m_scene_data_lookup_deriv_color=v.m_scene_data_lookup_deriv_float3;
        return v;
    }();
    return table;
}

NativeTextureRuntime::Recorder NativeTextureRuntime::recorder() const
{
    Recorder result;
    result.vtable=&RecordingVtable();
    result.owner=this;
    return result;
}

NativeTextureRuntime::ThreadShading& NativeTextureRuntime::Thread()
{
    static thread_local ThreadShading shading;
    return shading;
}
} // namespace mdl

void prism::SetThreadTextureSizeLimit(int limit) { mdl::NativeTextureRuntime::Thread().textureSizeLimit = limit; }
int prism::ThreadTextureSizeLimit() { return mdl::NativeTextureRuntime::Thread().textureSizeLimit; }

void prism::SetDispersionWavelength(float micrometres)
{
    mdl::NativeTextureRuntime::Thread().dispersionWavelength = micrometres;
}
