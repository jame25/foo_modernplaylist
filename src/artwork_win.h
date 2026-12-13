#pragma once
#include "artwork.h"
#include "icon_shapes.h"
#include <cstdint>
#include <cstring>
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <shlwapi.h>

namespace modern_playlist {
template<typename Abort>
inline std::wstring resolve_image_pattern(const std::wstring& pattern,Abort& abort) {
    if(pattern.find_first_of(L"*?")==std::wstring::npos) return pattern;
    const auto slash=pattern.find_last_of(L"/\\");
    // Wildcards apply only to the filename, never recursively to directories.
    if(slash!=std::wstring::npos && pattern.substr(0,slash).find_first_of(L"*?")!=std::wstring::npos) return {};
    WIN32_FIND_DATAW data{}; HANDLE handle=FindFirstFileW(pattern.c_str(),&data);
    if(handle==INVALID_HANDLE_VALUE) return {};
    struct find_scope { HANDLE handle; ~find_scope(){FindClose(handle);} } scope{handle};
    std::wstring chosen;
    do { abort.check(); if(!(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) && (chosen.empty() || _wcsicmp(data.cFileName,chosen.c_str())<0)) chosen=data.cFileName; } while(FindNextFileW(handle,&data));
    return chosen.empty()?chosen:(slash==std::wstring::npos?L"":pattern.substr(0,slash+1))+chosen;
}
template<typename Abort>
inline std::shared_ptr<cover_pixels> decode_artwork(IStream* stream,const std::wstring& path,unsigned maximum,Abort& abort) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory; ComPtr<IWICBitmapDecoder> decoder; ComPtr<IWICBitmapFrameDecode> frame;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(factory.GetAddressOf())))) return {};
    HRESULT result=E_FAIL;
    if(stream) result=factory->CreateDecoderFromStream(stream,nullptr,WICDecodeMetadataCacheOnLoad,decoder.GetAddressOf());
    else {
        const auto file=resolve_image_pattern(path,abort); if(file.empty()) return {};
        result=factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,decoder.GetAddressOf());
    }
    abort.check();
    if(FAILED(result) || FAILED(decoder->GetFrame(0,frame.GetAddressOf()))) return {};
    UINT orig_width=0,orig_height=0;
    if(FAILED(frame->GetSize(&orig_width,&orig_height)) || !orig_width || !orig_height || uint64_t(orig_width)*orig_height>100000000) return {};
    const double ratio=std::min(1.0,double(maximum)/std::max(orig_width,orig_height));
    const UINT width=std::max(1U,UINT(orig_width*ratio)), height=std::max(1U,UINT(orig_height*ratio));
    // Convert to premultiplied 32bpp BGRA before scaling so transparent PNGs
    // (including paletted tRNS and straight-alpha edges) keep clean alpha without halos.
    ComPtr<IWICFormatConverter> converter;
    if(FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
       FAILED(converter->Initialize(frame.Get(),GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))) return {};
    ComPtr<IWICBitmapSource> source=converter;
    if(width!=orig_width || height!=orig_height) {
        ComPtr<IWICBitmapScaler> scaler;
        if(FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf())) ||
           FAILED(scaler->Initialize(converter.Get(),width,height,WICBitmapInterpolationModeFant))) return {};
        source=scaler;
    }
    auto pixels=std::make_shared<cover_pixels>(); pixels->width=width; pixels->height=height; pixels->bgra.resize(size_t(width)*height*4);
    if(FAILED(source->CopyPixels(nullptr,width*4,static_cast<UINT>(pixels->bgra.size()),pixels->bgra.data()))) return {};
    abort.check(); return pixels;
}
inline BITMAPINFO artwork_bitmap_info(const cover_pixels& p) {
    BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth=p.width; info.bmiHeader.biHeight=-int(p.height);
    info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB; return info;
}
// Ask the immediate parent to erase its background into a panel-sized memory DC.
// Move the window origin into parent client coordinates; never paint children or
// read screen pixels (which would include this panel or unrelated windows).
inline bool capture_parent_background(HWND window,cover_pixels& pixels) {
    const auto parent=GetParent(window);
    if(!parent || !pixels.width || !pixels.height) return false;
    HDC dc=GetDC(window);
    if(!dc) return false;
    HDC memory=CreateCompatibleDC(dc); void* bits=nullptr;
    auto info=artwork_bitmap_info(pixels);
    HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    bool captured=false;
    if(memory && bitmap && bits) {
        const auto old=SelectObject(memory,bitmap);
        memcpy(bits,pixels.bgra.data(),pixels.bgra.size());
        const int saved=SaveDC(memory);
        if(saved) {
            POINT origin{}; MapWindowPoints(window,parent,&origin,1);
            OffsetWindowOrgEx(memory,origin.x,origin.y,nullptr);
            SendMessageW(parent,WM_ERASEBKGND,reinterpret_cast<WPARAM>(memory),0);
            RestoreDC(memory,saved);
            GdiFlush(); // Finish GDI writes before reading the DIB's pixels.
            memcpy(pixels.bgra.data(),bits,pixels.bgra.size());
            // GDI background painters need not write the alpha byte.
            for(size_t i=3;i<pixels.bgra.size();i+=4) pixels.bgra[i]=255;
            captured=true;
        }
        SelectObject(memory,old);
    }
    if(memory) DeleteDC(memory);
    if(bitmap) DeleteObject(bitmap);
    ReleaseDC(window,dc);
    return captured;
}
// Geometry that decides which parent pixels a capture sees: the window and its
// parent in root client coordinates, and the root client size.
inline std::array<RECT,3> parent_background_key(HWND window) {
    std::array<RECT,3> key{};
    const auto parent=GetParent(window), root=GetAncestor(window,GA_ROOT);
    GetClientRect(window,&key[0]); MapWindowPoints(window,root,reinterpret_cast<POINT*>(&key[0]),2);
    if(parent) { GetClientRect(parent,&key[1]); MapWindowPoints(parent,root,reinterpret_cast<POINT*>(&key[1]),2); }
    if(root) GetClientRect(root,&key[2]);
    return key;
}
inline bool same_parent_background(const std::array<RECT,3>& a,const std::array<RECT,3>& b) {
    return std::equal(a.begin(),a.end(),b.begin(),[](const RECT& x,const RECT& y) { return EqualRect(&x,&y)!=FALSE; });
}
// Opaque composed backgrounds can be copied without a temporary DIB/DC.
inline void draw_surface_gdi(HDC dc,const cover_pixels& pixels,int x,int y) {
    auto info=artwork_bitmap_info(pixels);
    SetDIBitsToDevice(dc,x,y,pixels.width,pixels.height,0,0,0,pixels.height,pixels.bgra.data(),&info,DIB_RGB_COLORS);
}
inline void draw_artwork_gdi(HDC dc,const cover_pixels& pixels,int x,int y,int w,int h,unsigned opacity=255) {
    auto info=artwork_bitmap_info(pixels); void* bits=nullptr;
    HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0); HDC memory=CreateCompatibleDC(dc);
    if(bitmap && memory && bits) {
        memcpy(bits,pixels.bgra.data(),pixels.bgra.size()); auto old=SelectObject(memory,bitmap);
        BLENDFUNCTION blend{AC_SRC_OVER,0,BYTE(std::min(255U,opacity)),AC_SRC_ALPHA};
        AlphaBlend(dc,x,y,w,h,memory,0,0,pixels.width,pixels.height,blend); SelectObject(memory,old);
    }
    if(memory) DeleteDC(memory); if(bitmap) DeleteObject(bitmap);
}
inline void tint_artwork_gdi(HDC dc,RECT r,COLORREF color,unsigned opacity) {
    cover_pixels pixel; pixel.width=pixel.height=1;
    pixel.bgra={GetBValue(color),GetGValue(color),GetRValue(color),255};
    draw_artwork_gdi(dc,pixel,r.left,r.top,r.right-r.left,r.bottom-r.top,opacity);
}
inline void fill_rounded_rect_gdi(HDC dc,RECT r,double radius,COLORREF color,unsigned opacity=255,
    bool has_border=false,COLORREF border_color=0,unsigned border_opacity=255,
    bool round_left=true,bool round_right=true) {
    const int w=r.right-r.left, h=r.bottom-r.top;
    if(w<=0 || h<=0) return;
    const auto pixels=rounded_rect_pixels(unsigned(w),unsigned(h),radius,color,opacity,has_border,border_color,border_opacity,round_left,round_right);
    draw_artwork_gdi(dc,*pixels,r.left,r.top,w,h);
}
// Render a top-level popup window (drag box or hover tooltip) with 4x4-antialiased
// rounded corners via UpdateLayeredWindow so corners stay smooth on Windows 10/11
// and respect per-window alpha without jagged region clipping.
template<class Paint>
inline bool update_rounded_layered_window(HWND wnd,int x,int y,int w,int h,bool move,double radius,
    COLORREF fill_color,bool has_border,COLORREF border_color,unsigned opacity,Paint&& paint_content) {
    if(!wnd || w<=0 || h<=0) return false;
    HDC screen=GetDC(nullptr);
    if(!screen) return false;
    HDC memory=CreateCompatibleDC(screen);
    BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=w; info.bmiHeader.biHeight=-h;
    info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
    void* bits=nullptr;
    HBITMAP bitmap=memory?CreateDIBSection(screen,&info,DIB_RGB_COLORS,&bits,nullptr,0):nullptr;
    bool ok=false;
    if(memory && bitmap && bits) {
        const auto old=SelectObject(memory,bitmap);
        const RECT bounds{0,0,w,h};
        const int saved=SaveDC(memory);
        SetDCBrushColor(memory,fill_color);
        FillRect(memory,&bounds,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        paint_content(memory,bounds);
        RestoreDC(memory,saved);
        GdiFlush();
        apply_rounded_popup_mask(static_cast<unsigned char*>(bits),unsigned(w),unsigned(h),radius,has_border,border_color);
        POINT dst{x,y}, src{0,0};
        SIZE sz{w,h};
        BLENDFUNCTION blend{AC_SRC_OVER,0,BYTE(std::min(255U,opacity)),AC_SRC_ALPHA};
        ok=UpdateLayeredWindow(wnd,screen,move?&dst:nullptr,&sz,memory,&src,0,&blend,ULW_ALPHA)!=FALSE;
        SelectObject(memory,old);
    }
    if(bitmap) DeleteObject(bitmap);
    if(memory) DeleteDC(memory);
    ReleaseDC(nullptr,screen);
    return ok;
}
inline void draw_smooth_chevron(HDC dc,int cx,int cy,int radius,double thickness,bool down,COLORREF color,bool horizontal=false) {
    const auto pixels=chevron_icon(radius,thickness,down,color,horizontal);
    draw_artwork_gdi(dc,*pixels,cx-int(pixels->width)/2,cy-int(pixels->height)/2,pixels->width,pixels->height);
}
// Use a DPI-scaled vector check and the legacy Wingdings 3 play triangles.
// Rasterizing once supplies the same premultiplied glyph to GDI and Direct2D;
// queue numbers use a separate compact bold font. kind: check, play, alternate.
inline std::shared_ptr<cover_pixels> raster_state_icon(unsigned kind,unsigned size,COLORREF color) {
    size=std::clamp(size,1U,256U); kind=std::min(kind,2U);
    if(kind==0) return state_check_icon(size,color);
    const wchar_t* face=L"Wingdings 3";
    const wchar_t glyphs[]={L'\u0050',L'\u0075',L'\u0077'};
    wchar_t glyph=glyphs[kind];
    cover_pixels canvas; canvas.width=canvas.height=size*4;
    auto info=artwork_bitmap_info(canvas); void* bits=nullptr;
    HDC dc=CreateCompatibleDC(nullptr);
    if(!dc) return {};
    HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    if(!bitmap || !bits) { if(bitmap) DeleteObject(bitmap); DeleteDC(dc); return {}; }
    const auto old_bitmap=SelectObject(dc,bitmap);
    auto make_font=[&](const wchar_t* name,BYTE charset) {
        return CreateFontW(-int(canvas.height),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,charset,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,name);
    };
    const auto old_font=GetCurrentObject(dc,OBJ_FONT);
    HFONT font=make_font(face,SYMBOL_CHARSET); if(font) SelectObject(dc,font);
    wchar_t actual[LF_FACESIZE]{}; GetTextFaceW(dc,LF_FACESIZE,actual);
    // Both triangles are centred on the solid triangle's ink, so blinking
    // never moves the indicator.
    wchar_t reference=glyphs[1];
    if(!font || _wcsicmp(actual,face)!=0) {
        SelectObject(dc,old_font); if(font) DeleteObject(font);
        font=make_font(L"Segoe UI Symbol",DEFAULT_CHARSET); SelectObject(dc,font);
        const wchar_t fallback[]={L'\u2713',L'\u25b6',L'\u25b7'}; glyph=fallback[kind];
        reference=fallback[1];
    }
    memset(bits,0,size_t(canvas.width)*canvas.height*4);
    SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(255,255,255));
    // Centre the reference glyph's ink, not the font's line box.
    WORD indices[2]{};
    auto lookup=[&](wchar_t offset) {
        const wchar_t pair[2]={wchar_t(glyph|offset),wchar_t(reference|offset)};
        return GetGlyphIndicesW(dc,pair,2,indices,GGI_MARK_NONEXISTING_GLYPHS)!=GDI_ERROR &&
            indices[0]!=0xffff && indices[1]!=0xffff;
    };
    GLYPHMETRICS metrics{}; TEXTMETRICW text{};
    const MAT2 identity{{0,1},{0,0},{0,0},{0,1}};
    // Symbol fonts may expose their glyphs only in the U+F0xx private range.
    const bool measured=(lookup(0) || (glyph<0x100 && reference<0x100 && lookup(0xf000))) && GetTextMetricsW(dc,&text) &&
        GetGlyphOutlineW(dc,indices[1],GGO_METRICS|GGO_GLYPH_INDEX,&metrics,0,nullptr,&identity)!=GDI_ERROR &&
        metrics.gmBlackBoxX && metrics.gmBlackBoxY;
    if(measured) {
        const int x=(int(canvas.width)-int(metrics.gmBlackBoxX))/2-metrics.gmptGlyphOrigin.x;
        const int y=(int(canvas.height)-int(metrics.gmBlackBoxY))/2-(text.tmAscent-metrics.gmptGlyphOrigin.y);
        ExtTextOutW(dc,x,y,ETO_GLYPH_INDEX,nullptr,reinterpret_cast<LPCWSTR>(&indices[0]),1,nullptr);
    } else {
        RECT bounds{0,0,LONG(canvas.width),LONG(canvas.height)};
        DrawTextW(dc,&glyph,1,&bounds,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
    }
    GdiFlush();
    auto pixels=std::make_shared<cover_pixels>(); pixels->width=pixels->height=size;
    pixels->bgra.resize(size_t(size)*size*4); const auto* mask=static_cast<const unsigned char*>(bits);
    for(unsigned y=0;y<size;++y) for(unsigned x=0;x<size;++x) {
        unsigned alpha=0;
        for(unsigned dy=0;dy<4;++dy) for(unsigned dx=0;dx<4;++dx)
            alpha+=mask[(size_t(y*4+dy)*canvas.width+x*4+dx)*4];
        alpha/=16; const size_t i=(size_t(y)*size+x)*4;
        pixels->bgra[i]=static_cast<unsigned char>(GetBValue(color)*alpha/255);
        pixels->bgra[i+1]=static_cast<unsigned char>(GetGValue(color)*alpha/255);
        pixels->bgra[i+2]=static_cast<unsigned char>(GetRValue(color)*alpha/255);
        pixels->bgra[i+3]=static_cast<unsigned char>(alpha);
    }
    SelectObject(dc,old_font); if(font) DeleteObject(font);
    SelectObject(dc,old_bitmap); DeleteObject(bitmap); DeleteDC(dc);
    return pixels;
}
inline std::wstring disk_cover_subdir(const std::wstring& cache_dir,const std::string& hex) {
    if(cache_dir.empty() || hex.empty()) return {};
    return cache_dir+L'\\'+wchar_t(hex[0]);
}
inline std::wstring disk_cover_file_path(const std::wstring& cache_dir,const std::string& cache_key) {
    if(cache_dir.empty() || cache_key.empty()) return {};
    const auto hex=disk_cover_hash_hex(cache_key);
    std::wstring path=disk_cover_subdir(cache_dir,hex);
    path.push_back(L'\\');
    for(char c:hex) path.push_back(wchar_t(c));
    path+=L".mpc";
    return path;
}
inline bool ensure_disk_cover_dir(const std::wstring& dir) {
    if(dir.empty()) return false;
    if(CreateDirectoryW(dir.c_str(),nullptr) || GetLastError()==ERROR_ALREADY_EXISTS) return true;
    const auto slash=dir.find_last_of(L"\\/");
    if(slash==std::wstring::npos || slash==0) return false;
    if(!ensure_disk_cover_dir(dir.substr(0,slash))) return false;
    return CreateDirectoryW(dir.c_str(),nullptr) || GetLastError()==ERROR_ALREADY_EXISTS;
}
inline bool read_disk_cover(const std::wstring& cache_dir,const std::string& cache_key,uint64_t expected_mtime,std::shared_ptr<cover_pixels>& out_pixels) {
    out_pixels.reset();
    if(cache_dir.empty() || !expected_mtime) return false;
    const auto path=disk_cover_file_path(cache_dir,cache_key);
    if(path.empty()) return false;
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    struct handle_scope { HANDLE h; ~handle_scope(){CloseHandle(h);} } scope{file};
    LARGE_INTEGER sz{};
    if(!GetFileSizeEx(file,&sz) || sz.QuadPart<LONGLONG(disk_cover_header_bytes) || sz.QuadPart>LONGLONG(disk_cover_header_bytes+512ULL*512*4))
        return false;
    std::vector<unsigned char> buf(size_t(sz.QuadPart));
    DWORD read=0;
    if(!ReadFile(file,buf.data(),DWORD(buf.size()),&read,nullptr) || read!=buf.size()) return false;
    return decode_disk_cover(buf.data(),buf.size(),expected_mtime,out_pixels);
}
inline bool write_disk_cover(const std::wstring& cache_dir,const std::string& cache_key,uint64_t mtime,const std::shared_ptr<cover_pixels>& pixels) {
    if(cache_dir.empty() || !mtime) return false;
    const auto hex=disk_cover_hash_hex(cache_key);
    const auto sub=disk_cover_subdir(cache_dir,hex);
    if(!ensure_disk_cover_dir(sub)) return false;
    std::wstring final_path=sub+L'\\';
    for(char c:hex) final_path.push_back(wchar_t(c));
    final_path+=L".mpc";
    const std::wstring temp_path=final_path+L".tmp."+std::to_wstring(GetCurrentThreadId());
    const auto data=encode_disk_cover(mtime,pixels.get());
    HANDLE file=CreateFileW(temp_path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    DWORD written=0;
    const BOOL ok=WriteFile(file,data.data(),DWORD(data.size()),&written,nullptr) && written==data.size();
    CloseHandle(file);
    if(!ok) { DeleteFileW(temp_path.c_str()); return false; }
    if(!MoveFileExW(temp_path.c_str(),final_path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp_path.c_str());
        return false;
    }
    return true;
}
template<typename Abort>
inline void prune_disk_cover_cache(const std::wstring& cache_dir,Abort& abort,uint64_t byte_limit=disk_cover_byte_limit,size_t file_limit=disk_cover_file_limit) {
    if(cache_dir.empty()) return;
    struct entry { std::wstring path; uint64_t bytes; uint64_t written; };
    std::vector<entry> files;
    uint64_t total_bytes=0;
    static constexpr wchar_t buckets[]=L"0123456789abcdef";
    for(size_t b=0;b<16;++b) {
        if(abort.is_aborting()) return;
        const std::wstring sub=cache_dir+L'\\'+buckets[b];
        WIN32_FIND_DATAW fd{};
        HANDLE find=FindFirstFileW((sub+L"\\*.mpc").c_str(),&fd);
        if(find==INVALID_HANDLE_VALUE) continue;
        struct find_scope { HANDLE h; ~find_scope(){FindClose(h);} } scope{find};
        do {
            if(abort.is_aborting()) return;
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) continue;
            const uint64_t sz=(uint64_t(fd.nFileSizeHigh)<<32)|fd.nFileSizeLow;
            const uint64_t wt=(uint64_t(fd.ftLastWriteTime.dwHighDateTime)<<32)|fd.ftLastWriteTime.dwLowDateTime;
            total_bytes+=sz;
            files.push_back({sub+L'\\'+fd.cFileName,sz,wt});
        } while(FindNextFileW(find,&fd));
    }
    if(total_bytes<=byte_limit && files.size()<=file_limit) return;
    std::sort(files.begin(),files.end(),[](const entry& a,const entry& b) { return a.written<b.written; });
    const uint64_t target_bytes=byte_limit*4/5;
    const size_t target_files=file_limit*4/5;
    size_t remaining=files.size();
    for(const auto& f:files) {
        if(abort.is_aborting()) return;
        if(total_bytes<=target_bytes && remaining<=target_files) break;
        if(DeleteFileW(f.path.c_str())) {
            total_bytes=total_bytes>f.bytes?total_bytes-f.bytes:0;
            --remaining;
        }
    }
}
template<typename Abort>
inline void remove_disk_cache_dir(const std::wstring& dir,Abort& abort) {
    if(dir.empty()) return;
    WIN32_FIND_DATAW fd{};
    HANDLE find=FindFirstFileW((dir+L"\\*").c_str(),&fd);
    if(find!=INVALID_HANDLE_VALUE) {
        struct find_scope { HANDLE h; ~find_scope(){FindClose(h);} } scope{find};
        do {
            if(abort.is_aborting()) return;
            if(wcscmp(fd.cFileName,L".")==0 || wcscmp(fd.cFileName,L"..")==0) continue;
            const std::wstring child=dir+L'\\'+fd.cFileName;
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) remove_disk_cache_dir(child,abort);
            else DeleteFileW(child.c_str());
        } while(FindNextFileW(find,&fd));
    }
    RemoveDirectoryW(dir.c_str());
}

}
