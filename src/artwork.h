#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace modern_playlist {
struct cover_pixels { unsigned width=0, height=0; std::vector<unsigned char> bgra; };
// Keep visited thumbnails across scrolling and playlist switches. Identical
// decoded album images share storage, while lookup keys still identify tracks.
class artwork_cache {
    struct entry {
        std::shared_ptr<cover_pixels> pixels;
        uint64_t hash;
        std::list<std::string>::iterator recent;
    };
    std::map<std::string,entry> entries_;
    std::list<std::string> recent_;
    std::map<uint64_t,std::vector<std::weak_ptr<cover_pixels>>> images_;
    std::map<const cover_pixels*,size_t> references_;
    std::set<std::string> stale_;
    size_t bytes_=0, byte_limit_, entry_limit_;
public:
    explicit artwork_cache(size_t byte_limit=256U*1024*1024,size_t entry_limit=32768)
        : byte_limit_(byte_limit),entry_limit_(entry_limit) {}
    size_t size() const { return entries_.size(); }
    size_t bytes() const { return bytes_; }
    bool lookup(const std::string& key,std::shared_ptr<cover_pixels>& pixels) {
        const auto found=entries_.find(key);
        if(found==entries_.end()) return false;
        recent_.splice(recent_.begin(),recent_,found->second.recent);
        pixels=found->second.pixels; return true; // Null is a cached failed lookup.
    }
    void erase(const std::string& key) {
        const auto found=entries_.find(key); if(found==entries_.end()) return;
        const auto& e=found->second;
        if(e.pixels && --references_.at(e.pixels.get())==0) {
            bytes_-=e.pixels->bgra.size(); references_.erase(e.pixels.get());
            auto pool=images_.find(e.hash);
            auto& candidates=pool->second;
            candidates.erase(std::remove_if(candidates.begin(),candidates.end(),[&](const auto& weak) {
                auto p=weak.lock(); return !p || p==e.pixels;
            }),candidates.end());
            if(candidates.empty()) images_.erase(pool);
        }
        stale_.erase(key); // Before recent_.erase: key may refer to recent_.back().
        recent_.erase(e.recent); entries_.erase(found);
    }
    // Tag edits may replace embedded art, but most (ratings, play counts) do
    // not. Keep drawing the cached image until its reload completes.
    void mark_stale(const std::string& key) { if(entries_.count(key)) stale_.insert(key); }
    bool stale(const std::string& key) const { return stale_.count(key)!=0; }
    void store(const std::string& key,std::shared_ptr<cover_pixels> pixels) {
        erase(key);
        uint64_t hash=14695981039346656037ULL;
        if(pixels) {
            for(auto byte:pixels->bgra) { hash^=byte; hash*=1099511628211ULL; }
            auto& candidates=images_[hash];
            for(const auto& weak:candidates) if(auto other=weak.lock()) {
                if(other->width==pixels->width && other->height==pixels->height && other->bgra==pixels->bgra) {
                    pixels=std::move(other); break;
                }
            }
            if(++references_[pixels.get()]==1) { bytes_+=pixels->bgra.size(); candidates.push_back(pixels); }
        }
        recent_.push_front(key); entries_.emplace(key,entry{std::move(pixels),hash,recent_.begin()});
        while(!recent_.empty() && (bytes_>byte_limit_ || entries_.size()>entry_limit_)) erase(recent_.back());
    }
    void clear() { entries_.clear(); recent_.clear(); images_.clear(); references_.clear(); stale_.clear(); bytes_=0; }
};
// Quantize requested cover draw sizes into three buckets (64, 128, 256) so
// compact ungrouped row thumbnails use 16x less RAM/disk than 256px covers
// while column resizes do not thrash the cache.
inline unsigned cover_cache_bucket(unsigned requested_px) noexcept {
    if(requested_px==0 || requested_px>128U) return 256U;
    if(requested_px>64U) return 128U;
    return 64U;
}
inline constexpr uint32_t disk_cover_magic=0x3143504DU; // "MPC1"
inline constexpr size_t disk_cover_header_bytes=24;
inline constexpr uint64_t disk_cover_byte_limit=256ULL*1024*1024;
inline constexpr size_t disk_cover_file_limit=32768;
// Two independent 64-bit FNV-1a hashes (32 hex chars) for collision-free disk cache filenames.
inline std::string disk_cover_hash_hex(const std::string& key) {
    uint64_t h1=14695981039346656037ULL, h2=0x9e3779b97f4a7c15ULL;
    for(unsigned char c:key) {
        h1^=c; h1*=1099511628211ULL;
        h2^=uint64_t(c)+0x9e3779b97f4a7c15ULL+(h2<<6)+(h2>>2);
        h2*=1099511628211ULL;
    }
    static constexpr char hex[]="0123456789abcdef";
    std::string out(32,'0');
    for(int i=0;i<16;++i) {
        out[size_t(i)]=hex[(h1>>(60-4*i))&0xFU];
        out[size_t(16+i)]=hex[(h2>>(60-4*i))&0xFU];
    }
    return out;
}
inline std::vector<unsigned char> encode_disk_cover(uint64_t mtime,const cover_pixels* pixels) {
    const uint32_t width=pixels?pixels->width:0, height=pixels?pixels->height:0;
    const uint32_t flags=(pixels && width>0 && height>0 && pixels->bgra.size()==size_t(width)*height*4)?1U:0U;
    const size_t payload=flags?pixels->bgra.size():0;
    std::vector<unsigned char> out(disk_cover_header_bytes+payload);
    auto put32=[&](size_t off,uint32_t v) {
        out[off]=static_cast<unsigned char>(v&0xFFU);
        out[off+1]=static_cast<unsigned char>((v>>8)&0xFFU);
        out[off+2]=static_cast<unsigned char>((v>>16)&0xFFU);
        out[off+3]=static_cast<unsigned char>((v>>24)&0xFFU);
    };
    auto put64=[&](size_t off,uint64_t v) {
        put32(off,uint32_t(v&0xFFFFFFFFULL));
        put32(off+4,uint32_t((v>>32)&0xFFFFFFFFULL));
    };
    put32(0,disk_cover_magic);
    put32(4,flags?width:0U);
    put32(8,flags?height:0U);
    put32(12,flags);
    put64(16,mtime);
    if(payload) std::copy(pixels->bgra.begin(),pixels->bgra.end(),out.begin()+disk_cover_header_bytes);
    return out;
}
inline bool decode_disk_cover(const unsigned char* data,size_t size,uint64_t expected_mtime,std::shared_ptr<cover_pixels>& out_pixels) {
    out_pixels.reset();
    if(!data || size<disk_cover_header_bytes) return false;
    auto get32=[&](size_t off) -> uint32_t {
        return uint32_t(data[off])|(uint32_t(data[off+1])<<8)|(uint32_t(data[off+2])<<16)|(uint32_t(data[off+3])<<24);
    };
    auto get64=[&](size_t off) -> uint64_t {
        return uint64_t(get32(off))|(uint64_t(get32(off+4))<<32);
    };
    if(get32(0)!=disk_cover_magic) return false;
    const uint32_t width=get32(4), height=get32(8), flags=get32(12);
    const uint64_t mtime=get64(16);
    if(mtime!=expected_mtime) return false;
    if(flags==0U) return size==disk_cover_header_bytes;
    if(flags!=1U || width==0 || height==0 || width>512U || height>512U) return false;
    const size_t expected_payload=size_t(width)*size_t(height)*4;
    if(size!=disk_cover_header_bytes+expected_payload) return false;
    auto pixels=std::make_shared<cover_pixels>();
    pixels->width=width; pixels->height=height;
    pixels->bgra.assign(data+disk_cover_header_bytes,data+size);
    out_pixels=std::move(pixels);
    return true;
}
struct artwork_settings {
    bool aspect=true, artist=false, enabled=false, use_stub=false;
    unsigned margin=4, source=2, opacity=255, blur=0, mode=1, region=0, dimming=192;
    // Stable source IDs: custom (1), front cover (2), pseudo transparency (3), artist (4).
    // Enabled is independent of source; legacy Off (0) migrates to disabled front cover.
    // Background modes retain their saved IDs: center crop (1), top crop (4).
    // region: whole panel / playlist (including status); artist is a legacy flag.
    std::string path;
};
inline bool valid_artwork(const artwork_settings& s) {
    return s.margin<=24 && s.source>=1 && s.source<=4 && s.opacity<=255 && s.blur<=32 &&
        (s.mode==1 || s.mode==4) && s.region<=1 && s.dimming<=255 && s.path.size()<=16384;
}
// Expand a leading '~' (~, ~\..., ~/...) to foobar2000's profile directory so
// custom wallpaper paths such as ~\default.jpg work without machine-specific paths.
inline std::wstring expand_profile_path(const std::wstring& path,std::wstring profile_dir) {
    if(profile_dir.empty() || path.empty() || path[0]!=L'~') return path;
    if(path.size()>1 && path[1]!=L'\\' && path[1]!=L'/') return path;
    while(!profile_dir.empty() && (profile_dir.back()==L'\\' || profile_dir.back()==L'/')) profile_dir.pop_back();
    if(profile_dir.empty()) return path;
    if(path.size()==1) return profile_dir;
    std::wstring suffix=path.substr(2);
    const bool backslash=profile_dir.find(L'\\')!=std::wstring::npos ||
        (profile_dir.size()>=2 && profile_dir[1]==L':');
    if(backslash) std::replace(suffix.begin(),suffix.end(),L'/',L'\\');
    return profile_dir+L'\\'+suffix;
}
struct image_rect { double x=0,y=0,w=0,h=0; };
inline image_rect image_placement(unsigned width,unsigned height,double w,double h,unsigned mode) {
    if(!width || !height || w<=0 || h<=0) return {};
    double scale=1;
    // Modes 0/2/3 remain available to thumbnail and surface composition callers.
    // Both crop modes preserve proportions, including square covers. Top Crop
    // centers horizontal overflow and removes 1/4 of vertical overflow at the top.
    if(mode==0) return {0,0,w,h};
    if(mode==1 || mode==4) scale=std::max(w/width,h/height);
    if(mode==2) scale=std::min(w/width,h/height);
    return {(w-width*scale)/2,(h-height*scale)/(mode==4?4:2),width*scale,height*scale};
}
// Separable, clamped-edge box blur: O(pixels), independent of radius.
inline void box_blur(cover_pixels& image,unsigned radius) {
    if(!radius || !image.width || !image.height) return;
    radius=std::min(32U,radius);
    auto pass=[&](bool vertical) {
        auto input=image.bgra;
        const unsigned length=vertical?image.height:image.width, lines=vertical?image.width:image.height;
        auto at=[&](unsigned line,int pos,unsigned c) {
            const unsigned p=unsigned(std::clamp(pos,0,int(length)-1));
            return (vertical?size_t(p)*image.width+line:size_t(line)*image.width+p)*4+c;
        };
        for(unsigned line=0;line<lines;++line) for(unsigned c=0;c<4;++c) {
            unsigned sum=0;
            for(int k=-int(radius);k<=int(radius);++k) sum+=input[at(line,k,c)];
            for(unsigned p=0;p<length;++p) {
                image.bgra[at(line,int(p),c)]=static_cast<unsigned char>(sum/(2*radius+1));
                sum-=input[at(line,int(p)-int(radius),c)];
                sum+=input[at(line,int(p)+int(radius)+1,c)];
            }
        }
    };
    pass(false); pass(true);
}
// Composite premultiplied artwork over an opaque BGRA surface.
inline void composite_image(cover_pixels& dest,const cover_pixels& source,unsigned opacity,unsigned mode) {
    const auto r=image_placement(source.width,source.height,dest.width,dest.height,mode);
    if(r.w<=0 || r.h<=0) return;
    opacity=std::min(255U,opacity);
    for(unsigned y=0;y<dest.height;++y) for(unsigned x=0;x<dest.width;++x) {
        if(x<r.x || y<r.y || x>=r.x+r.w || y>=r.y+r.h) continue;
        const unsigned sx=std::min(source.width-1,unsigned((x-r.x)*source.width/r.w));
        const unsigned sy=std::min(source.height-1,unsigned((y-r.y)*source.height/r.h));
        const size_t s=(size_t(sy)*source.width+sx)*4,d=(size_t(y)*dest.width+x)*4;
        const unsigned a=source.bgra[s+3]*opacity/255;
        for(unsigned c=0;c<3;++c) dest.bgra[d+c]=static_cast<unsigned char>(std::min(255U,source.bgra[s+c]*opacity/255+dest.bgra[d+c]*(255-a)/255));
        dest.bgra[d+3]=255;
    }
}
struct default_cover_style {
    unsigned size=0, outer_diameter=0, inner_diameter=0;
    uint32_t base=0, ring=0, figure=0; // Opaque RGB channels in COLORREF order (0x00BBGGRR).
};
inline default_cover_style make_default_cover_style(unsigned size,uint32_t background,uint32_t text) {
    const auto blend=[&](unsigned amount) {
        uint32_t result=0;
        for(unsigned shift:{0U,8U,16U}) {
            const auto bg=(background>>shift)&255, fg=(text>>shift)&255;
            result|=((bg*(255-amount)+fg*amount+127)/255)<<shift;
        }
        return result;
    };
    // Alternating rows already blend toward text by 4% (about 10/255).
    // Keep the square another step above that fill, with a distinct ring. The
    // Artist Art figure is smaller and more detailed, so it takes a stronger step.
    return {size,unsigned(std::round(size*.6)),unsigned(std::round(size*.2)),blend(20),blend(30),blend(60)};
}
// GDI has no antialiased ellipse fill. Sample the same three opaque layers at
// the final pixel size; only circle edges receive coverage, never the square.
inline std::shared_ptr<cover_pixels> raster_default_cover(const default_cover_style& style) {
    auto p=std::make_shared<cover_pixels>(); p->width=p->height=style.size;
    p->bgra.resize(size_t(style.size)*style.size*4);
    const double center=style.size/2.0, outer=style.outer_diameter/2.0, inner=style.inner_diameter/2.0;
    for(unsigned y=0;y<style.size;++y) for(unsigned x=0;x<style.size;++x) {
        unsigned ring_samples=0;
        for(unsigned sy=0;sy<4;++sy) for(unsigned sx=0;sx<4;++sx) {
            const double dx=x+(sx+.5)/4-center, dy=y+(sy+.5)/4-center;
            const double distance=dx*dx+dy*dy;
            if(distance<outer*outer && distance>=inner*inner) ++ring_samples;
        }
        const size_t i=(size_t(y)*style.size+x)*4;
        for(unsigned c=0;c<3;++c) {
            const unsigned shift=(2-c)*8, base=(style.base>>shift)&255, ring=(style.ring>>shift)&255;
            p->bgra[i+c]=static_cast<unsigned char>((base*(16-ring_samples)+ring*ring_samples+8)/16);
        }
        p->bgra[i+3]=255;
    }
    return p;
}
// The Artist Art silhouette on the missing-cover square. Both colors blend the
// row background toward the text color, so it follows the theme like the disc
// placeholder. 4x coverage at the final thumbnail size keeps small row icons'
// head/shoulder contours antialiased.
inline std::shared_ptr<cover_pixels> artist_art_placeholder(const default_cover_style& style) {
    const unsigned size=std::clamp(style.size,1U,4096U);
    auto p=std::make_shared<cover_pixels>(); p->width=p->height=size; p->bgra.resize(size_t(size)*size*4);
    for(unsigned y=0;y<size;++y) for(unsigned x=0;x<size;++x) {
        unsigned coverage=0;
        for(unsigned sy=0;sy<4;++sy) for(unsigned sx=0;sx<4;++sx) {
            const double dx=(x+(sx+.5)/4)*64/size-32,dy=(y+(sy+.5)/4)*64/size-32;
            const bool head=dx*dx+(dy+9)*(dy+9)<=64;
            const bool shoulders=dx*dx+(dy-17)*(dy-17)<=225 && std::abs(dy-10)<=7;
            if(head || shoulders) ++coverage;
        }
        const size_t i=(size_t(y)*size+x)*4;
        for(unsigned c=0;c<3;++c) {
            const unsigned shift=(2-c)*8, base=(style.base>>shift)&255, figure=(style.figure>>shift)&255;
            p->bgra[i+c]=static_cast<unsigned char>((base*(16-coverage)+figure*coverage+8)/16);
        }
        p->bgra[i+3]=255;
    }
    return p;
}
// The same placeholders as translucent, premultiplied overlays of the text
// color, drawn over whatever is beneath: an alternate, selected or playing
// row, a group header, or a background image. Each pixel blends toward the text
// by the amount the opaque designs above blend the panel background (20/255
// for the square, 30/255 for the ring, 60/255 for the silhouette), so over
// that background they look the same, and over a selected row they follow it.
inline void overlay_pixel(cover_pixels& p,size_t i,uint32_t text,unsigned alpha) {
    for(unsigned c=0;c<3;++c) p.bgra[i+c]=static_cast<unsigned char>((((text>>((2-c)*8))&255)*alpha+127)/255);
    p.bgra[i+3]=static_cast<unsigned char>(alpha);
}
inline std::shared_ptr<cover_pixels> default_cover_overlay(unsigned size,uint32_t text) {
    size=std::clamp(size,1U,4096U);
    const auto style=make_default_cover_style(size,0,0);
    auto p=std::make_shared<cover_pixels>(); p->width=p->height=size; p->bgra.resize(size_t(size)*size*4);
    const double center=size/2.0, outer=style.outer_diameter/2.0, inner=style.inner_diameter/2.0;
    for(unsigned y=0;y<size;++y) for(unsigned x=0;x<size;++x) {
        unsigned ring=0;
        for(unsigned sy=0;sy<4;++sy) for(unsigned sx=0;sx<4;++sx) {
            const double dx=x+(sx+.5)/4-center, dy=y+(sy+.5)/4-center, distance=dx*dx+dy*dy;
            if(distance<outer*outer && distance>=inner*inner) ++ring;
        }
        overlay_pixel(*p,(size_t(y)*size+x)*4,text,(20*(16-ring)+30*ring+8)/16);
    }
    return p;
}
inline std::shared_ptr<cover_pixels> artist_art_overlay(unsigned size,uint32_t text) {
    size=std::clamp(size,1U,4096U);
    auto p=std::make_shared<cover_pixels>(); p->width=p->height=size; p->bgra.resize(size_t(size)*size*4);
    for(unsigned y=0;y<size;++y) for(unsigned x=0;x<size;++x) {
        unsigned coverage=0;
        for(unsigned sy=0;sy<4;++sy) for(unsigned sx=0;sx<4;++sx) {
            const double dx=(x+(sx+.5)/4)*64/size-32,dy=(y+(sy+.5)/4)*64/size-32;
            const bool head=dx*dx+(dy+9)*(dy+9)<=64;
            const bool shoulders=dx*dx+(dy-17)*(dy-17)<=225 && std::abs(dy-10)<=7;
            if(head || shoulders) ++coverage;
        }
        overlay_pixel(*p,(size_t(y)*size+x)*4,text,(20*(16-coverage)+60*coverage+8)/16);
    }
    return p;
}
// In ungrouped mode with compact rows (< 60 logical px), downscaled album covers
// benefit from area-averaged soft filtering rather than sharp bilinear sampling,
// which turns fine details and small cover text into aliased noise.
inline bool should_soften_small_cover(bool grouped,int logical_row_height) noexcept {
    return !grouped && logical_row_height>0 && logical_row_height<60;
}
inline double cover_corner_radius(double w,double h,unsigned dpi) noexcept {
    const double s=std::max(1.0,double(dpi))/96.0;
    const double side=std::min(w,h);
    if(side<=0.0) return 0.0;
    return std::min(side*0.25,std::clamp(side*0.10,3.0*s,6.0*s));
}
// Separable wide-tent area downsampler in premultiplied BGRA. Using a 1.25x
// triangle radius eliminates downscale aliasing and gently softens high-frequency
// edge noise without negative ringing lobes, keeping premultiplied alpha valid.
inline std::shared_ptr<cover_pixels> resample_soft_cover(const cover_pixels& src,unsigned dst_w,unsigned dst_h) {
    if(!src.width || !src.height || !dst_w || !dst_h || src.bgra.size()<size_t(src.width)*src.height*4) return {};
    dst_w=std::clamp(dst_w,1U,4096U); dst_h=std::clamp(dst_h,1U,4096U);
    std::vector<float> temp(size_t(dst_w)*src.height*4,0.0f);
    const double scale_x=double(src.width)/double(dst_w);
    const double rad_x=std::max(1.0,scale_x)*1.25;
    for(unsigned dx=0;dx<dst_w;++dx) {
        const double center=(dx+0.5)*scale_x-0.5;
        const int first=std::max(0,int(std::floor(center-rad_x)));
        const int last=std::min(int(src.width)-1,int(std::ceil(center+rad_x)));
        double wsum=0.0;
        for(int sx=first;sx<=last;++sx) {
            const double w=std::max(0.0,1.0-std::abs(sx-center)/rad_x);
            wsum+=w;
        }
        const float inv=wsum>0.0?float(1.0/wsum):1.0f;
        for(unsigned y=0;y<src.height;++y) {
            float b=0,g=0,r=0,a=0;
            for(int sx=first;sx<=last;++sx) {
                const float w=float(std::max(0.0,1.0-std::abs(sx-center)/rad_x))*inv;
                const size_t si=(size_t(y)*src.width+unsigned(sx))*4;
                b+=src.bgra[si]*w; g+=src.bgra[si+1]*w; r+=src.bgra[si+2]*w; a+=src.bgra[si+3]*w;
            }
            const size_t ti=(size_t(y)*dst_w+dx)*4;
            temp[ti]=b; temp[ti+1]=g; temp[ti+2]=r; temp[ti+3]=a;
        }
    }
    auto out=std::make_shared<cover_pixels>();
    out->width=dst_w; out->height=dst_h;
    out->bgra.resize(size_t(dst_w)*dst_h*4);
    const double scale_y=double(src.height)/double(dst_h);
    const double rad_y=std::max(1.0,scale_y)*1.25;
    for(unsigned dy=0;dy<dst_h;++dy) {
        const double center=(dy+0.5)*scale_y-0.5;
        const int first=std::max(0,int(std::floor(center-rad_y)));
        const int last=std::min(int(src.height)-1,int(std::ceil(center+rad_y)));
        double wsum=0.0;
        for(int sy=first;sy<=last;++sy) {
            const double w=std::max(0.0,1.0-std::abs(sy-center)/rad_y);
            wsum+=w;
        }
        const float inv=wsum>0.0?float(1.0/wsum):1.0f;
        for(unsigned dx=0;dx<dst_w;++dx) {
            float b=0,g=0,r=0,a=0;
            for(int sy=first;sy<=last;++sy) {
                const float w=float(std::max(0.0,1.0-std::abs(sy-center)/rad_y))*inv;
                const size_t ti=(size_t(sy)*dst_w+dx)*4;
                b+=temp[ti]*w; g+=temp[ti+1]*w; r+=temp[ti+2]*w; a+=temp[ti+3]*w;
            }
            const size_t di=(size_t(dy)*dst_w+dx)*4;
            const unsigned ua=unsigned(std::clamp(int(std::lround(a)),0,255));
            out->bgra[di]=static_cast<unsigned char>(std::clamp(int(std::lround(b)),0,int(ua)));
            out->bgra[di+1]=static_cast<unsigned char>(std::clamp(int(std::lround(g)),0,int(ua)));
            out->bgra[di+2]=static_cast<unsigned char>(std::clamp(int(std::lround(r)),0,int(ua)));
            out->bgra[di+3]=static_cast<unsigned char>(ua);
        }
    }
    return out;
}
}
