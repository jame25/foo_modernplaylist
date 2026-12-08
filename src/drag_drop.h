#pragma once
#include "icon_shapes.h"
#include <windows.h>
#include <ole2.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace modern_playlist {
// OLE owns references during its nested message loop. Disconnect callbacks before
// revoking windows so neither late DragLeave nor a cancelled source touches a view.
class track_drop_target final : public IDropTarget {
    LONG refs_=1;
    Microsoft::WRL::ComPtr<IDataObject> data_;
    DWORD allowed_=0, keys_=0;
    POINTL point_{};
public:
    using handler=std::function<DWORD(IDataObject*,DWORD,POINTL,DWORD,bool)>;
    handler receive;
    std::function<void()> leave;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(id!=IID_IUnknown && id!=IID_IDropTarget) return E_NOINTERFACE;
        *out=static_cast<IDropTarget*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { const auto n=InterlockedDecrement(&refs_); if(!n) delete this; return n; }
    DWORD update(bool drop=false) noexcept {
        try {
            // A callback can destroy the panel and disconnect this object.
            auto callback=receive;
            auto data=data_;
            if(data && callback) return callback(data.Get(),keys_,point_,allowed_,drop);
        } catch(...) {}
        return DROPEFFECT_NONE;
    }
    void tick() { if(data_) { POINT p{}; GetCursorPos(&p); point_={p.x,p.y}; update(); } }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data,DWORD keys,POINTL point,DWORD* effect) override {
        if(!effect) return E_POINTER;
        data_=data; allowed_=*effect; keys_=keys; point_=point; *effect=update(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys,POINTL point,DWORD* effect) override {
        if(!effect) return E_POINTER;
        keys_=keys; point_=point; *effect=update(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        data_.Reset(); try { auto callback=leave; if(callback) callback(); } catch(...) {} return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data,DWORD keys,POINTL point,DWORD* effect) override {
        if(!effect) return E_POINTER;
        data_=data; keys_=keys; point_=point; *effect=update(true); DragLeave(); return S_OK;
    }
};
class drop_registrations {
    struct entry { HWND window; Microsoft::WRL::ComPtr<track_drop_target> target; };
    std::vector<entry> entries_;
public:
    ~drop_registrations() { clear(); }
    bool add(HWND window,track_drop_target::handler receive,std::function<void()> leave) {
        Microsoft::WRL::ComPtr<track_drop_target> target; target.Attach(new track_drop_target);
        target->receive=std::move(receive); target->leave=std::move(leave);
        entries_.push_back({window,target});
        if(FAILED(RegisterDragDrop(window,target.Get()))) { entries_.pop_back(); return false; }
        return true;
    }
    void clear() noexcept {
        for(auto& e:entries_) { e.target->receive={}; e.target->leave={}; e.target->DragLeave(); RevokeDragDrop(e.window); }
        entries_.clear();
    }
    void tick() { for(auto& e:entries_) e.target->tick(); }
};
class track_drop_source final : public IDropSource {
    LONG refs_=1;
    std::shared_ptr<bool> alive_;
public:
    // Called as the pointer moves, while the view is alive, to move what
    // follows it (the dragged track count).
    std::function<void()> moved;
    explicit track_drop_source(std::shared_ptr<bool> alive):alive_(std::move(alive)) {}
    virtual ~track_drop_source() {
#ifdef _WIN32
        if(prohibited_cursor_) DestroyCursor(prohibited_cursor_);
#endif
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(id!=IID_IUnknown && id!=IID_IDropSource) return E_NOINTERFACE;
        *out=static_cast<IDropSource*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { const auto n=InterlockedDecrement(&refs_); if(!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape,DWORD keys) override {
        if(escape || !*alive_ || (keys&MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        return keys&MK_LBUTTON?S_OK:DRAGDROP_S_DROP;
    }
    bool prohibited() const noexcept { return prohibited_; }
    DWORD effect() const noexcept { return effect_; }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD effect) override {
        effect_=effect&~DWORD(0x80000000UL); // Mask out DROPEFFECT_SCROLL.
        prohibited_=(effect_==DROPEFFECT_NONE);
        try { if(*alive_ && moved) moved(); } catch(...) {}
        if(effect_==DROPEFFECT_NONE) {
#ifdef _WIN32
            if(!prohibited_cursor_) prohibited_cursor_=create_prohibited_cursor();
            SetCursor(prohibited_cursor_?prohibited_cursor_:LoadCursor(nullptr,IDC_NO));
#else
            SetCursor(LoadCursor(nullptr,IDC_NO));
#endif
            return S_OK;
        }
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }
private:
    bool prohibited_=false;
    DWORD effect_=DROPEFFECT_NONE;
#ifdef _WIN32
    mutable HCURSOR prohibited_cursor_=nullptr;
    static HCURSOR create_prohibited_cursor() noexcept {
        HDC screen=GetDC(nullptr);
        const int dpi=screen?GetDeviceCaps(screen,LOGPIXELSY):96;
        if(screen) ReleaseDC(nullptr,screen);
        const int size=std::clamp(MulDiv(16,dpi,96),16,64);
        const auto pixels=prohibited_cursor_pixels(unsigned(size));
        BITMAPV5HEADER bi{};
        bi.bV5Size=sizeof(bi);
        bi.bV5Width=size;
        bi.bV5Height=-size;
        bi.bV5Planes=1;
        bi.bV5BitCount=32;
        bi.bV5Compression=BI_BITFIELDS;
        bi.bV5RedMask=0x00FF0000;
        bi.bV5GreenMask=0x0000FF00;
        bi.bV5BlueMask=0x000000FF;
        bi.bV5AlphaMask=0xFF000000;
        void* bits=nullptr;
        HBITMAP color=CreateDIBSection(nullptr,reinterpret_cast<BITMAPINFO*>(&bi),DIB_RGB_COLORS,&bits,nullptr,0);
        if(!color || !bits) { if(color) DeleteObject(color); return nullptr; }
        std::memcpy(bits,pixels->bgra.data(),pixels->bgra.size());
        const size_t mask_bytes=size_t((size+15)/16)*2*size_t(size);
        std::vector<unsigned char> zeros(mask_bytes,0);
        HBITMAP mask=CreateBitmap(size,size,1,1,zeros.data());
        if(!mask) { DeleteObject(color); return nullptr; }
        ICONINFO info{};
        info.fIcon=FALSE;
        info.xHotspot=DWORD(size/2);
        info.yHotspot=DWORD(size/2);
        info.hbmMask=mask;
        info.hbmColor=color;
        HCURSOR cursor=CreateIconIndirect(&info);
        DeleteObject(mask);
        DeleteObject(color);
        return cursor;
    }
#endif
};
}
