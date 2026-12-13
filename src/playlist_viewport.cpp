#include "playlist_viewport.h"
#include "artwork_win.h"
#include "icon_shapes.h"
#include "scroll_model.h"
#include "scrollbar_win.h"
#include "playlist_core.h"
#include "viewport_accessibility.h"
#include <commctrl.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <vector>
#include "tab_text_win.h" // color_run_finder

namespace modern_playlist {
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT_PTR drag_timer = 44;
constexpr UINT_PTR frame_timer = 41;
constexpr UINT_PTR dirty_timer = 42, playback_timer = 43;
constexpr UINT_PTR overlay_sb_anim_timer = 45, overlay_sb_collapse_timer = 46, overlay_sb_repeat_timer = 47;
constexpr UINT playback_interval_ms = 1000;
constexpr UINT search_message = WM_APP + 210;
constexpr UINT groups_message = WM_APP + 209;
constexpr UINT playing_group_message = WM_APP + 217;
constexpr UINT playback_message = WM_APP + 207;
constexpr UINT style_message = WM_APP + 201;
constexpr UINT invalidate_row_message = WM_APP + 202;
constexpr UINT reset_scroll_message = WM_APP + 203;
constexpr UINT suspend_input_message = WM_APP + 204;
constexpr UINT invalidate_rows_message = WM_APP + 206;
constexpr UINT resize_column_pair_message = WM_APP + 218;
constexpr UINT get_anchor_message = WM_APP + 219, set_anchor_message = WM_APP + 220, center_row_message = WM_APP + 221;
constexpr UINT measure_column_message = WM_APP + 222;
constexpr UINT group_labels_message = WM_APP + 223;
struct column_pair_widths { int left,right,left_width,right_width; };

class viewport {
    HWND window_ = nullptr, header_ = nullptr, tooltip_ = nullptr;
    int hover_row_ = -1, hover_special_col_ = -1, hover_special_value_ = 0, playing_row_ = -1, playing_group_ = -1;
    POINT hover_pt_{-1,-1};
    bool paused_ = false, play_phase_ = false, play_timer_running_ = false;
    ULONGLONG play_started_ = 0;
    std::wstring tooltip_text_;
    bool tooltip_visible_=false, tooltip_compact_=false, tooltip_ulw_=false;
    RECT tooltip_bounds_{}, tooltip_anchor_{}, tooltip_hit_rect_{};
    HFONT tooltip_font_=nullptr;
    int tooltip_title_height_=0, tooltip_align_=HDF_LEFT;
    static constexpr UINT tooltip_text_flags=DT_WORDBREAK|DT_NOPREFIX|DT_EXPANDTABS;
    HFONT extra_font_ = nullptr, queue_font_ = nullptr;
    std::array<HFONT,6> group_fonts_{}; // One per header field (see group_font_styles).
    int icon_pitch_ = 18, queue_text_height_ = 16;
    std::map<uint64_t,std::shared_ptr<cover_pixels>> special_icons_;
    ComPtr<viewport_accessibility> accessible_;
    HFONT font_ = nullptr; // Borrowed from the panel, replaced before it is deleted.
    viewport_style style_;
    viewport_background_request wallpaper_;
    struct cached_bitmap { std::shared_ptr<cover_pixels> pixels; ComPtr<ID2D1Bitmap> bitmap; ComPtr<ID2D1BitmapBrush> brush; size_t used=0; };
    std::map<const cover_pixels*,cached_bitmap> bitmaps_;
    size_t bitmap_clock_=0, bitmap_bytes_=0;
    struct derived_cover_key {
        const cover_pixels* source=nullptr;
        unsigned width=0, height=0;
        bool soften=false, rounded=false;
        bool operator<(const derived_cover_key& o) const {
            return std::tie(source,width,height,soften,rounded)<std::tie(o.source,o.width,o.height,o.soften,o.rounded);
        }
    };
    struct derived_cover_entry {
        std::weak_ptr<cover_pixels> source;
        std::shared_ptr<cover_pixels> pixels;
        size_t used=0;
    };
    std::map<derived_cover_key,derived_cover_entry> derived_covers_;
    size_t derived_cover_clock_=0;
    cached_bitmap background_bitmap_;
    std::shared_ptr<cover_pixels> default_cover_pixels_, artist_placeholder_pixels_;
    static std::shared_ptr<cover_pixels> scale_cover_bilinear(const cover_pixels& src,unsigned dst_w,unsigned dst_h) {
        if(!src.width || !src.height || !dst_w || !dst_h || src.bgra.size()<size_t(src.width)*src.height*4) return {};
        auto out=std::make_shared<cover_pixels>();
        out->width=dst_w; out->height=dst_h; out->bgra.resize(size_t(dst_w)*dst_h*4);
        if(src.width==dst_w && src.height==dst_h) { out->bgra=src.bgra; return out; }
        for(unsigned y=0;y<dst_h;++y) {
            const double sy=(y+0.5)*double(src.height)/double(dst_h)-0.5;
            const int y0=std::clamp(int(std::floor(sy)),0,int(src.height)-1);
            const int y1=std::clamp(y0+1,0,int(src.height)-1);
            const double fy=std::clamp(sy-y0,0.0,1.0);
            for(unsigned x=0;x<dst_w;++x) {
                const double sx=(x+0.5)*double(src.width)/double(dst_w)-0.5;
                const int x0=std::clamp(int(std::floor(sx)),0,int(src.width)-1);
                const int x1=std::clamp(x0+1,0,int(src.width)-1);
                const double fx=std::clamp(sx-x0,0.0,1.0);
                const size_t i00=(size_t(y0)*src.width+unsigned(x0))*4;
                const size_t i10=(size_t(y0)*src.width+unsigned(x1))*4;
                const size_t i01=(size_t(y1)*src.width+unsigned(x0))*4;
                const size_t i11=(size_t(y1)*src.width+unsigned(x1))*4;
                const size_t di=(size_t(y)*dst_w+x)*4;
                for(int c=0;c<4;++c) {
                    const double top=src.bgra[i00+c]*(1.0-fx)+src.bgra[i10+c]*fx;
                    const double bot=src.bgra[i01+c]*(1.0-fx)+src.bgra[i11+c]*fx;
                    out->bgra[di+c]=static_cast<unsigned char>(std::clamp(int(std::lround(top*(1.0-fy)+bot*fy)),0,255));
                }
            }
        }
        return out;
    }
    std::shared_ptr<cover_pixels> resolve_cover_pixels(const std::shared_ptr<cover_pixels>& pixels,unsigned dw,unsigned dh,bool soften,bool gdi_round) {
        if(!pixels || (!soften && !gdi_round)) return pixels;
        const derived_cover_key key{pixels.get(),dw,dh,soften,gdi_round};
        auto found=derived_covers_.find(key);
        if(found!=derived_covers_.end()) {
            if(auto alive=found->second.source.lock(); alive && alive.get()==pixels.get()) {
                found->second.used=++derived_cover_clock_;
                return found->second.pixels;
            }
            derived_covers_.erase(found);
        }
        while(derived_covers_.size()>=512) {
            const auto oldest=std::min_element(derived_covers_.begin(),derived_covers_.end(),
                [](const auto& a,const auto& b){ return a.second.used<b.second.used; });
            derived_covers_.erase(oldest);
        }
        std::shared_ptr<cover_pixels> result=soften
            ? resample_soft_cover(*pixels,dw,dh)
            : scale_cover_bilinear(*pixels,dw,dh);
        if(!result) return pixels;
        if(gdi_round) clip_rounded_corners_premul(*result,cover_corner_radius(dw,dh,style_.scrollbar_dpi));
        derived_covers_.emplace(key,derived_cover_entry{pixels,result,++derived_cover_clock_});
        return result;
    }
    cached_bitmap* ensure_cached_bitmap(const std::shared_ptr<cover_pixels>& pixels) {
        auto found=bitmaps_.find(pixels.get());
        if(found==bitmaps_.end()) {
            // Evict only the least recently drawn bitmap, keeping the rest warm.
            while(!bitmaps_.empty() && (bitmaps_.size()>=512 || bitmap_bytes_+pixels->bgra.size()>64U*1024*1024)) {
                const auto oldest=std::min_element(bitmaps_.begin(),bitmaps_.end(),[](const auto& a,const auto& b){return a.second.used<b.second.used;});
                bitmap_bytes_-=oldest->second.pixels->bgra.size(); bitmaps_.erase(oldest);
            }
            cached_bitmap entry; entry.pixels=pixels;
            if(FAILED(target_->CreateBitmap(D2D1::SizeU(pixels->width,pixels->height),pixels->bgra.data(),pixels->width*4,
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)),entry.bitmap.GetAddressOf()))) return nullptr;
            found=bitmaps_.emplace(pixels.get(),std::move(entry)).first;
            bitmap_bytes_+=pixels->bgra.size();
        }
        found->second.used=++bitmap_clock_;
        return &found->second;
    }
    void draw_image_rounded_d2d(const std::shared_ptr<cover_pixels>& pixels,float x,float y,float w,float h,float radius) {
        if(!pixels || !target_ || w<=0 || h<=0) return;
        auto* entry=ensure_cached_bitmap(pixels);
        if(!entry || !entry->bitmap) return;
        if(!entry->brush) {
            const auto props=D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP,D2D1_EXTEND_MODE_CLAMP,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if(FAILED(target_->CreateBitmapBrush(entry->bitmap.Get(),props,entry->brush.GetAddressOf()))) {
                target_->DrawBitmap(entry->bitmap.Get(),D2D1::RectF(x,y,x+w,y+h));
                return;
            }
        }
        const float sx=pixels->width>0?w/float(pixels->width):1.f;
        const float sy=pixels->height>0?h/float(pixels->height):1.f;
        entry->brush->SetTransform(D2D1::Matrix3x2F::Scale(sx,sy)*D2D1::Matrix3x2F::Translation(x,y));
        const auto prev_aa=target_->GetAntialiasMode();
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        target_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x,y,x+w,y+h),radius,radius),entry->brush.Get());
        target_->SetAntialiasMode(prev_aa);
    }
    // Missing covers are translucent overlays (see default_cover_overlay()),
    // so they follow the row beneath, selected or not, and background images.
    void draw_default_cover(float x,float y,int width,int height,HDC dc) {
        const auto r=image_placement(1,1,width,height,2);
        if(r.w<=0 || r.h<=0) return;
        const unsigned size=unsigned(r.w);
        if(!default_cover_pixels_ || default_cover_pixels_->width!=size) default_cover_pixels_=default_cover_overlay(size,style_.text);
        const float dx=std::round(x+float(r.x)), dy=std::round(y+float(r.y));
        if(style_.rounded_corners) {
            if(dc) {
                auto rounded=resolve_cover_pixels(default_cover_pixels_,size,size,false,true);
                draw_image(rounded,dx,dy,float(size),float(size),dc);
            } else {
                draw_image_rounded_d2d(default_cover_pixels_,dx,dy,float(size),float(size),float(cover_corner_radius(size,size,style_.scrollbar_dpi)));
            }
            return;
        }
        draw_image(default_cover_pixels_,dx,dy,float(size),float(size),dc);
    }
    void draw_image(const std::shared_ptr<cover_pixels>& pixels,float x,float y,float w,float h,HDC dc,float opacity=1.0f) {
        if(!pixels || w<=0 || h<=0) return;
        const float clamped=std::clamp(opacity,0.0f,1.0f);
        if(dc) { draw_artwork_gdi(dc,*pixels,int(x),int(y),int(w),int(h),unsigned(std::lround(clamped*255.0f))); return; }
        if(pixels==wallpaper_.pixels) {
            if(background_bitmap_.pixels!=pixels || !background_bitmap_.bitmap) {
                background_bitmap_={}; background_bitmap_.pixels=pixels;
                target_->CreateBitmap(D2D1::SizeU(pixels->width,pixels->height),pixels->bgra.data(),pixels->width*4,
                    D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)),background_bitmap_.bitmap.GetAddressOf());
            }
            if(background_bitmap_.bitmap) target_->DrawBitmap(background_bitmap_.bitmap.Get(),D2D1::RectF(x,y,x+w,y+h),clamped);
            return;
        }
        auto* entry=ensure_cached_bitmap(pixels);
        if(entry && entry->bitmap) target_->DrawBitmap(entry->bitmap.Get(),D2D1::RectF(x,y,x+w,y+h),clamped);
    }
    void draw_cover(std::shared_ptr<cover_pixels> pixels,bool artist,float x,float y,int width,int height,HDC dc) {
        const auto square=image_placement(1,1,width,height,2);
        if(square.w<=0 || square.h<=0) return;
        x+=float(square.x); y+=float(square.y);
        const int size=int(square.w);
        const bool placeholder=!pixels;
        if(!pixels && !artist) { draw_default_cover(x,y,size,size,dc); return; }
        if(!pixels) {
            // Sample the silhouette at its displayed size; shrinking a fixed
            // bitmap loses edge coverage in both GDI and Direct2D.
            if(!artist_placeholder_pixels_ || artist_placeholder_pixels_->width!=unsigned(size))
                artist_placeholder_pixels_=artist_art_overlay(unsigned(size),style_.text);
            pixels=artist_placeholder_pixels_;
        }
        const auto r=image_placement(pixels->width,pixels->height,size,size,style_.artwork.aspect?2:0);
        // Keep the sampling phase fixed while smooth scrolling moves through
        // fractional pixels. In particular, GDI must not truncate negative Y
        // differently when a thumbnail crosses the top of the viewport.
        const float dx=std::round(x+float(r.x)), dy=std::round(y+float(r.y));
        const float fw=std::max(1.f,std::round(float(r.w))), fh=std::max(1.f,std::round(float(r.h)));
        const unsigned dw=unsigned(fw), dh=unsigned(fh);
        const bool soften=!placeholder && should_soften_small_cover(!groups_.empty(),style_.logical_row_height);
        const bool gdi_round=dc!=nullptr && style_.rounded_corners;
        auto drawn=resolve_cover_pixels(pixels,dw,dh,soften,gdi_round);
        if(!dc && style_.rounded_corners) {
            draw_image_rounded_d2d(drawn,dx,dy,fw,fh,float(cover_corner_radius(fw,fh,style_.scrollbar_dpi)));
            return;
        }
        draw_image(drawn,dx,dy,fw,fh,dc);
    }
    bool draw_wallpaper(HDC dc,const RECT& clip) {
        if(!wallpaper_.pixels) return false;
        const auto& p=wallpaper_.pixels;
        if(dc) {
            const int saved=SaveDC(dc); IntersectClipRect(dc,clip.left,clip.top,clip.right,clip.bottom);
            draw_surface_gdi(dc,*p,-wallpaper_.origin.x,-wallpaper_.origin.y); RestoreDC(dc,saved);
        } else {
            target_->PushAxisAlignedClip(D2D1::RectF(float(clip.left),float(clip.top),float(clip.right),float(clip.bottom)),D2D1_ANTIALIAS_MODE_ALIASED);
            draw_image(p,float(-wallpaper_.origin.x),float(-wallpaper_.origin.y),float(p->width),float(p->height),nullptr); target_->PopAxisAlignedClip();
        }
        return true;
    }
    void tint(HDC dc,RECT r,COLORREF c,unsigned alpha) {
        if(dc) tint_artwork_gdi(dc,r,c,alpha);
        else { auto value=color(c); value.a=alpha/255.f; brush_->SetColor(value); target_->FillRectangle(D2D1::RectF(float(r.left),float(r.top),float(r.right),float(r.bottom)),brush_.Get()); }
    }
    void fill_rounded(HDC dc,RECT r,float radius,COLORREF c,unsigned alpha) {
        if(r.right<=r.left || r.bottom<=r.top || !alpha) return;
        if(dc) { fill_rounded_rect_gdi(dc,r,double(radius),c,alpha); return; }
        auto value=color(c); value.a=alpha/255.f; brush_->SetColor(value);
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        target_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(float(r.left),float(r.top),float(r.right),float(r.bottom)),radius,radius),brush_.Get());
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    }

    viewport_search search_;
    scroll_model scroll_;
    scrollbar_control scrollbar_;
    int scrollbar_width_=0, scrollbar_reserve_=0;
    bool overlay_sb_active_=false, overlay_sb_hovered_=false, overlay_sb_repeat_=false, overlay_sb_anim_running_=false;
    overlay_scrollbar_metrics overlay_sb_metrics_;
    scrollbar_model overlay_sb_model_;
    scrollbar_part overlay_sb_hover_=scrollbar_part::none;
    int overlay_sb_pointer_=-1;
    double overlay_sb_expand_=0.0, overlay_sb_target_=0.0;
    ULONGLONG overlay_sb_anim_tick_=0;
    std::array<std::shared_ptr<cover_pixels>,4> overlay_sb_arrows_;
    int overlay_sb_arrow_radius_=0;
    double overlay_sb_arrow_stroke_=0.0;
    COLORREF overlay_sb_arrow_ink_=0, overlay_sb_arrow_hot_=0;
    std::vector<unsigned char> selected_;
    std::vector<viewport_group> groups_;
    group_geometry group_layout_;
    unsigned group_artwork_rows_=0;
    size_t slot(int row) const { return row>=0 && size_t(row)<group_layout_.track_slots.size()?group_layout_.track_slots[row]:0; }
    size_t visual_count() const { return group_layout_.slots.size(); }
    int focus_ = -1, anchor_ = -1, horizontal_ = 0;
    int wheel_remainder_ = 0;
    bool redraw_ = true, laying_out_ = false, suspended_ = false, updating_columns_ = false;
    bool mouse_down_ = false, drag_sent_ = false, defer_single_ = false;
    bool touching_ = false;
    // The group header under the last left click, and whether it was collapsed.
    int click_group_ = -1; bool click_group_collapsed_ = false;
    int drag_group_ = -1; // The group whose header the pressed button may drag.
    int edit_row_=-1, edit_column_=-1, edit_value_=0, edit_initial_=0;
    bool edit_moved_=false;
    int hover_link_row_=-1, hover_link_col_=-1;
    bool hover_link_secondary_=false;
    int hover_link_group_=-1, hover_link_slot_=-1;
    int click_link_row_=-1, click_link_col_=-1;
    bool click_link_secondary_=false;
    int click_link_group_=-1, click_link_slot_=-1;
    ULONGLONG mouse_down_time_=0, drop_scroll_time_=0;
    int drop_slot_=-1;
    POINT mouse_start_{}, touch_previous_{};
    ULONGLONG last_frame_ = 0, touch_start_ = 0;
    RECT dirty_{};
    bool dirty_pending_ = false;
    ComPtr<ID2D1Factory> factory_;
    ComPtr<ID2D1HwndRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1DCRenderTarget> tooltip_dc_target_;
    ComPtr<ID2D1SolidColorBrush> tooltip_dc_brush_;
    ComPtr<IDWriteFactory> text_factory_;
    ComPtr<IDWriteTextFormat> text_format_, extra_text_format_, queue_text_format_;
    std::array<ComPtr<IDWriteTextFormat>,6> group_text_formats_;
    ComPtr<IDWriteRenderingParams> symmetric_; // Color glyphs, smoothed in both directions.
    // A renderer's line heights for the two lines of an extra-line row, and
    // where each line's characters start and end below the top of its line.
    struct line_metrics { float primary=0, secondary=0, ink=0, ink_bottom=0, ink2=0, ink2_bottom=0; };
    line_metrics gdi_lines_, direct_lines_;
    // How far the characters of the main font [0] and the extra line's font
    // [1] reach above and below the baseline, in pixels (see glyph_extent()).
    struct ink_extent { int above=0, below=0; };
    std::array<ink_extent,2> ink_{};
    struct cached_cell {
        std::wstring text, secondary;
        bool state = false;
        special_column special=special_column::none;
        bool cover=false, artist=false;
        uint32_t primary_fields=0, secondary_fields=0;
        bool primary_searchable=false, secondary_searchable=false;
        ComPtr<IDWriteTextLayout> filled_icon, empty_icon;
        ComPtr<IDWriteTextLayout> layout, secondary_layout;
        int width = -1, queue_text_width = -1;
    };
    std::map<int, std::vector<cached_cell>> cache_;

    static COLORREF mix(COLORREF background,COLORREF foreground,unsigned alpha) {
        alpha=std::min(255U,alpha);
        return RGB((GetRValue(background)*(255-alpha)+GetRValue(foreground)*alpha)/255,
                   (GetGValue(background)*(255-alpha)+GetGValue(foreground)*alpha)/255,
                   (GetBValue(background)*(255-alpha)+GetBValue(foreground)*alpha)/255);
    }
    viewport_row_request row_info(int row) {
        viewport_row_request info; info.row=row; info.global_index=info.group_index=row;
        notify(&info.hdr,viewport_row_info); return info;
    }
    COLORREF row_background(int row,const viewport_row_request& info) const {
        const bool alternate=striped(info);
        const auto background=alternate?style_.alternate:style_.row;
        return selected_[row]?mix(background,selection_color(info),style_.selection_alpha):background;
    }
    bool striped(const viewport_row_request& info) const {
        return style_.alternating && alternate_row(info.global_index,info.group_index,!groups_.empty());
    }
    // Selected alternate rows take the same step from the selection color as
    // alternate rows take from the row color, so striping continues through
    // a selection at any selection opacity.
    COLORREF selection_color(const viewport_row_request& info) const {
        if(!striped(info)) return style_.selection;
        auto step=[](unsigned selection,unsigned row,unsigned alternate) {
            return unsigned(std::clamp(int(selection)+int(alternate)-int(row),0,255));
        };
        return RGB(step(GetRValue(style_.selection),GetRValue(style_.row),GetRValue(style_.alternate)),
                   step(GetGValue(style_.selection),GetGValue(style_.row),GetGValue(style_.alternate)),
                   step(GetBValue(style_.selection),GetBValue(style_.row),GetBValue(style_.alternate)));
    }
    // Over a background image the selection stays translucent. At most it
    // matches the default image dimming (192), so the image shows through
    // selected rows as it does through the others.
    unsigned wallpaper_selection_alpha() const { return std::min(style_.selection_alpha,192U); }
    COLORREF row_text(int row,COLORREF background,const viewport_row_request& info) const {
        if(info.playing) return style_.focus;
        if (!selected_[row] || !style_.selection_alpha) return style_.text;
        if (style_.selection_alpha==255) return style_.selected_text;
        return 299*GetRValue(background)+587*GetGValue(background)+114*GetBValue(background)>=128000 ? RGB(0,0,0) : RGB(255,255,255);
    }
    void hide_tooltip() {
        hover_row_=-1; tooltip_visible_=false; tooltip_compact_=false;
        if(tooltip_) ShowWindow(tooltip_,SW_HIDE);
        tooltip_bounds_={}; tooltip_anchor_={}; tooltip_hit_rect_={}; tooltip_font_=nullptr;
    }
    void clear_special_hover() {
        if(hover_special_col_<0 && hover_special_value_==0) return;
        const int old_row=hover_row_;
        hover_special_col_=-1; hover_special_value_=0;
        if(old_row>=0 && old_row<count()) invalidate_row(old_row);
    }
    void update_special_hover(POINT pt,int prev_row,int row) {
        int next_col=-1, next_val=0;
        if(row>=0 && row<count() && edit_row_<0 && !suspended_ && !mouse_down_ && !touching_ && !scroll_.moving()) {
            const auto columns=geometry(); const auto& values=cells(row);
            for(size_t col=0;col<columns.size() && col<values.size();++col) {
                const auto& g=columns[col]; const auto& cell=values[col];
                if(pt.x<g.rect.left || pt.x>=g.rect.right || cell.special==special_column::none) continue;
                const int val=icon_geometry(g,cell.special).hit(pt.x);
                if(val>0) { next_col=int(col); next_val=val; }
                break;
            }
        }
        const bool had_prev=hover_special_col_>=0 && prev_row>=0 && prev_row<count();
        const bool changed=(hover_special_col_!=next_col) || (hover_special_value_!=next_val) || (next_col>=0 && prev_row!=row);
        if(!changed) return;
        hover_special_col_=next_col; hover_special_value_=next_val;
        if(had_prev) invalidate_row(prev_row);
        if(next_col>=0 && row>=0 && row<count() && (!had_prev || row!=prev_row)) invalidate_row(row);
    }
    struct row_lines;
    std::pair<float,float> primary_line_box(const row_lines& lines,const cached_cell& cell) const {
        if(!style_.extra_line) return {0.f,float(style_.row_height)};
        if(style_.center_single_line_extra && cell.secondary.empty()) return {lines.band_top,lines.band_height};
        return {lines.top1,lines.height1};
    }
    void invalidate_group_header(int group) {
        if(!window_ || !redraw_ || group<0 || size_t(group)>=group_layout_.group_slots.size()) return;
        const auto bounds=body();
        const double scroll_y=std::floor(scroll_.displayed+.5);
        const int h=line_height()*int(style_.group_header_rows);
        const LONG top=LONG(std::floor(style_.header_height+group_layout_.top(group_layout_.group_slots[size_t(group)])-scroll_y+.5));
        RECT r{bounds.left,top,bounds.right,top+h};
        RECT clip{};
        if(IntersectRect(&clip,&r,&bounds)) InvalidateRect(window_,&clip,FALSE);
    }
    void clear_search_link_hover() {
        if(hover_link_row_<0 && hover_link_group_<0) return;
        const int old_row=hover_link_row_, old_group=hover_link_group_;
        hover_link_row_=hover_link_col_=-1; hover_link_secondary_=false;
        hover_link_group_=hover_link_slot_=-1;
        if(old_row>=0 && old_row<count()) invalidate_row(old_row);
        if(old_group>=0 && size_t(old_group)<groups_.size()) invalidate_group_header(old_group);
    }
    bool hit_group_search_link(POINT pt,int& out_group,int& out_slot) {
        out_group=out_slot=-1;
        if(!style_.search_mode || suspended_ || touching_ || scroll_.moving() || edit_row_>=0) return false;
        const int group=group_header_hit(pt);
        if(group<0 || size_t(group)>=groups_.size()) return false;
        const auto& g=groups_[size_t(group)];
        const int h=line_height(), p=style_.padding, height=h*int(style_.group_header_rows);
        const double scroll_y=std::floor(scroll_.displayed+.5);
        const float y=std::floor(float(style_.header_height+group_layout_.top(group_layout_.group_slots[size_t(group)])-scroll_y)+.5f);
        const int text_lines=style_.group_header_rows>=3 && g.third_line?3:2;
        const float text_y=y+(height-text_lines*h)/2;
        const int artwork_width=g.artwork_in_header?height*(int(g.cover)+int(g.artist_art)):0;
        const int left=artwork_width+p, right=text_area_right()-p;
        const int available=std::max(0,right-left), left_width=available*2/3, right_width=available-left_width;
        const int line_idx=int(std::floor((float(pt.y)-text_y)/float(std::max(1,h))));
        if(line_idx<0 || line_idx>=text_lines || pt.x<left || pt.x>=right) return false;
        const bool is_right=pt.x>=left+left_width;
        const int slot=line_idx*2+(is_right?1:0);
        if(slot<0 || slot>=6 || !g.searchable[size_t(slot)]) return false;
        const std::wstring* fields[]={&g.l1,&g.r1,&g.l2,&g.r2,&g.l3,&g.r3};
        const auto plain=parse_colors(*fields[slot]).text;
        size_t a=0, b=plain.size();
        while(a<b && (plain[a]==L' ' || plain[a]==L'\t')) ++a;
        while(b>a && (plain[b-1]==L' ' || plain[b-1]==L'\t')) --b;
        if(a>=b) return false;
        const auto trimmed=plain.substr(a,b-a);
        if(trimmed==L"-" || trimmed==L"?" || trimmed==L"N/A") return false;
        const int field_avail=std::max(0,is_right?right_width:left_width-p);
        if(field_avail<=0) return false;
        ensure_text_formats();
        HDC dc=GetDC(window_);
        IDWriteTextFormat* fmt=group_text_formats_[size_t(slot)]?group_text_formats_[size_t(slot)].Get():nullptr;
        HFONT f=group_fonts_[size_t(slot)]?group_fonts_[size_t(slot)]:font_;
        const int dw=fmt?measure_dwrite_width(fmt,plain):0;
        const int gw=measure_gdi_width(dc,f,plain);
        if(dc) ReleaseDC(window_,dc);
        const int text_w=std::min(field_avail,dw>0?dw:gw);
        if(text_w<=0) return false;
        const int text_left=is_right?(right-text_w):left;
        if(pt.x>=text_left && pt.x<=text_left+text_w) {
            out_group=group; out_slot=slot; return true;
        }
        return false;
    }
    bool hit_search_link(POINT pt,int& out_row,int& out_col,bool& out_secondary) {
        out_row=out_col=-1; out_secondary=false;
        if(!style_.search_mode || suspended_ || touching_ || scroll_.moving() || edit_row_>=0) return false;
        const int row=hit(pt);
        if(row<0 || row>=count()) return false;
        const auto columns=geometry();
        const auto& values=cells(row);
        const auto rect=row_rect(row);
        ensure_text_formats();
        HDC dc=GetDC(window_);
        const auto lines=text_lines(target_?nullptr:dc);
        auto measure=[&](IDWriteTextFormat* fmt,HFONT gdi_font,const std::wstring& s) {
            const int dw=fmt?measure_dwrite_width(fmt,s):0;
            const int gw=measure_gdi_width(dc,gdi_font?gdi_font:font_,s);
            return dw>0?dw:gw;
        };
        bool found=false;
        for(size_t col=0;col<columns.size() && col<values.size();++col) {
            const auto& g=columns[col]; const auto& cell=values[col];
            if(pt.x<g.rect.left || pt.x>=g.rect.right) continue;
            if(cell.state || cell.cover || cell.special!=special_column::none) break;
            const int avail=g.rect.right-g.rect.left-2*style_.padding;
            if(avail<=0) break;
            const bool has_sec=style_.extra_line && !cell.secondary.empty();
            const float local_y=float(pt.y-rect.top);
            bool use_sec=false;
            float top_y=0.f, box_h=float(style_.row_height);
            if(has_sec && local_y>=lines.top2) {
                use_sec=true; top_y=lines.top2; box_h=lines.height2;
            } else {
                const auto pbox=primary_line_box(lines,cell);
                top_y=pbox.first; box_h=pbox.second;
            }
            if(local_y<top_y || local_y>top_y+box_h) break;
            if(use_sec?!cell.secondary_searchable:!cell.primary_searchable) break;
            const auto plain=parse_colors(use_sec?cell.secondary:cell.text).text;
            size_t a=0, b=plain.size();
            while(a<b && (plain[a]==L' ' || plain[a]==L'\t')) ++a;
            while(b>a && (plain[b-1]==L' ' || plain[b-1]==L'\t')) --b;
            if(a>=b) break;
            const auto trimmed=plain.substr(a,b-a);
            if(trimmed==L"-" || trimmed==L"?" || trimmed==L"N/A") break;
            HFONT f=use_sec && extra_font_?extra_font_:font_;
            IDWriteTextFormat* fmt=use_sec && extra_text_format_?extra_text_format_.Get():text_format_.Get();
            const int text_w=std::min(avail,measure(fmt,f,plain));
            if(text_w<=0) break;
            const int cell_left=g.rect.left+style_.padding, cell_right=g.rect.right-style_.padding;
            const int text_left=g.align==HDF_RIGHT?cell_right-text_w:g.align==HDF_CENTER?cell_left+(avail-text_w)/2:cell_left;
            if(pt.x>=text_left && pt.x<=text_left+text_w) {
                out_row=row; out_col=int(col); out_secondary=use_sec; found=true;
            }
            break;
        }
        if(dc) ReleaseDC(window_,dc);
        return found;
    }
    void update_search_link_hover(POINT pt) {
        if(!style_.search_mode) { clear_search_link_hover(); return; }
        int row=-1, col=-1, group=-1, gslot=-1; bool secondary=false;
        if(!hit_search_link(pt,row,col,secondary))
            hit_group_search_link(pt,group,gslot);
        if(row==hover_link_row_ && col==hover_link_col_ && secondary==hover_link_secondary_ &&
           group==hover_link_group_ && gslot==hover_link_slot_) return;
        const int old_row=hover_link_row_, old_group=hover_link_group_;
        hover_link_row_=row; hover_link_col_=col; hover_link_secondary_=secondary;
        hover_link_group_=group; hover_link_slot_=gslot;
        if(old_row>=0 && old_row<count()) invalidate_row(old_row);
        if(row>=0 && row<count() && row!=old_row) invalidate_row(row);
        if(old_group>=0 && size_t(old_group)<groups_.size()) invalidate_group_header(old_group);
        if(group>=0 && size_t(group)<groups_.size() && group!=old_group) invalidate_group_header(group);
    }
    const wchar_t* tooltip_title() const { return style_.selected_tooltips?L"Selected track":L"Track"; }
    int tooltip_padding() const { return std::max(4,style_.padding); }
    bool draw_compact_tooltip_dwrite(HDC dc,const RECT& bounds,const RECT& text_rect) {
        if(tooltip_text_.empty() || !ensure_text_formats() || !text_factory_ || !text_format_) return false;
        if(!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory_.GetAddressOf()))) return false;
        if(!tooltip_dc_target_) {
            const auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96.f,96.f,D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE);
            if(FAILED(factory_->CreateDCRenderTarget(&props,tooltip_dc_target_.GetAddressOf()))) return false;
            tooltip_dc_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        }
        if(!tooltip_dc_brush_ && FAILED(tooltip_dc_target_->CreateSolidColorBrush(color(style_.text),tooltip_dc_brush_.GetAddressOf()))) {
            tooltip_dc_target_.Reset(); return false;
        }
        if(FAILED(tooltip_dc_target_->BindDC(dc,&bounds))) return false;
        ComPtr<IDWriteTextLayout> layout;
        const float w=float(std::max(1L,text_rect.right-text_rect.left));
        const float h=float(std::max(1L,text_rect.bottom-text_rect.top));
        if(FAILED(text_factory_->CreateTextLayout(tooltip_text_.c_str(),static_cast<UINT32>(tooltip_text_.size()),
            text_format_.Get(),w,h,&layout))) return false;
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        tooltip_dc_brush_->SetColor(color(style_.text));
        tooltip_dc_target_->BeginDraw();
        tooltip_dc_target_->DrawTextLayout(D2D1::Point2F(float(text_rect.left),float(text_rect.top)),layout.Get(),
            tooltip_dc_brush_.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP|D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        const HRESULT hr=tooltip_dc_target_->EndDraw();
        if(hr==D2DERR_RECREATE_TARGET) { tooltip_dc_brush_.Reset(); tooltip_dc_target_.Reset(); return false; }
        return SUCCEEDED(hr);
    }
    int tooltip_corner_radius() const { return std::max(2,MulDiv(5,int(style_.scrollbar_dpi),96)); }
    void ensure_tooltip_layered(bool ulw,bool need_layered) {
        if(!tooltip_) return;
        auto extended=GetWindowLongPtrW(tooltip_,GWL_EXSTYLE);
        if(tooltip_ulw_!=ulw) {
            if(extended&WS_EX_LAYERED) {
                extended&=~LONG_PTR(WS_EX_LAYERED);
                SetWindowLongPtrW(tooltip_,GWL_EXSTYLE,extended);
            }
            tooltip_ulw_=ulw;
        }
        if(need_layered!=((extended&WS_EX_LAYERED)!=0))
            SetWindowLongPtrW(tooltip_,GWL_EXSTYLE,need_layered?extended|WS_EX_LAYERED:extended&~LONG_PTR(WS_EX_LAYERED));
    }
    void paint_tooltip_content(HDC dc,const RECT& bounds) {
        const int pad=tooltip_padding();
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,style_.text); SelectObject(dc,font_);
        if(tooltip_compact_) {
            const int pad_y=std::max(2,pad/2);
            RECT text{pad,pad_y,bounds.right-pad,bounds.bottom-pad_y};
            if(!draw_compact_tooltip_dwrite(dc,bounds,text))
                DrawTextW(dc,tooltip_text_.c_str(),int(tooltip_text_.size()),&text,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        } else {
            RECT title{pad,pad,bounds.right-pad,pad+tooltip_title_height_};
            DrawTextW(dc,tooltip_title(),-1,&title,DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
            RECT text{pad,title.bottom+pad,bounds.right-pad,bounds.bottom-pad};
            DrawTextW(dc,tooltip_text_.c_str(),int(tooltip_text_.size()),&text,tooltip_text_flags);
        }
    }
    void render_rounded_tooltip(int x,int y,int width,int height,bool show) {
        if(!tooltip_ || width<=0 || height<=0) return;
        ensure_tooltip_layered(true,true);
        update_rounded_layered_window(tooltip_,x,y,width,height,true,
            tooltip_corner_radius(),style_.row,true,style_.secondary,style_.tooltip_alpha,
            [&](HDC mem,const RECT& b) { paint_tooltip_content(mem,b); });
        if(show) SetWindowPos(tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    }
    void paint_tooltip() {
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(tooltip_,&ps);
        RECT bounds{}; GetClientRect(tooltip_,&bounds);
        HDC memory=CreateCompatibleDC(paint);
        HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr; HDC dc=paint;
        if(memory && bitmap) { old_bitmap=SelectObject(memory,bitmap); dc=memory; }
        const int saved=SaveDC(dc);
        SetDCBrushColor(dc,style_.row); FillRect(dc,&bounds,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc,style_.secondary); FrameRect(dc,&bounds,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        paint_tooltip_content(dc,bounds);
        RestoreDC(dc,saved);
        if(dc==memory) { BitBlt(paint,0,0,bounds.right,bounds.bottom,memory,0,0,SRCCOPY); SelectObject(memory,old_bitmap); }
        if(bitmap) DeleteObject(bitmap);
        if(memory) DeleteDC(memory);
        EndPaint(tooltip_,&ps);
    }
    static LRESULT CALLBACK tooltip_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<viewport*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(self) {
            if(msg==WM_PAINT) { self->paint_tooltip(); return 0; }
            if(msg==WM_ERASEBKGND) return 1;
            if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            if(msg==WM_NCHITTEST) return HTTRANSPARENT;
            if(msg==WM_NCDESTROY) SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    bool hit_truncated_text(POINT pt,std::wstring& out_text,RECT& out_anchor,RECT& out_hit,HFONT& out_font,int& out_align) {
        out_hit={};
        const auto bounds=body();
        if(!PtInRect(&bounds,pt)) return false;
        ensure_text_formats();
        HDC dc=GetDC(window_);
        auto measure=[&](IDWriteTextFormat* fmt,HFONT gdi_font,const std::wstring& s) {
            const int dw=fmt?measure_dwrite_width(fmt,s):0;
            const int gw=measure_gdi_width(dc,gdi_font?gdi_font:font_,s);
            return dw>0?dw:gw;
        };
        const int row=hit(pt);
        if(row>=0 && row<count()) {
            const auto columns=geometry(); const auto& values=cells(row);
            const auto rect=row_rect(row);
            const auto lines=text_lines(dc);
            const size_t visual=slot(row);
            int group_index=-1;
            const auto found=std::upper_bound(group_layout_.group_ends.begin(),group_layout_.group_ends.end(),visual);
            if(found!=group_layout_.group_ends.end()) {
                const size_t gi=size_t(found-group_layout_.group_ends.begin());
                if(gi<groups_.size() && gi<group_layout_.group_slots.size() && visual>=group_layout_.group_slots[gi]) group_index=int(gi);
            }
            for(size_t col=0;col<columns.size() && col<values.size();++col) {
                const auto& g=columns[col]; const auto& cell=values[col];
                if(pt.x<g.rect.left || pt.x>=g.rect.right) continue;
                if(cell.state || cell.cover || cell.special!=special_column::none) break;
                if(group_index>=0 && !groups_[group_index].artwork_in_header &&
                   ((groups_[group_index].cover && groups_[group_index].cover_column==int(col)) ||
                    (groups_[group_index].artist_art && groups_[group_index].artist_column==int(col)))) break;
                const int avail=g.rect.right-g.rect.left-2*style_.padding;
                if(avail<=0) break;
                const bool has_secondary=style_.extra_line && !cell.secondary.empty();
                const LONG split_y=rect.top+LONG(std::floor(lines.top2));
                const bool use_secondary=has_secondary && pt.y>=split_y;
                const RECT hit_rect=has_secondary
                    ? (use_secondary
                        ? RECT{g.rect.left,std::max(rect.top,split_y),g.rect.right,rect.bottom}
                        : RECT{g.rect.left,rect.top,g.rect.right,std::clamp(split_y,rect.top+1,rect.bottom)})
                    : RECT{g.rect.left,rect.top,g.rect.right,rect.bottom};
                if(!PtInRect(&hit_rect,pt)) break;
                const auto stripped=parse_colors(use_secondary?cell.secondary:cell.text).text;
                if(stripped.empty()) break;
                HFONT f=use_secondary && extra_font_?extra_font_:font_;
                IDWriteTextFormat* fmt=use_secondary && extra_text_format_?extra_text_format_.Get():text_format_.Get();
                if(measure(fmt,f,stripped)>avail) {
                    out_text=stripped; out_font=f; out_align=g.align;
                    const auto pbox=primary_line_box(lines,cell);
                    const LONG top=use_secondary?split_y:rect.top+LONG(std::floor(pbox.first));
                    const LONG bottom=use_secondary?top+LONG(std::lround(lines.height2)):top+LONG(std::lround(pbox.second));
                    out_anchor={g.rect.left+style_.padding,top,g.rect.right-style_.padding,bottom};
                    out_hit=hit_rect;
                    if(dc) ReleaseDC(window_,dc);
                    return true;
                }
                break;
            }
            if(dc) ReleaseDC(window_,dc);
            return false;
        }
        const int group=group_header_hit(pt);
        if(group>=0 && size_t(group)<groups_.size()) {
            const auto& g=groups_[group];
            const int h=line_height(), p=style_.padding, height=h*int(style_.group_header_rows);
            const double scroll_y=std::floor(scroll_.displayed+.5);
            const float y=std::floor(float(style_.header_height+group_layout_.top(group_layout_.group_slots[size_t(group)])-scroll_y)+.5f);
            const int text_lines=style_.group_header_rows>=3 && g.third_line?3:2;
            const float text_y=y+(height-text_lines*h)/2;
            const int artwork_width=g.artwork_in_header?height*(int(g.cover)+int(g.artist_art)):0;
            const int left=artwork_width+p, right=text_area_right()-p;
            const int available=std::max(0,right-left), left_width=available*2/3, right_width=available-left_width;
            const int line_idx=int(std::floor((float(pt.y)-text_y)/float(std::max(1,h))));
            if(line_idx>=0 && line_idx<text_lines && pt.x>=left && pt.x<right) {
                const bool is_right=pt.x>=left+left_width;
                const RECT hit_rect{is_right?left+left_width:left,LONG(std::floor(text_y+line_idx*h)),
                    is_right?right:left+left_width-p,LONG(std::floor(text_y+(line_idx+1)*h))};
                if(PtInRect(&hit_rect,pt)) {
                    const int field=line_idx*2+(is_right?1:0);
                    const std::wstring fields[]={g.l1,g.r1,g.l2,g.r2,g.l3,g.r3};
                    const auto stripped=parse_colors(fields[field]).text;
                    const int field_avail=std::max(0,is_right?right_width:left_width-p);
                    HFONT f=group_fonts_[field]?group_fonts_[field]:font_;
                    IDWriteTextFormat* fmt=group_text_formats_[field]?group_text_formats_[field].Get():text_format_.Get();
                    if(!stripped.empty() && field_avail>0 && measure(fmt,f,stripped)>field_avail) {
                        out_text=stripped; out_font=f; out_align=is_right?HDF_RIGHT:HDF_LEFT;
                        out_anchor=hit_rect; out_hit=hit_rect;
                        if(dc) ReleaseDC(window_,dc);
                        return true;
                    }
                }
            }
        }
        if(dc) ReleaseDC(window_,dc);
        return false;
    }
    void layout_tooltip(bool initial) {
        POINT cursor{}; GetCursorPos(&cursor);
        MONITORINFO monitor{sizeof(monitor)};
        const auto screen=initial?MonitorFromPoint(cursor,MONITOR_DEFAULTTONEAREST):MonitorFromRect(&tooltip_bounds_,MONITOR_DEFAULTTONEAREST);
        if(!GetMonitorInfoW(screen,&monitor)) return;
        const auto& work=monitor.rcWork;
        const int pad=tooltip_padding();
        if(tooltip_compact_) {
            const int pad_y=std::max(2,pad/2);
            int text_w=0, text_h=0;
            if(ensure_text_formats() && text_factory_ && text_format_ && !tooltip_text_.empty()) {
                ComPtr<IDWriteTextLayout> layout;
                if(SUCCEEDED(text_factory_->CreateTextLayout(tooltip_text_.c_str(),static_cast<UINT32>(tooltip_text_.size()),
                    text_format_.Get(),65536.f,4096.f,&layout))) {
                    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                    DWRITE_TEXT_METRICS metrics{};
                    if(SUCCEEDED(layout->GetMetrics(&metrics))) {
                        text_w=int(std::ceil(metrics.widthIncludingTrailingWhitespace));
                        text_h=int(std::ceil(metrics.height));
                    }
                }
            }
            if(text_w<=0 || text_h<=0) {
                HDC dc=GetDC(tooltip_); auto old=SelectObject(dc,font_);
                RECT text{0,0,0,0};
                DrawTextW(dc,tooltip_text_.c_str(),int(tooltip_text_.size()),&text,DT_SINGLELINE|DT_NOPREFIX|DT_CALCRECT);
                SelectObject(dc,old); ReleaseDC(tooltip_,dc);
                text_w=int(text.right); text_h=int(text.bottom);
            }
            RECT anchor_screen=tooltip_anchor_;
            MapWindowPoints(window_,nullptr,reinterpret_cast<POINT*>(&anchor_screen),2);
            MONITORINFO anchor_monitor{sizeof(anchor_monitor)};
            const auto& tip_work=GetMonitorInfoW(MonitorFromRect(&anchor_screen,MONITOR_DEFAULTTONEAREST),&anchor_monitor)
                ? anchor_monitor.rcWork : work;
            const int width=std::min(int(tip_work.right-tip_work.left),std::max(1,text_w)+2*pad+2);
            const int height=std::min(int(tip_work.bottom-tip_work.top),std::max(1,text_h)+2*pad_y+2);
            const int gap=std::max(8,style_.padding*5/4);
            const int x=std::clamp(int(anchor_screen.left),int(tip_work.left),std::max(int(tip_work.left),int(tip_work.right)-width));
            const int below_y=int(anchor_screen.bottom)+gap;
            const int above_y=int(anchor_screen.top)-height-gap;
            const int y=below_y+height<=int(tip_work.bottom)
                ? below_y
                : std::clamp(above_y,int(tip_work.top),std::max(int(tip_work.top),int(tip_work.bottom)-height));
            RECT next{x,y,x+width,y+height};
            tooltip_bounds_=next;
            SetWindowTextW(tooltip_,tooltip_text_.c_str());
            if(style_.rounded_corners) {
                render_rounded_tooltip(x,y,width,height,initial);
            } else {
                SetWindowPos(tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|(initial?SWP_SHOWWINDOW:0));
                InvalidateRect(tooltip_,nullptr,FALSE);
            }
            return;
        }
        const int max_width=std::max(1,int(work.right-work.left)-2*pad);
        const int wrap=std::min(max_width,std::max(240,style_.padding*70));
        HDC dc=GetDC(tooltip_); auto old=SelectObject(dc,font_);
        RECT text{0,0,wrap,0}, title{0,0,max_width,0};
        DrawTextW(dc,tooltip_text_.c_str(),int(tooltip_text_.size()),&text,tooltip_text_flags|DT_CALCRECT);
        DrawTextW(dc,tooltip_title(),-1,&title,DT_SINGLELINE|DT_NOPREFIX|DT_CALCRECT);
        SelectObject(dc,old); ReleaseDC(tooltip_,dc);
        tooltip_title_height_=title.bottom;
        int width=std::min(max_width,int(std::max(text.right,title.right)))+2*pad;
        int height=text.bottom+tooltip_title_height_+3*pad;
        if(!initial) {
            // Keep the largest size for this hover; live values never shrink it.
            width=std::max(width,int(tooltip_bounds_.right-tooltip_bounds_.left));
            height=std::max(height,int(tooltip_bounds_.bottom-tooltip_bounds_.top));
        }
        width=std::min(width,int(work.right-work.left)); height=std::min(height,int(work.bottom-work.top));
        const int x=std::clamp(initial?int(cursor.x)+12:int(tooltip_bounds_.left),int(work.left),int(work.right)-width);
        const int y=std::clamp(initial?int(cursor.y)+20:int(tooltip_bounds_.top),int(work.top),int(work.bottom)-height);
        RECT next{x,y,x+width,y+height};
        // Expose the complete text through the popup's accessible window name.
        const auto accessible_text=std::wstring(tooltip_title())+L"\n"+tooltip_text_;
        SetWindowTextW(tooltip_,accessible_text.c_str());
        if(style_.rounded_corners) {
            tooltip_bounds_=next;
            render_rounded_tooltip(x,y,width,height,initial);
        } else {
            if(initial || !EqualRect(&next,&tooltip_bounds_)) {
                tooltip_bounds_=next;
                SetWindowPos(tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|(initial?SWP_SHOWWINDOW:0));
            }
            InvalidateRect(tooltip_,nullptr,FALSE);
        }
    }
    void track_hover(POINT pt) {
        const bool same_pt=(pt.x==hover_pt_.x && pt.y==hover_pt_.y);
        hover_pt_=pt;
        const int prev_row=hover_row_;
        const int row=hit(pt);
        if(style_.truncated_tooltips) {
            if(tooltip_visible_ && !same_pt && !PtInRect(&tooltip_hit_rect_,pt)) hide_tooltip();
            hover_row_=row;
        } else {
            if(row!=hover_row_) { hide_tooltip(); hover_row_=row; }
        }
        update_special_hover(pt,prev_row,row);
        update_search_link_hover(pt);
        if(tooltip_visible_ && same_pt) return;
        TRACKMOUSEEVENT track{sizeof(track),tooltip_visible_?TME_LEAVE:TME_HOVER|TME_LEAVE,window_,style_.tooltip_delay}; TrackMouseEvent(&track);
    }
    void show_tooltip() {
        if(tooltip_visible_ || !search_.overlay.empty() || (!style_.tooltips && !style_.truncated_tooltips) || suspended_ || mouse_down_ || touching_ || scroll_.moving() || !IsWindowVisible(window_)) return;
        if(style_.truncated_tooltips) {
            std::wstring text; RECT anchor{}, hit_rect{}; HFONT f=font_; int align=HDF_LEFT;
            if(!hit_truncated_text(hover_pt_,text,anchor,hit_rect,f,align)) return;
            tooltip_compact_=true; tooltip_text_=std::move(text); tooltip_anchor_=anchor; tooltip_hit_rect_=hit_rect; tooltip_font_=font_; tooltip_align_=HDF_LEFT;
        } else {
            if(hover_row_<0 || hover_row_>=count()) return;
            viewport_tooltip_request request; request.row=hover_row_; notify(&request.hdr,viewport_tooltip_info);
            if(request.text.empty()) return;
            tooltip_compact_=false; tooltip_text_=std::move(request.text); tooltip_font_=font_; tooltip_anchor_={}; tooltip_hit_rect_={}; tooltip_align_=HDF_LEFT;
        }
        if(!tooltip_) {
            // Own layout and painting: native tracking controls can reopen or
            // reposition themselves asynchronously after UPDATETIPTEXT.
            WNDCLASSW wc{}; wc.hInstance=GetModuleHandleW(nullptr); wc.lpfnWndProc=tooltip_proc;
            wc.lpszClassName=L"foo_modernplaylist.tooltip"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
            RegisterClassW(&wc);
            tooltip_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT,wc.lpszClassName,tooltip_title(),
                WS_POPUP,0,0,0,0,window_,nullptr,wc.hInstance,this);
            if(!tooltip_) return;
        }
        apply_tooltip_opacity();
        layout_tooltip(true); tooltip_visible_=IsWindowVisible(tooltip_)!=FALSE;
    }
    // The hidden popup is layered only while translucent, so an opaque
    // tooltip keeps ordinary painting.
    void apply_tooltip_opacity() {
        if(!tooltip_) return;
        if(style_.rounded_corners) {
            ensure_tooltip_layered(true,true);
            return;
        }
        const bool layered=style_.tooltip_alpha<255;
        ensure_tooltip_layered(false,layered);
        if(layered) SetLayeredWindowAttributes(tooltip_,0,BYTE(style_.tooltip_alpha),LWA_ALPHA);
    }
    void refresh_tooltip(int row) {
        if(!tooltip_visible_ || !tooltip_ || tooltip_compact_ || (!style_.selected_tooltips && row>=0 && row!=hover_row_) || hover_row_<0 || hover_row_>=count()) return;
        viewport_tooltip_request request; request.row=hover_row_; notify(&request.hdr,viewport_tooltip_info);
        if(request.text.empty()) { hide_tooltip(); return; }
        if(request.text==tooltip_text_) return;
        tooltip_text_=std::move(request.text);
        layout_tooltip(false);
    }
    int group_header_hit(POINT point) const {
        const auto bounds=body();
        if(!PtInRect(&bounds,point)) return -1;
        const int visual=group_layout_.at(point.y-bounds.top+scroll_.displayed);
        return visual>=0 && group_layout_.slots[visual].line>=0?group_layout_.slots[visual].group:-1;
    }
    void playback_clock() {
        const auto range=group_layout_.visible(scroll_.displayed,page());
        const bool needed=!suspended_ && !paused_ && playing_row_>=0 && slot(playing_row_)>=range.first && slot(playing_row_)<range.second && IsWindowVisible(window_);
        if (needed) {
            const auto now=GetTickCount64();
            if (!play_timer_running_) {
                play_started_=now;
                play_timer_running_=SetTimer(window_,playback_timer,playback_interval_ms,nullptr)!=0;
            }
            // Use elapsed seconds so delayed timer messages cannot shift the phase.
            play_phase_=((now-play_started_)/playback_interval_ms)%2!=0;
        }
        if (!needed && play_timer_running_) { KillTimer(window_,playback_timer); play_timer_running_=false; play_phase_=false; }
    }
    RECT client() const { RECT r{}; GetClientRect(window_, &r); return r; }
    RECT body() const { auto r = client(); r.right=std::max(0L,r.right-scrollbar_width_); r.top = std::min(r.bottom, LONG(style_.header_height)); return r; }
    int text_area_right() const { return std::max(0L, client().right - scrollbar_reserve_); }
    RECT overlay_sb_rect() const {
        const auto r=body();
        return {std::max(r.left,LONG(r.right-scrollbar_reserve_)),r.top,r.right,r.bottom};
    }
    bool in_overlay_scrollbar(POINT pt) const {
        if(!overlay_sb_active_ || suspended_) return false;
        const RECT r=overlay_sb_rect();
        return pt.x>=r.left && pt.x<r.right && pt.y>=r.top && pt.y<r.bottom;
    }
    void invalidate_overlay_scrollbar() {
        if(!redraw_ || !overlay_sb_active_) return;
        const RECT r=overlay_sb_rect();
        if(r.right>r.left && r.bottom>r.top) InvalidateRect(window_,&r,FALSE);
    }
    void set_overlay_sb_target(double target) {
        overlay_sb_target_=std::clamp(target,0.0,1.0);
        if(std::abs(overlay_sb_expand_-overlay_sb_target_)<0.001) {
            overlay_sb_expand_=overlay_sb_target_;
            if(overlay_sb_anim_running_) { KillTimer(window_,overlay_sb_anim_timer); overlay_sb_anim_running_=false; }
            invalidate_overlay_scrollbar();
            return;
        }
        if(!overlay_sb_anim_running_) {
            overlay_sb_anim_tick_=GetTickCount64();
            overlay_sb_anim_running_=SetTimer(window_,overlay_sb_anim_timer,16,nullptr)!=0;
            if(!overlay_sb_anim_running_) { overlay_sb_expand_=overlay_sb_target_; invalidate_overlay_scrollbar(); }
        }
    }
    void tick_overlay_sb_anim() {
        if(!overlay_sb_active_) {
            KillTimer(window_,overlay_sb_anim_timer); overlay_sb_anim_running_=false;
            overlay_sb_expand_=overlay_sb_target_=0.0; return;
        }
        const auto now=GetTickCount64();
        const double dt=std::clamp(double(now-overlay_sb_anim_tick_),1.0,64.0);
        overlay_sb_anim_tick_=now;
        const double duration=overlay_sb_target_>overlay_sb_expand_?120.0:160.0;
        const double step=dt/duration;
        if(overlay_sb_target_>overlay_sb_expand_) overlay_sb_expand_=std::min(overlay_sb_target_,overlay_sb_expand_+step);
        else overlay_sb_expand_=std::max(overlay_sb_target_,overlay_sb_expand_-step);
        if(std::abs(overlay_sb_expand_-overlay_sb_target_)<0.001) {
            overlay_sb_expand_=overlay_sb_target_;
            KillTimer(window_,overlay_sb_anim_timer);
            overlay_sb_anim_running_=false;
        }
        invalidate_overlay_scrollbar();
    }
    void cancel_overlay_scrollbar(bool release_capture=true) {
        const bool was_pressed=overlay_sb_model_.pressed!=scrollbar_part::none;
        overlay_sb_model_.cancel(); overlay_sb_repeat_=false;
        if(window_) KillTimer(window_,overlay_sb_repeat_timer);
        if(release_capture && was_pressed && window_ && GetCapture()==window_) ReleaseCapture();
        if(was_pressed && overlay_sb_active_ && !overlay_sb_hovered_ && overlay_sb_target_>0.0)
            SetTimer(window_,overlay_sb_collapse_timer,300,nullptr);
        if(was_pressed) invalidate_overlay_scrollbar();
    }
    void overlay_sb_scroll_to(double target) {
        if(suspended_) return;
        cancel_edit(); hide_tooltip(); scroll_.cancel_inertia(); scroll_.to(target); animate();
    }
    void update_overlay_sb_hover(POINT pt) {
        if(!overlay_sb_active_) return;
        const RECT r=overlay_sb_rect();
        const bool inside=!suspended_ && pt.x>=r.left && pt.x<r.right && pt.y>=r.top && pt.y<r.bottom;
        const int local_y=inside?int(pt.y-r.top):-1;
        overlay_sb_pointer_=local_y;
        const auto next_part=inside?overlay_sb_model_.hit(local_y):scrollbar_part::none;
        if(inside) {
            KillTimer(window_,overlay_sb_collapse_timer);
            overlay_sb_hovered_=true;
            set_overlay_sb_target(1.0);
            clear_special_hover(); clear_search_link_hover(); hide_tooltip();
        } else if(overlay_sb_hovered_) {
            overlay_sb_hovered_=false;
            if(overlay_sb_model_.pressed==scrollbar_part::none) SetTimer(window_,overlay_sb_collapse_timer,300,nullptr);
        }
        if(next_part!=overlay_sb_hover_) {
            overlay_sb_hover_=next_part;
            invalidate_overlay_scrollbar();
        }
    }
    void ensure_overlay_sb_arrows(int radius,double stroke,COLORREF ink,COLORREF hot) {
        if(overlay_sb_arrows_[0] && overlay_sb_arrow_radius_==radius &&
           std::abs(overlay_sb_arrow_stroke_-stroke)<0.01 &&
           overlay_sb_arrow_ink_==ink && overlay_sb_arrow_hot_==hot) return;
        for(auto& old:overlay_sb_arrows_) {
            if(old) {
                auto it=bitmaps_.find(old.get());
                if(it!=bitmaps_.end()) { bitmap_bytes_-=it->second.pixels->bgra.size(); bitmaps_.erase(it); }
            }
        }
        overlay_sb_arrow_radius_=radius;
        overlay_sb_arrow_stroke_=stroke;
        overlay_sb_arrow_ink_=ink;
        overlay_sb_arrow_hot_=hot;
        overlay_sb_arrows_[0]=chevron_icon(radius,stroke,false,ink);
        overlay_sb_arrows_[1]=chevron_icon(radius,stroke,true,ink);
        overlay_sb_arrows_[2]=chevron_icon(radius,stroke,false,hot);
        overlay_sb_arrows_[3]=chevron_icon(radius,stroke,true,hot);
    }
    void draw_overlay_scrollbar(HDC dc) {
        if(!overlay_sb_active_) return;
        const RECT r=overlay_sb_rect();
        if(r.right<=r.left || r.bottom<=r.top) return;
        const double t=std::clamp(overlay_sb_expand_,0.0,1.0);
        const double ease=t*t*(3.0-2.0*t);
        const float track_w=float(r.right-r.left), track_h=float(r.bottom-r.top);
        const float track_r=std::min(track_w,track_h)/2.0f;
        const COLORREF track_bg=mix(style_.row,style_.text,12);
        // Semi-transparent overlay track appears only while hovered/expanded.
        if(ease>0.01) {
            const unsigned track_alpha=unsigned(std::lround(ease*192.0));
            fill_rounded(dc,r,track_r,track_bg,track_alpha);
        }
        // Up/down arrows disappear completely when collapsed to the narrow bar.
        if(ease>0.05 && overlay_sb_model_.arrow>0 && (r.bottom-r.top)>=2*overlay_sb_model_.arrow) {
            const RECT up{r.left,r.top,r.right,r.top+overlay_sb_model_.arrow};
            const RECT down{r.left,r.bottom-overlay_sb_model_.arrow,r.right,r.bottom};
            const int radius=std::max(2,std::min(overlay_sb_metrics_.expanded_width/4,overlay_sb_model_.arrow/4));
            const double stroke=scrollbar_glyph_weight(overlay_sb_metrics_.expanded_width,style_.thick_icon_strokes);
            ensure_overlay_sb_arrows(radius,stroke,style_.text,style_.text);
            for(int dir=0;dir<2;++dir) {
                const scrollbar_part part=dir==0?scrollbar_part::up:scrollbar_part::down;
                const RECT& box=dir==0?up:down;
                const bool pressed=overlay_sb_model_.pressed==part && overlay_sb_hover_==part;
                const bool hot=!suspended_ && overlay_sb_hover_==part;
                if(pressed || hot) {
                    const float box_r=std::min(float(box.right-box.left),float(box.bottom-box.top))/2.0f;
                    fill_rounded(dc,box,box_r,style_.text,
                        unsigned(std::lround(ease*(pressed?85.0:45.0))));
                }
                const auto& glyph=overlay_sb_arrows_[size_t((pressed?2:0)+dir)];
                if(glyph) {
                    const float gx=std::round(float(box.left+box.right-int(glyph->width))/2.0f);
                    const float gy=std::round(float(box.top+box.bottom-int(glyph->height))/2.0f);
                    const float glyph_opacity=float(ease*(suspended_?0.25:pressed?0.95:hot?0.85:0.65));
                    draw_image(glyph,gx,gy,float(glyph->width),float(glyph->height),dc,glyph_opacity);
                }
            }
        }
        const auto tr=compute_overlay_thumb(overlay_sb_model_,overlay_sb_metrics_,int(r.right),int(r.top),ease);
        const RECT thumb{tr.left,tr.top,tr.right,tr.bottom};
        if(thumb.right>thumb.left && thumb.bottom>thumb.top) {
            const bool pressed=overlay_sb_model_.pressed==scrollbar_part::thumb;
            const bool hot=!suspended_ && overlay_sb_hover_==scrollbar_part::thumb;
            const unsigned thumb_alpha=overlay_scrollbar_thumb_alpha(suspended_,pressed,hot,ease);
            const float thumb_r=std::min(float(thumb.right-thumb.left),float(thumb.bottom-thumb.top))/2.0f;
            fill_rounded(dc,thumb,thumb_r,style_.text,thumb_alpha);
        }
    }
    int page() const { const auto r = body(); return std::max(0L, r.bottom - r.top); }
    int count() const { return static_cast<int>(selected_.size()); }
    static D2D1_COLOR_F color(COLORREF c) { return D2D1::ColorF(GetRValue(c)/255.f, GetGValue(c)/255.f, GetBValue(c)/255.f); }
    void invalidate_body() { if (redraw_) { const auto r = body(); InvalidateRect(window_, &r, FALSE); } }
    RECT row_rect(int row) const {
        auto r = body();
        const double top=style_.header_height+group_layout_.top(slot(row))-scroll_.displayed;
        r.top = static_cast<LONG>(std::clamp(std::floor(top), double(LONG_MIN), double(LONG_MAX-style_.row_height-1)));
        r.bottom = static_cast<LONG>(std::clamp(std::ceil(top+style_.row_height), double(LONG_MIN), double(LONG_MAX)));
        return r;
    }
    void invalidate_row(int row) {
        if (!redraw_ || row < 0 || row >= count()) return;
        const auto bounds = body(), row_bounds = row_rect(row);
        RECT clipped{};
        if (IntersectRect(&clipped, &bounds, &row_bounds)) InvalidateRect(window_, &clipped, FALSE);
    }
    // Async metadata/cover producers use this path: one invalidation per frame.
    void queue_dirty(int row) {
        if(row<0 || row==edit_row_) cancel_edit();
        refresh_tooltip(row);
        if (row < 0) { cache_.clear(); dirty_ = body(); }
        else {
            cache_.erase(row);
            const auto r = row_rect(row), bounds = body(); RECT clipped{};
            if (!IntersectRect(&clipped, &r, &bounds)) return;
            if (dirty_pending_) { RECT joined{}; UnionRect(&joined, &dirty_, &clipped); dirty_ = joined; }
            else dirty_ = clipped;
        }
        if (!dirty_pending_ && !SetTimer(window_, dirty_timer, 16, nullptr)) {
            if (redraw_) InvalidateRect(window_, &dirty_, FALSE);
            return;
        }
        dirty_pending_ = true;
    }
    LRESULT notify(NMHDR* hdr, UINT code) {
        hdr->hwndFrom = window_; hdr->idFrom = GetDlgCtrlID(window_); hdr->code = code;
        return SendMessageW(GetParent(window_), WM_NOTIFY, hdr->idFrom, reinterpret_cast<LPARAM>(hdr));
    }
    void selection_changed() {
        hide_tooltip();
        if (!redraw_) return;
        NMLISTVIEW change{}; change.iItem = -1; change.uChanged = LVIF_STATE;
        notify(&change.hdr, LVN_ITEMCHANGED);
        if (accessible_) NotifyWinEvent(EVENT_OBJECT_SELECTIONWITHIN, window_, OBJID_CLIENT, CHILDID_SELF);
    }
    void focus(int row) {
        const int old = focus_; focus_ = row;
        invalidate_row(old); invalidate_row(focus_);
        if (accessible_ && redraw_ && row>=0) NotifyWinEvent(EVENT_OBJECT_FOCUS,window_,OBJID_CLIENT,row+1);
    }
    void select(int row, bool control, bool shift) {
        if (row < 0 || row >= count()) return;
        int first_dirty=count(), last_dirty=-1;
        auto set = [&](int i, bool value) {
            if ((selected_[i]!=0)==value) return;
            selected_[i]=value; first_dirty=std::min(first_dirty,i); last_dirty=std::max(last_dirty,i);
        };
        if (shift) {
            if (anchor_ < 0) anchor_ = focus_ >= 0 ? focus_ : row;
            const int first = std::min(anchor_, row), last = std::max(anchor_, row);
            for (int i = 0; i < count(); ++i) set(i,(i>=first && i<=last) || (control && selected_[i]));
        } else {
            for (int i = 0; i < count(); ++i) set(i,i==row ? (control ? !selected_[i] : true) : (control && selected_[i]));
            anchor_ = row;
        }
        if (last_dirty>=first_dirty && redraw_) {
            RECT changed=row_rect(first_dirty), last=row_rect(last_dirty), clipped{}, bounds=body();
            changed.bottom=last.bottom;
            if (IntersectRect(&clipped,&changed,&bounds)) InvalidateRect(window_,&clipped,FALSE);
        }
        focus(row); selection_changed();
    }
    int hit(POINT point) const {
        const auto r = body();
        if (point.x < r.left || point.x >= r.right) return -1;
        if (point.y < r.top || point.y >= r.bottom) return -1;
        const int visual=group_layout_.at(point.y-r.top+scroll_.displayed);
        return visual>=0?group_layout_.slots[visual].track:-1;
    }
    int content_width() const {
        int width = 0;
        for (int i = 0; i < Header_GetItemCount(header_); ++i) {
            HDITEMW item{}; item.mask = HDI_WIDTH; Header_GetItem(header_, i, &item); width += item.cxy;
        }
        return width;
    }
    void sync_scrollbar() {
        scrollbar_.position(scroll_.target);
        if(overlay_sb_active_) {
            const int old_top=overlay_sb_model_.thumb_top();
            const auto prev_hover=overlay_sb_hover_;
            overlay_sb_model_.position=std::clamp(scroll_.target,0.0,overlay_sb_model_.maximum());
            overlay_sb_hover_=!suspended_ && overlay_sb_hovered_?overlay_sb_model_.hit(overlay_sb_pointer_):scrollbar_part::none;
            if(old_top!=overlay_sb_model_.thumb_top() || prev_hover!=overlay_sb_hover_) invalidate_overlay_scrollbar();
        }
    }
    void rebuild_group_layout(bool force=false) {
        unsigned artwork_rows=0;
        // Every group uses the panel's shared artwork columns and placement.
        if(!groups_.empty() && !groups_.front().artwork_in_header) {
            const auto& group=groups_.front();
            for(const int column:{group.cover?group.cover_column:-1,group.artist_art?group.artist_column:-1}) {
                if(column<0 || column>=Header_GetItemCount(header_)) continue;
                HDITEMW item{}; item.mask=HDI_WIDTH;
                if(Header_GetItem(header_,column,&item))
                    artwork_rows=std::max(artwork_rows,unsigned((std::max(0,item.cxy)+style_.row_height-1)/style_.row_height));
            }
        }
        if(!force && artwork_rows==group_artwork_rows_) return;
        group_artwork_rows_=artwork_rows;
        std::vector<group_band> bands; bands.reserve(groups_.size());
        for(const auto& group:groups_) {
            auto band=group.band;
            if(!group.collapsed && !group.artwork_in_header && band.count<artwork_rows)
                band.padding=std::max(band.padding,unsigned(artwork_rows-band.count));
            bands.push_back(band);
        }
        group_layout_.row_height=style_.row_height; group_layout_.line_height=line_height();
        group_layout_.build(selected_.size(),bands,style_.group_header_rows);
        hide_tooltip(); drop_slot_=-1;
    }
    void layout() {
        if (!redraw_ || laying_out_ || !header_) return;
        laying_out_ = true;
        const int old_width=text_area_right();
        rebuild_group_layout();
        const double content=group_layout_.content();
        // Never create a native horizontal bar: temporary column overflow while
        // resizing/refitting must not change the client height or flash nonclient UI.
        const auto bounds=client();
        const bool scrollable=style_.show_scrollbar && content>page() && page()>0;
        if(style_.thin_scrollbar) {
            overlay_sb_metrics_=compute_overlay_scrollbar_metrics(style_.scrollbar_dpi);
            scrollbar_width_=0;
            overlay_sb_active_=scrollable;
            scrollbar_reserve_=overlay_sb_active_?std::min(overlay_sb_metrics_.expanded_width,int(bounds.right)):0;
        } else {
            const int thickness=scrollbar_control::metric(SM_CXVSCROLL,style_.scrollbar_dpi);
            scrollbar_width_=scrollable?std::min(thickness,int(bounds.right)):0;
            scrollbar_reserve_=scrollbar_width_;
            if(overlay_sb_active_) {
                cancel_overlay_scrollbar();
                KillTimer(window_,overlay_sb_anim_timer); KillTimer(window_,overlay_sb_collapse_timer);
                overlay_sb_anim_running_=false; overlay_sb_active_=false;
                overlay_sb_hovered_=false; overlay_sb_hover_=scrollbar_part::none; overlay_sb_pointer_=-1;
                overlay_sb_expand_=overlay_sb_target_=0.0;
            }
        }
        horizontal_=0;
        scroll_.extent(content,page());
        const auto r=client();
        SetWindowPos(header_,nullptr,-horizontal_,0,std::max(content_width(),int(bounds.right)+horizontal_),
            style_.header_height,SWP_NOZORDER|SWP_NOACTIVATE);
        scrollbar_.layout(r.right-scrollbar_width_,r.bottom,scrollbar_width_,std::min(int(r.bottom),style_.header_height),
            scrollbar_control::metric(SM_CYVSCROLL,style_.scrollbar_dpi),content,page(),scroll_.target,style_.row_height,scrollbar_width_>0);
        if(overlay_sb_active_) {
            const int inset=std::min(int(r.bottom),style_.header_height);
            const int length=std::max(0,int(r.bottom)-inset);
            if(length!=overlay_sb_model_.length || overlay_sb_metrics_.expanded_width!=overlay_sb_model_.width ||
               content!=overlay_sb_model_.content || page()!=overlay_sb_model_.page) {
                cancel_overlay_scrollbar();
            }
            overlay_sb_model_.geometry(length,overlay_sb_metrics_.expanded_width,overlay_sb_metrics_.arrow_height,
                content,page(),scroll_.target);
        } else if(style_.thin_scrollbar) {
            cancel_overlay_scrollbar();
            KillTimer(window_,overlay_sb_anim_timer); KillTimer(window_,overlay_sb_collapse_timer);
            overlay_sb_anim_running_=false; overlay_sb_hovered_=false; overlay_sb_hover_=scrollbar_part::none; overlay_sb_pointer_=-1;
            overlay_sb_expand_=overlay_sb_target_=0.0;
        }
        if(target_) {
            const auto next=D2D1::SizeU(std::max(1L,r.right),std::max(1L,r.bottom));
            const auto current=target_->GetPixelSize();
            // Even Resize to the same size invalidates the retained back buffer.
            // Column changes and horizontal scrolling do not resize the viewport.
            if(current.width!=next.width || current.height!=next.height) {
                if(FAILED(target_->Resize(next))) discard_target();
                invalidate_body();
            }
        }
        laying_out_ = false;
        if(old_width!=text_area_right()) { NMHDR changed{}; notify(&changed,viewport_width_changed); }
    }
    void animate() {
        if (scroll_.moving()) hide_tooltip();
        sync_scrollbar();
        if (scroll_.moving() && !last_frame_) {
            last_frame_ = GetTickCount64();
            if (!SetTimer(window_, frame_timer, 16, nullptr)) {
                scroll_.reset(scroll_.target); last_frame_ = 0; invalidate_body();
            }
        }
    }
    void stop_timer() { KillTimer(window_, frame_timer); last_frame_ = 0; }
    void reveal(int row,bool center=false) {
        if (row < 0 || row >= count()) return;
        const double top=group_layout_.top(slot(row)), height=page();
        if (top < scroll_.target || top+style_.row_height > scroll_.target+height) {
            if (center && height > style_.row_height) scroll_.to(top-(height-style_.row_height)/2.0);
            else if (top < scroll_.target) scroll_.to(top);
            else scroll_.to(top+style_.row_height-height);
        }
        animate();
    }
    // Group header lines can be shorter or taller than track rows.
    int line_height() const { return style_.group_line_height>0?style_.group_line_height:style_.row_height; }
    // With extra lines, the automatic row height, or a shorter row's own:
    // the icons' band, and the lines' halves before their fonts are measured
    // (see place_lines()).
    int content_height() const {
        return style_.extra_line && style_.extra_line_height>0?std::min(style_.row_height,style_.extra_line_height):style_.row_height;
    }
    // Where a track row's text goes, from the row's top: the box each line
    // is centered in, and the band the State, Rating and Mood icons are
    // centered in. Without extra lines, one line fills the row.
    struct row_lines { float top1=0, height1=0, top2=0, height2=0, band_top=0, band_height=0; };
    // With extra lines, the two lines are set as in a paragraph, the second
    // line's box right below the first's, and placed by their characters:
    // from the top of the first line's to the bottom of the second line's.
    // In a row of the automatic height or less, that text is centered on the
    // row's cover, which is the cover margin inside the row's top and bottom,
    // so it starts a little below the cover's top and ends a little above its
    // bottom; a row too short for both lines centers them as far as their
    // boxes fit. In a taller row the text moves down only until it is as far
    // below the cover's top as the lines' characters are apart, like a page
    // margin (or stays where the automatic height put it, if lower), and the
    // rest of the row stays below it, as in MusicBee. Covers, the selection
    // and the focus outline still fill the row.
    row_lines place_lines(const line_metrics& metrics) const {
        const float row=float(style_.row_height);
        row_lines lines; lines.height1=lines.band_height=row;
        if(!style_.extra_line) return lines;
        const int content=content_height();
        const float h1=metrics.primary, h2=metrics.secondary;
        if(h1<=0 || h2<=0) { // No font measured yet: the halves themselves.
            const float half=float((content+1)/2);
            lines.height1=half; lines.top2=half; lines.height2=float(content)-half; lines.band_height=float(content);
            return lines;
        }
        // The characters' height, from the first line's top, and the space
        // between the first line's characters and the second's.
        const float text=h1+metrics.ink2_bottom-metrics.ink, gap=std::max(0.f,h1+metrics.ink2-metrics.ink_bottom);
        const float margin=float(std::min(style_.cover_margin,std::max(0,(style_.row_height-1)/2)));
        const float inset=std::min((row-2*margin-text)/2,std::max(gap,(float(content)-2*margin-text)/2));
        const float t1=std::clamp(margin+inset-metrics.ink,0.f,std::max(0.f,row-h1-h2)), t2=t1+h1;
        // Boxes up to a quarter line taller above and below, within the row,
        // keep a taller fallback font from being clipped; each line stays
        // centered at its place.
        const float s1=std::min(std::floor(h1/4),std::max(0.f,std::floor(t1)));
        const float s2=std::min(std::floor(h2/4),std::max(0.f,std::floor(row-t2-h2)));
        lines.top1=t1-s1; lines.height1=h1+2*s1; lines.top2=t2-s2; lines.height2=h2+2*s2;
        // The icons are centered on the characters, in a band as tall as the
        // automatic height where the row has room, so they keep their size.
        const float band=std::min(row,std::max(h1+h2,float(content)));
        const float middle=t1+(metrics.ink+h1+metrics.ink2_bottom)/2;
        lines.band_top=std::clamp(middle-band/2,0.f,row-band); lines.band_height=band;
        return lines;
    }
    // The lines for the renderer that paints: GDI with a DC, else Direct2D.
    row_lines text_lines(HDC dc) const { return place_lines(dc?gdi_lines_:direct_lines_); }
    // The typing search banner (draw_search_overlay()): centered in the view,
    // two rows and at least 40 pixels tall, inset by the pad at the sides.
    int search_banner_pad() const { return std::max(4,style_.padding*2); }
    int search_banner_height() const { return std::min(page(),std::max(40,style_.row_height*2)); }
    // The top of the view at a scroll position: the track row there, or the
    // group whose header is there, and the fraction of that row (or the header
    // lines) above the position. Artwork padding counts from the group's last
    // track. A position past the content uses the last slot.
    viewport_scroll_anchor anchor_at(double position) const {
        viewport_scroll_anchor anchor;
        const auto& slots=group_layout_.slots;
        if(slots.empty()) return anchor;
        int visual=group_layout_.at(std::max(0.0,position));
        if(visual<0) visual=int(slots.size())-1;
        const auto& entry=slots[size_t(visual)];
        const double into=(position-group_layout_.top(size_t(visual)))/group_layout_.height(size_t(visual));
        if(entry.track>=0) { anchor.row=entry.track; anchor.offset=into; }
        else if(entry.line>=0) { anchor.group=entry.group; anchor.offset=entry.line+into; }
        else {
            size_t above=size_t(visual);
            while(above>0 && slots[above].track<0 && slots[above].line<0) --above;
            if(slots[above].track>=0) { anchor.row=slots[above].track; anchor.offset=(position-group_layout_.top(above))/style_.row_height; }
            else if(entry.group>=0 && size_t(entry.group)<group_layout_.group_slots.size()) {
                anchor.group=entry.group;
                anchor.offset=(position-group_layout_.top(group_layout_.group_slots[size_t(entry.group)]))/line_height();
            }
        }
        return anchor;
    }
    // The scroll position that puts an anchor at the top, or -1 if it is gone.
    double anchor_position(const viewport_scroll_anchor& anchor) const {
        if(anchor.group>=0 && size_t(anchor.group)<group_layout_.group_slots.size())
            return std::max(0.0,group_layout_.top(group_layout_.group_slots[size_t(anchor.group)])+anchor.offset*line_height());
        if(anchor.row>=0 && anchor.row<count()) return std::max(0.0,group_layout_.top(slot(anchor.row))+anchor.offset*style_.row_height);
        return -1;
    }
    void vertical(WPARAM wp) {
        scroll_.cancel_inertia();
        switch (LOWORD(wp)) {
        case SB_LINEUP: scroll_.by(-style_.row_height); break;
        case SB_LINEDOWN: scroll_.by(style_.row_height); break;
        case SB_PAGEUP: scroll_.by(-page()); break;
        case SB_PAGEDOWN: scroll_.by(page()); break;
        case SB_TOP: scroll_.to(0); break;
        case SB_BOTTOM: scroll_.to(scroll_.maximum); break;
        }
        animate();
    }

    void discard_target() { background_bitmap_={}; bitmaps_.clear(); derived_covers_.clear(); bitmap_bytes_=0; brush_.Reset(); target_.Reset(); tooltip_dc_brush_.Reset(); tooltip_dc_target_.Reset(); }
    void reset_text() {
        cancel_edit(); cache_.clear(); text_format_.Reset(); extra_text_format_.Reset(); queue_text_format_.Reset();
        for(auto& format:group_text_formats_) format.Reset();
        hide_tooltip();
    }
    void rebuild_extra_font() {
        if(extra_font_) { DeleteObject(extra_font_); extra_font_=nullptr; }
        if(!font_) return;
        LOGFONTW lf{}; GetObjectW(font_,sizeof(lf),&lf);
        if(!style_.extra_line_full_font) lf.lfHeight=MulDiv(lf.lfHeight,9,10);
        extra_font_=CreateFontIndirectW(&lf);
    }
    void reset_group_fonts() {
        for(size_t i=0;i<group_fonts_.size();++i) {
            if(group_fonts_[i]) { DeleteObject(group_fonts_[i]); group_fonts_[i]=nullptr; }
            if(!font_) continue;
            LOGFONTW lf{}; GetObjectW(font_,sizeof(lf),&lf);
            // The main font already includes DPI/zoom. Apply the point delta
            // at that same scale for both GDI and DirectWrite.
            const LONG height=std::max(1L,std::abs(lf.lfHeight)+MulDiv(style_.group_fonts[i].size_offset,int(style_.scrollbar_dpi),72));
            lf.lfHeight=lf.lfHeight>0?height:-height;
            lf.lfWeight=style_.group_fonts[i].bold?FW_BOLD:FW_NORMAL;
            group_fonts_[i]=CreateFontIndirectW(&lf);
        }
    }
    // How far the selected font's characters reach above and below the
    // baseline: from the top of a capital H, or of a Chinese character when
    // the font has one, whichever is higher, down to the baseline, or the
    // bottom of that Chinese character when it is lower. Without glyph
    // outlines, the font's em box stands in for them.
    static ink_extent glyph_extent(HDC dc,const TEXTMETRICW& font) {
        int top=-1, bottom=0;
        const MAT2 identity{{0,1},{0,0},{0,0},{0,1}};
        for(wchar_t ch:{L'H',L'\u56FD'}) {
            WORD glyph=0; GLYPHMETRICS metrics{};
            if(GetGlyphIndicesW(dc,&ch,1,&glyph,GGI_MARK_NONEXISTING_GLYPHS)==GDI_ERROR || glyph==0xffff) continue;
            if(GetGlyphOutlineW(dc,ch,GGO_METRICS,&metrics,0,nullptr,&identity)==GDI_ERROR) continue;
            top=std::max(top,int(metrics.gmptGlyphOrigin.y));
            bottom=std::max(bottom,int(metrics.gmBlackBoxY)-int(metrics.gmptGlyphOrigin.y));
        }
        return {top>0?top:int(font.tmAscent-font.tmInternalLeading),bottom};
    }
    // GDI's line heights for extra-line rows, and where each line's
    // characters start and end below its top.
    void measure_lines() {
        if(!font_) return;
        HDC dc=GetDC(window_); if(!dc) return;
        const auto old=SelectObject(dc,font_);
        TEXTMETRICW primary{}, secondary{}; GetTextMetricsW(dc,&primary);
        ink_[0]=glyph_extent(dc,primary);
        SelectObject(dc,extra_font_?extra_font_:font_); GetTextMetricsW(dc,&secondary);
        ink_[1]=glyph_extent(dc,secondary);
        SelectObject(dc,old); ReleaseDC(window_,dc);
        gdi_lines_={float(primary.tmHeight),float(secondary.tmHeight),
            float(primary.tmAscent-ink_[0].above),float(primary.tmAscent+ink_[0].below),
            float(secondary.tmAscent-ink_[1].above),float(secondary.tmAscent+ink_[1].below)};
    }
    bool ensure_text_formats() {
        if (!text_factory_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(text_factory_.GetAddressOf())))) return false;
        if (!text_format_) {
            LOGFONTW lf{}; GetObjectW(font_, sizeof(lf), &lf);
            if (FAILED(text_factory_->CreateTextFormat(lf.lfFaceName[0] ? lf.lfFaceName : L"Segoe UI", nullptr,
                static_cast<DWRITE_FONT_WEIGHT>(lf.lfWeight ? lf.lfWeight : FW_NORMAL),
                lf.lfItalic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                float(std::max(1L,std::abs(lf.lfHeight))), L"", &text_format_))) return false;
            text_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            text_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (FAILED(text_factory_->CreateTextFormat(lf.lfFaceName[0]?lf.lfFaceName:L"Segoe UI",nullptr,
                static_cast<DWRITE_FONT_WEIGHT>(lf.lfWeight?lf.lfWeight:FW_NORMAL),lf.lfItalic?DWRITE_FONT_STYLE_ITALIC:DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,float(std::max(1L,std::abs(lf.lfHeight)))*(style_.extra_line_full_font?1.0f:.9f),L"",&extra_text_format_))) { text_format_.Reset(); return false; }
            extra_text_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            extra_text_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            // Each format's line height, and where its baseline puts the
            // characters' top and bottom (ink_, measured with GDI at the same
            // sizes).
            auto line=[&](IDWriteTextFormat* format,DWRITE_LINE_METRICS& metrics) {
                ComPtr<IDWriteTextLayout> layout; UINT32 count=0;
                return SUCCEEDED(text_factory_->CreateTextLayout(L"H",1,format,4096,4096,&layout)) &&
                    SUCCEEDED(layout->GetLineMetrics(&metrics,1,&count)) && count==1;
            };
            DWRITE_LINE_METRICS primary{}, secondary{};
            if(line(text_format_.Get(),primary) && line(extra_text_format_.Get(),secondary))
                direct_lines_={primary.height,secondary.height,primary.baseline-float(ink_[0].above),primary.baseline+float(ink_[0].below),
                    secondary.baseline-float(ink_[1].above),secondary.baseline+float(ink_[1].below)};
            else direct_lines_=gdi_lines_;
        }
        if (!queue_text_format_) {
            LOGFONTW lf{}; GetObjectW(queue_font_?queue_font_:font_,sizeof(lf),&lf);
            if (FAILED(text_factory_->CreateTextFormat(lf.lfFaceName[0]?lf.lfFaceName:L"Segoe UI",nullptr,
                static_cast<DWRITE_FONT_WEIGHT>(lf.lfWeight?lf.lfWeight:FW_BOLD),
                lf.lfItalic?DWRITE_FONT_STYLE_ITALIC:DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,float(std::max(1L,std::abs(lf.lfHeight))),L"",&queue_text_format_))) return false;
            queue_text_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            queue_text_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        return true;
    }
    int measure_gdi_width(HDC dc,HFONT font,const std::wstring& text) const {
        if(!dc || text.empty()) return 0;
        const auto old=SelectObject(dc,font);
        RECT extent{};
        DrawTextW(dc,text.c_str(),int(text.size()),&extent,DT_LEFT|DT_SINGLELINE|DT_CALCRECT|DT_NOPREFIX);
        SelectObject(dc,old);
        return std::max(0,int(extent.right-extent.left));
    }
    int measure_dwrite_width(IDWriteTextFormat* format,const std::wstring& text) {
        if(text.empty() || !text_factory_ || !format) return 0;
        ComPtr<IDWriteTextLayout> layout;
        if(FAILED(text_factory_->CreateTextLayout(text.c_str(),static_cast<UINT32>(text.size()),format,65536.f,float(std::max(1,style_.row_height)),&layout))) return 0;
        DWRITE_TEXT_METRICS metrics{};
        if(FAILED(layout->GetMetrics(&metrics))) return 0;
        return int(std::ceil(std::max(metrics.width,metrics.widthIncludingTrailingWhitespace)));
    }
    int measure_column(const viewport_column_measure& query) {
        ensure_text_formats();
        if(query.state_column) {
            const auto lines=text_lines(nullptr); const int content=int(lines.band_height);
            const int gap=std::max(1,style_.padding/2), stroke=std::max(1,style_.padding/6);
            const int badge_height=std::min(content,queue_text_height_+2*stroke);
            int max_inside=std::min(std::max(style_.state_check_size,style_.state_play_size),content)+gap+badge_height;
            if(query.state_at && query.row_count>0) {
                HDC dc=GetDC(window_);
                const HFONT qfont=queue_font_?queue_font_:font_;
                std::wstring last_queue; int last_qw=0;
                for(size_t row=0;row<query.row_count;++row) {
                    bool playing=false; std::wstring queue;
                    query.state_at(row,playing,queue);
                    if(queue.empty()) continue;
                    int qw=last_qw;
                    if(queue!=last_queue) {
                        last_queue=queue;
                        qw=std::max(measure_gdi_width(dc,qfont,queue),measure_dwrite_width(queue_text_format_.Get(),queue));
                        last_qw=qw;
                    }
                    const int marker=playing?std::min(style_.state_play_size,content)+gap:0;
                    max_inside=std::max(max_inside,marker+qw+2*(gap+stroke));
                }
                if(dc) ReleaseDC(window_,dc);
            }
            return max_inside+2*style_.padding;
        }
        if(query.row_count==0 || !query.text_at) return 0;
        HDC dc=GetDC(window_);
        const HFONT sec_font=extra_font_?extra_font_:font_;
        struct candidate { int gdi; std::wstring text; };
        int max_p=0, max_s=0; std::wstring last_p, last_s;
        std::vector<candidate> cand_p, cand_s;
        auto record=[&](HFONT font,const std::wstring& text,std::wstring& last,int& best,std::vector<candidate>& list) {
            if(text.empty() || text==last) return;
            last=text;
            const int w=dc?measure_gdi_width(dc,font,text):int(text.size());
            if(w>=best*80/100) {
                best=std::max(best,w);
                list.push_back({w,text});
                if(list.size()>64) {
                    const int cutoff=best*80/100;
                    list.erase(std::remove_if(list.begin(),list.end(),[&](const candidate& c){return c.gdi<cutoff;}),list.end());
                    if(list.size()>32) {
                        std::nth_element(list.begin(),list.begin()+31,list.end(),[](const candidate& a,const candidate& b){return a.gdi>b.gdi;});
                        list.resize(32);
                    }
                }
            }
        };
        std::wstring primary, secondary;
        for(size_t row=0;row<query.row_count;++row) {
            primary.clear(); secondary.clear();
            query.text_at(row,primary,secondary);
            record(font_,primary,last_p,max_p,cand_p);
            if(style_.extra_line && !secondary.empty()) record(sec_font,secondary,last_s,max_s,cand_s);
        }
        if(dc) ReleaseDC(window_,dc);
        int max_text=std::max(max_p,max_s);
        for(const auto& c:cand_p) if(c.gdi>=max_p*80/100) max_text=std::max(max_text,measure_dwrite_width(text_format_.Get(),c.text));
        for(const auto& c:cand_s) if(c.gdi>=max_s*80/100) max_text=std::max(max_text,measure_dwrite_width(extra_text_format_.Get(),c.text));
        return max_text>0?max_text+2*style_.padding:0;
    }
    bool resources() {
        if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
        if (!ensure_text_formats()) return false;
        if (!target_) {
            const auto r = client();
            // Retained contents allow genuine dirty-rectangle paints.
            auto props = D2D1::RenderTargetProperties(); props.dpiX = props.dpiY = 96;
            if (FAILED(factory_->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(window_,
                D2D1::SizeU(std::max(1L,r.right),std::max(1L,r.bottom)), D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS), &target_))) return false;
            if (FAILED(target_->CreateSolidColorBrush(color(style_.text), &brush_))) { discard_target(); return false; }
        }
        if(!symmetric_) {
            // As in the tabs (tab_text_renderer): small text renders in natural
            // mode, which smooths only horizontally, and left round emoji with
            // stepped tops and bottoms.
            ComPtr<IDWriteRenderingParams> defaults;
            if(SUCCEEDED(text_factory_->CreateRenderingParams(&defaults)))
                text_factory_->CreateCustomRenderingParams(defaults->GetGamma(),defaults->GetEnhancedContrast(),0,
                    DWRITE_PIXEL_GEOMETRY_FLAT,DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,&symmetric_);
        }
        for(size_t i=0;i<group_text_formats_.size();++i) if(!group_text_formats_[i]) {
            LOGFONTW lf{}; GetObjectW(group_fonts_[i]?group_fonts_[i]:font_,sizeof(lf),&lf);
            auto& format=group_text_formats_[i];
            if (FAILED(text_factory_->CreateTextFormat(lf.lfFaceName[0]?lf.lfFaceName:L"Segoe UI",nullptr,
                static_cast<DWRITE_FONT_WEIGHT>(lf.lfWeight?lf.lfWeight:FW_NORMAL),lf.lfItalic?DWRITE_FONT_STYLE_ITALIC:DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,float(std::max(1L,std::abs(lf.lfHeight))),L"",&format))) return false;
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        return true;
    }
    std::vector<cached_cell>& cells(int row) {
        // Callers index the cells by header column. A paint nested in a column
        // insertion can find a row cached before it, so rebuild a stale row.
        const auto columns=static_cast<size_t>(std::max(0,Header_GetItemCount(header_)));
        auto found = cache_.find(row);
        if (found != cache_.end() && found->second.size()==columns) return found->second;
        std::vector<cached_cell> result(columns);
        for (int col = 0; col < static_cast<int>(result.size()); ++col) {
            NMLVDISPINFOW request{}; request.item.mask = LVIF_TEXT;
            request.item.iItem = row; request.item.iSubItem = col;
            notify(&request.hdr, LVN_GETDISPINFOW);
            if (request.item.pszText) result[col].text = request.item.pszText;
            viewport_cell_request extra; extra.row=row; extra.column=col; notify(&extra.hdr,viewport_cell_info);
            result[col].secondary=std::move(extra.secondary); result[col].state=extra.state_column; result[col].special=extra.special;
            result[col].cover=extra.cover; result[col].artist=extra.artist;
            result[col].primary_fields=extra.primary_fields; result[col].secondary_fields=extra.secondary_fields;
            result[col].primary_searchable=extra.primary_searchable; result[col].secondary_searchable=extra.secondary_searchable;
        }
        return cache_.insert_or_assign(row, std::move(result)).first->second;
    }
    struct column_geometry { RECT rect; int align; };
    void draw_row_cover(const cached_cell& cell,const column_geometry& column,int row,float y,HDC dc) {
        if(!groups_.empty()) return;
        const int width=column.rect.right-column.rect.left;
        const int margin=std::min(style_.cover_margin,std::max(0,(std::min(width,style_.row_height)-1)/2));
        if(width<=0 || column.rect.right<=0 || column.rect.left>=body().right) return;
        viewport_cover_request request; request.row=row; request.artist=cell.artist;
        request.size=unsigned(std::max(1,std::min(width,style_.row_height)-2*margin));
        notify(&request.hdr,viewport_row_cover);
        draw_cover(request.pixels,cell.artist,float(column.rect.left+margin),y+margin,width-2*margin,style_.row_height-2*margin,dc);
    }
    std::vector<column_geometry> geometry() const {
        std::vector<column_geometry> result;
        for (int i = 0; i < Header_GetItemCount(header_); ++i) {
            RECT r{}; Header_GetItemRect(header_, i, &r); OffsetRect(&r, -horizontal_, 0);
            HDITEMW item{}; item.mask = HDI_FORMAT; Header_GetItem(header_, i, &item);
            result.push_back({r, item.fmt & HDF_JUSTIFYMASK});
        }
        return result;
    }
    star_geometry icon_geometry(const column_geometry& g,special_column kind) const {
        const int width=std::max(0L,g.rect.right-g.rect.left-2*style_.padding);
        const int pitch=std::max(icon_pitch_,std::max(1,style_.padding*3));
        if(kind==special_column::rating) return stars(g.rect.left+style_.padding,width,style_.rating_pitch,g.align);
        auto result=stars(g.rect.left+style_.padding,std::min(width,pitch),pitch,0);
        result.left+=g.align==HDF_RIGHT?std::max(0,width-pitch):g.align==HDF_CENTER?std::max(0,width-pitch)/2:0;
        return result;
    }
    void cancel_edit() {
        const int old=edit_row_; edit_row_=edit_column_=-1; edit_moved_=false;
        if(old>=0) { invalidate_row(old); if(GetCapture()==window_) ReleaseCapture(); }
    }
    bool begin_edit(POINT pt) {
        const int row=hit(pt); if(row<0) return false;
        const auto columns=geometry(); auto& values=cells(row);
        for(size_t col=0;col<columns.size();++col) {
            const auto& g=columns[col]; auto& cell=values[col];
            if(pt.x<g.rect.left || pt.x>=g.rect.right || cell.special==special_column::none) continue;
            const int value=icon_geometry(g,cell.special).hit(pt.x);
            // Blank space in a special cell still consumes the click.
            if(!value) return true;
            const auto text=parse_colors(cell.text).text;
            clear_special_hover();
            edit_row_=row; edit_column_=int(col); edit_moved_=false;
            edit_initial_=cell.special==special_column::rating?rating_value(text):int(mood_value(text));
            edit_value_=cell.special==special_column::rating?value:1-edit_initial_;
            SetCapture(window_); invalidate_row(row); return true;
        }
        return false;
    }
    void move_edit(POINT pt) {
        if(edit_row_<0) return;
        const auto columns=geometry();
        if(edit_column_<0 || size_t(edit_column_)>=columns.size()) { cancel_edit(); return; }
        auto& cell=cells(edit_row_)[edit_column_];
        if(cell.special!=special_column::rating || hit(pt)!=edit_row_) return;
        const int value=icon_geometry(columns[edit_column_],cell.special).hit(pt.x);
        if(value && value!=edit_value_) { edit_value_=value; edit_moved_=true; invalidate_row(edit_row_); }
    }
    void finish_edit(POINT pt) {
        if(edit_row_<0) return;
        move_edit(pt); if(edit_row_<0) return;
        const auto columns=geometry(); const auto kind=cells(edit_row_)[edit_column_].special;
        const bool commit=hit(pt)==edit_row_ && icon_geometry(columns[edit_column_],kind).hit(pt.x)>0;
        viewport_special_request request; request.row=edit_row_; request.column=edit_column_;
        request.value=kind==special_column::rating && !edit_moved_ && edit_value_==edit_initial_?0:edit_value_;
        cancel_edit(); // Release capture before a host command can pump messages.
        if(commit) notify(&request.hdr,viewport_special_edit);
    }
    void draw_special(cached_cell& cell,const column_geometry& column,int row,float y,COLORREF foreground,HDC dc,COLORREF background) {
        const auto parsed=parse_colors(cell.text);
        const bool heart=cell.special==special_column::mood;
        const auto default_accent=style_.focus;
        const auto accent=parsed.runs.empty()?default_accent:COLORREF(resolve_color(parsed.runs.front(),default_accent,background,style_.focus));
        const auto g=icon_geometry(column,cell.special);
        const int value=edit_row_==row && edit_column_>=0 && &cell==&cells(row)[edit_column_]?edit_value_:
            cell.special==special_column::rating?rating_value(parsed.text):int(mood_value(parsed.text));
        const int icon_size=heart?style_.mood_icon_size:style_.rating_icon_size;
        const auto lines=text_lines(dc); const int band=int(lines.band_height);
        const int hover_val=edit_row_<0 && row==hover_row_ && hover_special_col_>=0 && &cell==&cells(row)[hover_special_col_]?hover_special_value_:0;
        for(int i=0;i<g.count;++i) {
            const bool filled=i<value;
            const auto slot_style=special_slot_style(heart,filled,i,hover_val);
            const bool dot=!heart && !slot_style.draw_accent && style_.rating_dots;
            const int base_size=std::clamp(std::min({dot?style_.rating_dot_size:icon_size,heart?g.pitch:icon_size,band}),1,256);
            const int max_enlarged=std::max(base_size,std::min(int(column.rect.right-column.rect.left),band));
            const unsigned size=unsigned(std::clamp(slot_style.enlarge?std::min(max_enlarged,std::max(base_size+2,int(std::lround(base_size*1.15f)))):base_size,1,256));
            const uint64_t shape=dot?5:heart?1:0;
            // Whole physical pixels keep Direct2D from resampling stars during
            // smooth scrolling. The click/drag slots remain unchanged.
            const float x=float(g.left+i*g.pitch+(g.pitch-int(size))/2);
            const float top=std::floor(y+lines.band_top+(band-int(size))/2+.5f);
            // Shift is in quarter pixels: the shadow's offset is baked into its
            // bitmap, so all layers share the same whole-pixel origin.
            auto layer=[&](COLORREF ink,unsigned opacity,unsigned shift=0) {
                const uint64_t key=uint64_t(ink)|(uint64_t(size)<<24)|(shape<<40)|(uint64_t(opacity)<<48)|(uint64_t(shift)<<56);
                auto found=special_icons_.find(key);
                if(found==special_icons_.end()) {
                    if(special_icons_.size()>=64) special_icons_.clear();
                    found=special_icons_.emplace(key,dot?rating_dot_icon(size,ink,opacity):special_icon(heart,size,ink,opacity,shift/4.0)).first;
                }
                draw_image(found->second,x,top,float(size),float(size),dc);
            };
            if(slot_style.draw_base) layer(foreground,heart?0x16:(dot?0x60:0x20));
            if(slot_style.draw_shadow)
                layer(RGB(0,0,0),40,unsigned(std::clamp(std::lround(style_.rating_shadow_offset*4),1L,255L)));
            if(slot_style.draw_accent)
                layer(accent,slot_style.accent_alpha);
        }
    }
    void prune_cache(int first, int end) {
        const int margin = std::max(8, end-first);
        for (auto it = cache_.begin(); it != cache_.end();) {
            if (it->first < first-margin || it->first >= end+margin) it = cache_.erase(it);
            else ++it;
        }
    }
    void state_label(cached_cell& value,const viewport_row_request& info,bool selected) {
        if (!value.state) return;
        std::wstring label=info.playing ? (info.paused || play_phase_?L"▷":L"▶") : selected && info.queue.empty()?L"✓":L"";
        if (!info.queue.empty()) { if(!label.empty()) label+=L" "; label+=info.queue; }
        if (label!=value.text) { value.text=std::move(label); value.layout.Reset(); value.queue_text_width=-1; }
    }
    void draw_line(const std::wstring& input,ComPtr<IDWriteTextLayout>& layout,IDWriteTextFormat* format,
                   int width,float height,int alignment,float x,float y,COLORREF foreground,bool highlight=true,COLORREF background=CLR_INVALID,bool underline=false) {
        if(background==CLR_INVALID) background=style_.row;
        const bool colored=input.find_first_of(L"\x01\x02\x03")!=std::wstring::npos;
        const auto parsed=colored?parse_colors(input):colored_text{}; const auto& text=colored?parsed.text:input;
        if (!layout && SUCCEEDED(text_factory_->CreateTextLayout(text.c_str(),static_cast<UINT32>(text.size()),format,float(width),height,&layout))) {
            layout->SetTextAlignment(alignment==HDF_RIGHT?DWRITE_TEXT_ALIGNMENT_TRAILING:alignment==HDF_CENTER?DWRITE_TEXT_ALIGNMENT_CENTER:DWRITE_TEXT_ALIGNMENT_LEADING);
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(text_factory_->CreateEllipsisTrimmingSign(format,&ellipsis))) {
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0}; layout->SetTrimming(&trim,ellipsis.Get());
            }
        }
        if(layout) {
            // Layouts outlive render targets: never retain a target-owned brush in a layout.
            layout->SetDrawingEffect(nullptr,{0,static_cast<UINT32>(text.size())});
            layout->SetUnderline(underline?TRUE:FALSE,{0,static_cast<UINT32>(text.size())});
            if(highlight) for(const auto& match:search_matches(text,search_.terms)) {
                UINT32 count=0;
                layout->HitTestTextRange(UINT32(match.start),UINT32(match.length),x,y,nullptr,0,&count);
                std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
                if(count && SUCCEEDED(layout->HitTestTextRange(UINT32(match.start),UINT32(match.length),x,y,metrics.data(),count,&count))) {
                    brush_->SetColor(color(search_.color));
                    for(const auto& rect:metrics) if(!rect.isTrimmed && rect.isText) {
                        const float left=std::max(x,rect.left),right=std::min(x+width,rect.left+rect.width);
                        const float top=std::max(y,rect.top),bottom=std::min(y+height,rect.top+rect.height);
                        if(right>left && bottom>top) target_->FillRectangle(D2D1::RectF(left,top,right,bottom),brush_.Get());
                    }
                }
            }
        }
        std::vector<ComPtr<ID2D1SolidColorBrush>> run_brushes;
        if(layout) for(const auto& run:parsed.runs) {
            ComPtr<ID2D1SolidColorBrush> ink;
            if(SUCCEEDED(target_->CreateSolidColorBrush(color(COLORREF(resolve_color(run,foreground,background,style_.focus))),&ink))) {
                layout->SetDrawingEffect(ink.Get(),{UINT32(run.start),UINT32(run.length)}); run_brushes.push_back(ink);
            }
        }
        ComPtr<ID2D1SolidColorBrush> highlighted;
        if(layout && highlight && !search_.terms.empty() && SUCCEEDED(target_->CreateSolidColorBrush(color(highlight_text()),&highlighted)))
            for(const auto& match:search_matches(text,search_.terms)) layout->SetDrawingEffect(highlighted.Get(),{UINT32(match.start),UINT32(match.length)});
        brush_->SetColor(color(foreground));
        if (layout) draw_layout(text,layout.Get(),x,y);
        if(layout) {
            layout->SetDrawingEffect(nullptr,{0,static_cast<UINT32>(text.size())});
            if(underline) layout->SetUnderline(FALSE,{0,static_cast<UINT32>(text.size())});
        }
    }
    // Text that can include emoji: surrogate pairs (most emoji), the symbol
    // blocks from arrows to the miscellaneous symbols and arrows, and the
    // emoji variation selector.
    static bool may_have_color_glyphs(const std::wstring& text) {
        return std::any_of(text.begin(),text.end(),[](wchar_t ch) {
            return (ch>=0xd800 && ch<=0xdbff) || (ch>=0x2190 && ch<=0x2bff) || ch==0xfe0f ||
                ch==0x3030 || ch==0x303d || ch==0x3297 || ch==0x3299;
        });
    }
    // Emoji and other color glyphs draw in color, as in the tabs, instead of
    // as their one-color outlines. They take a second pass with both-axis
    // smoothing (see symmetric_), on the same glyph positions; the rest of
    // the text keeps the default rendering.
    void draw_layout(const std::wstring& text,IDWriteTextLayout* layout,float x,float y) {
        const auto options=D2D1_DRAW_TEXT_OPTIONS_CLIP|D2D1_DRAW_TEXT_OPTIONS_NO_SNAP|D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT;
        color_run_finder emoji; ComPtr<ID2D1SolidColorBrush> hidden;
        if(symmetric_ && may_have_color_glyphs(text)) layout->Draw(nullptr,&emoji,0,0);
        if(!emoji.ranges.empty() && FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0,0.f),&hidden))) emoji.ranges.clear();
        if(emoji.ranges.empty()) { target_->DrawTextLayout(D2D1::Point2F(x,y),layout,brush_.Get(),options); return; }
        for(const auto& range:emoji.ranges) layout->SetDrawingEffect(hidden.Get(),range);
        target_->DrawTextLayout(D2D1::Point2F(x,y),layout,brush_.Get(),options);
        layout->SetDrawingEffect(hidden.Get(),{0,UINT32(text.size())});
        for(const auto& range:emoji.ranges) layout->SetDrawingEffect(brush_.Get(),range);
        target_->SetTextRenderingParams(symmetric_.Get());
        target_->DrawTextLayout(D2D1::Point2F(x,y),layout,brush_.Get(),options);
        target_->SetTextRenderingParams(nullptr);
    }
    void draw_state(cached_cell& value,const viewport_row_request& info,bool selected,
                    const column_geometry& column,float y,COLORREF foreground,COLORREF background,HDC dc) {
        const int left=column.rect.left+style_.padding, right=column.rect.right-style_.padding;
        const int width=right-left; if(width<=0) return;
        const bool queued=!info.queue.empty();
        const bool symbol=info.playing || (selected && info.queue.empty());
        const bool badge=queued || !symbol;
        // Without a queue number the badge is an empty check box: a square of
        // the badge height, which shrinks with a narrow column but stays square.
        const bool check_box=badge && !queued;
        // Centered in the band of the row's lines (see text_lines()).
        const auto lines=text_lines(dc); const int content=int(lines.band_height);
        y+=lines.band_top;
        const int size=std::min(info.playing?style_.state_play_size:style_.state_check_size,content);
        const int gap=std::max(1,style_.padding/2);
        const int stroke=std::max(1,style_.padding/6);
        const int badge_height=std::min(content,queue_text_height_+2*stroke);
        const HFONT queue_font=queue_font_?queue_font_:font_;
        int queue_width=0;
        if(queued) {
            // Measure with the renderer that will draw the queue text. GDI's
            // integer advances can be narrower than DirectWrite's fractional
            // advances, making even "01" ellipsize in an otherwise wide cell.
            if(dc) {
                auto old=SelectObject(dc,queue_font); RECT extent{};
                DrawTextW(dc,info.queue.c_str(),int(info.queue.size()),&extent,DT_LEFT|DT_SINGLELINE|DT_CALCRECT|DT_NOPREFIX);
                SelectObject(dc,old); queue_width=int(extent.right-extent.left);
            } else {
                if(value.queue_text_width<0) {
                    ComPtr<IDWriteTextLayout> measured;
                    if(SUCCEEDED(text_factory_->CreateTextLayout(info.queue.c_str(),static_cast<UINT32>(info.queue.size()),
                        queue_text_format_.Get(),float(width),float(content),&measured))) {
                        DWRITE_TEXT_METRICS metrics{};
                        if(SUCCEEDED(measured->GetMetrics(&metrics))) value.queue_text_width=int(std::ceil(metrics.widthIncludingTrailingWhitespace));
                    }
                }
                queue_width=std::max(0,value.queue_text_width);
            }
        }
        const int marker=symbol?std::min(size,width):0;
        const int spacing=marker && badge?std::min(gap,std::max(0,width-marker)):0;
        const int available=std::max(0,width-marker-spacing);
        int inset=queued?std::min(gap+stroke,available/2):0;
        // Give up decorative padding before trimming a number that still fits
        // between the border strokes (especially "01" in a narrow column).
        if(queued && queue_width<=available-2*stroke) inset=std::min(inset,(available-queue_width)/2);
        const int text_width=std::min(queue_width,std::max(0,available-2*inset));
        const int badge_width=check_box?std::min(badge_height,available):queued?text_width+2*inset:0;
        const int total=marker+spacing+badge_width;
        const int x=left+(column.align==HDF_RIGHT?width-total:column.align==HDF_CENTER?(width-total)/2:0);
        if(badge_width>0) {
            const int height=check_box?badge_width:badge_height;
            const LONG top=LONG(std::round(y+(content-height)/2.f));
            const RECT box{x+marker+spacing,top,x+total,top+height};
            if(selected) {
                // Draw non-overlapping strips so the translucent corners have
                // the same opacity as the sides in both renderers.
                const LONG edge=std::min({LONG(stroke),(box.right-box.left)/2,(box.bottom-box.top)/2});
                if(edge>0) {
                    tint(dc,{box.left,box.top,box.right,box.top+edge},foreground,0x77);
                    tint(dc,{box.left,box.bottom-edge,box.right,box.bottom},foreground,0x77);
                    tint(dc,{box.left,box.top+edge,box.left+edge,box.bottom-edge},foreground,0x77);
                    tint(dc,{box.right-edge,box.top+edge,box.right,box.bottom-edge},foreground,0x77);
                }
            } else tint(dc,box,style_.text,0x08);
        }
        if(marker) {
            const unsigned kind=info.playing?(info.paused || play_phase_?2:1):0;
            const uint64_t key=uint64_t(foreground)|(uint64_t(marker)<<24)|(uint64_t(kind+2)<<40);
            auto found=special_icons_.find(key);
            if(found==special_icons_.end()) {
                if(special_icons_.size()>=64) special_icons_.clear();
                found=special_icons_.emplace(key,raster_state_icon(kind,marker,foreground)).first;
            }
            draw_image(found->second,float(x),y+(content-marker)/2.f,float(marker),float(marker),dc);
        }
        if(queued && text_width>0) {
            const int text_x=x+marker+spacing+inset;
            const auto ink=selected || info.playing?foreground:mix(background,foreground,0xbb);
            if(dc) {
                RECT rect{text_x,LONG(y),text_x+text_width,LONG(y)+content};
                const auto old_font=SelectObject(dc,queue_font); SetTextColor(dc,ink);
                DrawTextW(dc,info.queue.c_str(),int(info.queue.size()),&rect,DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
                SelectObject(dc,old_font);
            } else {
                // State layouts contain queue text only; the glyph is drawn above.
                if(value.width!=text_width) { value.layout.Reset(); value.width=text_width; }
                draw_line(info.queue,value.layout,queue_text_format_.Get(),text_width,content,HDF_LEFT,
                    float(text_x),y,ink,false);
            }
        }
    }
    COLORREF highlight_text() const {
        const auto c=search_.color;
        return 299*GetRValue(c)+587*GetGValue(c)+114*GetBValue(c)>=128000?RGB(0,0,0):RGB(255,255,255);
    }
    void draw_gdi_line(HDC dc,const std::wstring& input,RECT rect,UINT flags,bool highlight=true,COLORREF background=CLR_INVALID,bool underline=false) {
        if(background==CLR_INVALID) background=style_.row;
        const bool colored=input.find_first_of(L"\x01\x02\x03")!=std::wstring::npos;
        const auto parsed=colored?parse_colors(input):colored_text{}; const auto& text=colored?parsed.text:input;
        // Ask GDI for the actual ellipsized string so hidden matches and the
        // ellipsis itself are never highlighted. Extra capacity is required by GDI.
        std::vector<wchar_t> display(text.begin(),text.end()); display.resize(text.size()+5,0);
        RECT measured=rect;
        DrawTextExW(dc,display.data(),int(text.size()),&measured,flags|DT_MODIFYSTRING,nullptr);
        std::wstring shown(display.data());
        size_t visible=shown.size();
        if(shown!=text && visible>=3 && shown.substr(visible-3)==L"...") visible-=3;
        SIZE size{}; GetTextExtentPoint32W(dc,shown.c_str(),int(shown.size()),&size);
        const int x=(flags&DT_RIGHT)?rect.right-size.cx:(flags&DT_CENTER)?rect.left+(rect.right-rect.left-size.cx)/2:rect.left;
        const auto foreground=GetTextColor(dc);
        for(const auto& run:parsed.runs) {
            const auto end=std::min(visible,run.start+run.length); if(run.start>=end) continue;
            SIZE a{},b{}; GetTextExtentPoint32W(dc,shown.c_str(),int(run.start),&a); GetTextExtentPoint32W(dc,shown.c_str(),int(end),&b);
            const int saved=SaveDC(dc); IntersectClipRect(dc,std::max<LONG>(rect.left,x+a.cx),rect.top,std::min<LONG>(rect.right,x+b.cx),rect.bottom);
            SetTextColor(dc,COLORREF(resolve_color(run,foreground,background,style_.focus)));
            DrawTextW(dc,text.c_str(),int(text.size()),&rect,flags); RestoreDC(dc,saved);
        }
        if(highlight && !search_.terms.empty()) {
            for(const auto& match:search_matches(shown.substr(0,visible),search_.terms)) {
                SIZE start{},end{};
                GetTextExtentPoint32W(dc,shown.c_str(),int(match.start),&start);
                GetTextExtentPoint32W(dc,shown.c_str(),int(match.start+match.length),&end);
                RECT mark{x+start.cx,rect.top+(rect.bottom-rect.top-size.cy)/2,x+end.cx,rect.top+(rect.bottom-rect.top+size.cy)/2};
                RECT clipped{}; if(!IntersectRect(&clipped,&mark,&rect)) continue;
                const int saved=SaveDC(dc); IntersectClipRect(dc,clipped.left,clipped.top,clipped.right,clipped.bottom);
                SetDCBrushColor(dc,search_.color); FillRect(dc,&clipped,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                SetTextColor(dc,highlight_text());
                DrawTextW(dc,text.c_str(),int(text.size()),&rect,flags);
                RestoreDC(dc,saved);
            }
            SetTextColor(dc,foreground);
        }
        if(underline && size.cx>0) {
            TEXTMETRICW tm{}; GetTextMetricsW(dc,&tm);
            const LONG line_top=rect.top+(rect.bottom-rect.top-size.cy)/2;
            const LONG uy=std::clamp(line_top+tm.tmAscent+1,rect.top,std::max(rect.top,rect.bottom-1));
            RECT urect{std::max<LONG>(rect.left,x),uy,std::min<LONG>(rect.right,x+size.cx),uy+1};
            if(urect.right>urect.left) {
                SetDCBrushColor(dc,foreground);
                FillRect(dc,&urect,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
    }
    void draw_search_overlay(HDC dc) {
        const bool is_typing=!search_.overlay.empty();
        if(!is_typing && search_.notice.empty()) return;
        const auto bounds=body(); const int pad=search_banner_pad(), height=search_banner_height();
        RECT rect{bounds.left+pad,(bounds.top+bounds.bottom-height)/2,bounds.right-pad,(bounds.top+bounds.bottom+height)/2};
        if(rect.right<=rect.left || height<=0) return;
        const std::wstring label=is_typing?(search_.overlay+(search_.found?L"":L" — No match")):search_.notice;
        const auto bg=mix(style_.row,style_.text,25);
        LOGFONTW lf{}; GetObjectW(font_,sizeof(lf),&lf);
        if(is_typing) {
            lf.lfHeight=-std::max(20L,std::abs(lf.lfHeight)*2); lf.lfWeight=FW_SEMIBOLD;
        } else {
            lf.lfHeight=-std::max(13L,std::abs(lf.lfHeight)*5/4); lf.lfWeight=FW_NORMAL;
        }
        if(dc) {
            if(!is_typing && style_.rounded_corners) {
                fill_rounded(dc,rect,float(std::max(4,style_.padding)),bg,240);
            } else {
                SetDCBrushColor(dc,bg); FillRect(dc,&rect,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            HFONT large=CreateFontIndirectW(&lf); auto old=SelectObject(dc,large?large:font_);
            SetTextColor(dc,style_.text); InflateRect(&rect,-pad,0);
            DrawTextW(dc,label.c_str(),int(label.size()),&rect,DT_CENTER|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
            SelectObject(dc,old); if(large) DeleteObject(large);
        } else {
            if(!is_typing && style_.rounded_corners) {
                fill_rounded(nullptr,rect,float(std::max(4,style_.padding)),bg,240);
            } else {
                brush_->SetColor(color(bg)); target_->FillRectangle(D2D1::RectF(float(rect.left),float(rect.top),float(rect.right),float(rect.bottom)),brush_.Get());
            }
            ComPtr<IDWriteTextFormat> format;
            if(SUCCEEDED(text_factory_->CreateTextFormat(lf.lfFaceName[0]?lf.lfFaceName:L"Segoe UI",nullptr,
                is_typing?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,float(-lf.lfHeight),L"",&format))) {
                format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                ComPtr<IDWriteTextLayout> layout;
                draw_line(label,layout,format.Get(),std::max(1,int(rect.right-rect.left)-2*pad),height,HDF_CENTER,float(rect.left+pad),float(rect.top),style_.text,false);
            }
        }
    }
    void draw_drop_marker(HDC dc) {
        if(drop_slot_<0) return;
        const auto bounds=body();
        const double scroll_y=std::floor(scroll_.displayed+.5);
        const int y=std::clamp(int(style_.header_height+group_layout_.top(size_t(drop_slot_))-scroll_y),int(bounds.top),std::max(int(bounds.top),int(bounds.bottom)-2));
        RECT line{bounds.left,y,bounds.right,y+std::max(2,style_.padding/2)};
        if(dc) { SetDCBrushColor(dc,style_.selection); FillRect(dc,&line,static_cast<HBRUSH>(GetStockObject(DC_BRUSH))); }
        else { brush_->SetColor(color(style_.selection)); target_->FillRectangle(D2D1::RectF(float(line.left),float(line.top),float(line.right),float(line.bottom)),brush_.Get()); }
    }
    void drop_hit(viewport_drop_position& result) {
        result.valid=false; result.row=result.group=-1; result.after=false;
        const auto bounds=body();
        if(suspended_ || !PtInRect(&bounds,result.point)) { drop_slot_=-1; invalidate_body(); return; }
        hide_tooltip();
        const auto now=GetTickCount64();
        if(result.scroll && now-drop_scroll_time_>=60) {
            const int edge=std::min(style_.row_height,page()/3);
            if(result.point.y<bounds.top+edge) { scroll_.by(-style_.row_height); animate(); }
            else if(result.point.y>=bounds.bottom-edge) { scroll_.by(style_.row_height); animate(); }
            drop_scroll_time_=now;
        }
        result.valid=true;
        const double offset=result.point.y-bounds.top+scroll_.displayed;
        const int visual=group_layout_.at(offset);
        int marker=int(visual_count());
        if(visual>=0 && visual<int(visual_count())) {
            const auto& entry=group_layout_.slots[visual];
            result.row=entry.track; result.group=entry.group;
            if(entry.track>=0) {
                result.after=offset-group_layout_.top(size_t(visual))>=style_.row_height/2.0;
                marker=visual+int(result.after);
            } else if(entry.line>=0) {
                // Split the whole header at its midpoint, including a partial
                // middle row when the header occupies three visual slots.
                const double header_offset=offset-group_layout_.top(group_layout_.group_slots[entry.group]);
                result.after=header_offset>=double(style_.group_header_rows)*line_height()/2;
                marker=visual-entry.line;
                if(result.after) {
                    marker=int(group_layout_.group_ends[entry.group]);
                }
            } else {
                result.after=true; marker=visual+1;
                while(marker<int(visual_count()) && group_layout_.slots[marker].group==entry.group &&
                    group_layout_.slots[marker].line==-1) ++marker;
            }
        }
        if(marker!=drop_slot_) { drop_slot_=marker; invalidate_body(); }
    }
    void paint(HDC print_dc = nullptr) {
        PAINTSTRUCT ps{}; const HDC dc=print_dc?print_dc:BeginPaint(window_,&ps);
        struct paint_guard { HWND w; PAINTSTRUCT* p; ~paint_guard(){if(p) EndPaint(w,p);} } guard{window_,print_dc?nullptr:&ps};
        if (!redraw_) return;
        const auto bounds=body(); if(bounds.bottom<=bounds.top || bounds.right<=0) return;
        wallpaper_={}; notify(&wallpaper_.hdr,viewport_background);
        if(!wallpaper_.pixels) background_bitmap_={};
        const auto columns=geometry(); const double scroll_y=std::floor(scroll_.displayed+.5);
        const auto range=group_layout_.visible(scroll_y,page());
        const int first=static_cast<int>(range.first),end=static_cast<int>(range.second); prune_cache(static_cast<int>(std::lower_bound(group_layout_.track_slots.begin(),group_layout_.track_slots.end(),range.first)-group_layout_.track_slots.begin()),
            static_cast<int>(std::lower_bound(group_layout_.track_slots.begin(),group_layout_.track_slots.end(),range.second)-group_layout_.track_slots.begin())); playback_clock();
        const bool fresh=!target_; bool drawn=!print_dc && resources();
        if (drawn) {
            const auto lines=text_lines(nullptr);
            target_->BeginDraw(); target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            RECT dirty=fresh?bounds:ps.rcPaint; IntersectRect(&dirty,&dirty,&bounds);
            target_->PushAxisAlignedClip(D2D1::RectF(float(dirty.left),float(dirty.top),float(dirty.right),float(dirty.bottom)),D2D1_ANTIALIAS_MODE_ALIASED);
            brush_->SetColor(color(style_.row)); target_->FillRectangle(D2D1::RectF(0,float(bounds.top),float(bounds.right),float(bounds.bottom)),brush_.Get());
            const bool wallpaper=draw_wallpaper(nullptr,bounds);
            for(int visual=first;visual<end;++visual) {
                const auto& entry=group_layout_.slots[visual]; const int row=entry.track;
                // Keep track rows, extra-line text, and group headers on one
                // shared physical-pixel grid so smooth scrolling never shimmers
                // or jumps text within rows.
                const float y=float(style_.header_height+group_layout_.top(size_t(visual))-scroll_y);
                if(row<0) { if(entry.line==0 || (entry.line>0 && visual==first)) draw_group(entry.group,float(style_.header_height+group_layout_.top(size_t(visual-entry.line))-scroll_y),nullptr); continue; }
                if(y+style_.row_height<=dirty.top || y>=dirty.bottom) continue;
                const auto info=row_info(row); const auto background=row_background(row,info),foreground=row_text(row,background,info);
                if(!wallpaper) { brush_->SetColor(color(background)); target_->FillRectangle(D2D1::RectF(0,y,float(bounds.right),y+style_.row_height),brush_.Get()); }
                else {
                    D2D1_COLOR_F overlay=color(selected_[row]?selection_color(info):style_.alternate);
                    overlay.a=selected_[row]?wallpaper_selection_alpha()/255.f:striped(info)?.12f:0.f;
                    brush_->SetColor(overlay); target_->FillRectangle(D2D1::RectF(0,y,float(bounds.right),y+style_.row_height),brush_.Get());
                }
                auto& values=cells(row);
                for(size_t col=0;col<columns.size();++col) {
                    const auto& g=columns[col]; const int width=g.rect.right-g.rect.left-2*style_.padding;
                    if(width<=0 || g.rect.right<=dirty.left || g.rect.left>=dirty.right) continue;
                    auto& value=values[col]; state_label(value,info,selected_[row]!=0);
                    if(value.state) { draw_state(value,info,selected_[row]!=0,g,y,foreground,background,nullptr); continue; }
                    if(value.cover) { draw_row_cover(value,g,row,y,nullptr); continue; }
                    if(value.special!=special_column::none) { draw_special(value,columns[col],row,y,foreground,nullptr,background); continue; }
                    if(value.width!=width) { value.layout.Reset(); value.secondary_layout.Reset(); value.width=width; }
                    const bool extra=style_.extra_line && !value.state;
                    const auto pbox=primary_line_box(lines,value);
                    const bool link_primary=style_.search_mode && hover_link_row_==row && hover_link_col_==int(col) && !hover_link_secondary_;
                    const bool link_secondary=style_.search_mode && hover_link_row_==row && hover_link_col_==int(col) && hover_link_secondary_;
                    draw_line(value.text,value.layout,text_format_.Get(),width,pbox.second,g.align,float(g.rect.left+style_.padding),y+pbox.first,foreground,search_highlight_field(value.primary_fields,search_.field),background,link_primary);
                    if(extra && !value.secondary.empty()) draw_line(value.secondary,value.secondary_layout,extra_text_format_.Get(),width,
                        lines.height2,g.align,float(g.rect.left+style_.padding),y+lines.top2,
                        info.playing?foreground:style_.derived_extra_color?mix(background,foreground,165):style_.secondary,search_highlight_field(value.secondary_fields,search_.field),background,link_secondary);
                }
                // The focus outline stays while focus is elsewhere, so the
                // focused row stays distinct from alternating rows of a similar
                // color (see the Focus outline opacity setting).
                if(row==focus_ && style_.focus_alpha) {
                    const auto border=row_focus_bounds(visual,bounds,columns);
                    if(border.second>border.first) {
                        brush_->SetColor(color(mix(background,style_.focus,style_.focus_alpha)));
                        target_->DrawRectangle(D2D1::RectF(float(border.first)+.5f,y+.5f,float(border.second)-.5f,y+style_.row_height-.5f),brush_.Get());
                    }
                }
            }
            draw_group_columns(range.first,range.second,columns,nullptr);
            draw_search_overlay(nullptr);
            draw_drop_marker(nullptr);
            draw_overlay_scrollbar(nullptr);
            target_->PopAxisAlignedClip(); if(FAILED(target_->EndDraw())) { discard_target(); drawn=false; invalidate_body(); }
        }
        if(!drawn) {
            HDC memory=CreateCompatibleDC(dc); HBITMAP bitmap=CreateCompatibleBitmap(dc,bounds.right,bounds.bottom);
            HGDIOBJ old_bitmap=bitmap && memory?SelectObject(memory,bitmap):nullptr; HDC out=old_bitmap?memory:dc;
            const int saved=SaveDC(out); IntersectClipRect(out,bounds.left,bounds.top,bounds.right,bounds.bottom); SetBkMode(out,TRANSPARENT);
            auto fill=[&](RECT rect,COLORREF c){SetDCBrushColor(out,c); FillRect(out,&rect,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));}; fill(bounds,style_.row);
            const auto lines=text_lines(out);
            const bool wallpaper=draw_wallpaper(out,bounds);
            for(int visual=first;visual<end;++visual) {
                const auto& entry=group_layout_.slots[visual]; const int row=entry.track;
                if(row<0) { if(entry.line==0 || (entry.line>0 && visual==first)) draw_group(entry.group,float(style_.header_height+group_layout_.top(size_t(visual-entry.line))-scroll_y),out); continue; }
                const LONG row_top=LONG(std::floor(style_.header_height+group_layout_.top(size_t(visual))-scroll_y+.5));
                RECT rect{bounds.left,row_top,bounds.right,row_top+style_.row_height};
                const auto info=row_info(row); const auto background=row_background(row,info),foreground=row_text(row,background,info);
                if(!wallpaper) fill(rect,background);
                else if(selected_[row]) tint(out,rect,selection_color(info),wallpaper_selection_alpha());
                else if(striped(info)) tint(out,rect,style_.alternate,31);
                auto& values=cells(row);
                for(size_t col=0;col<columns.size();++col) {
                    auto& value=values[col]; state_label(value,info,selected_[row]!=0);
                    if(value.state) { draw_state(value,info,selected_[row]!=0,columns[col],float(rect.top),foreground,background,out); continue; }
                    if(value.cover) { draw_row_cover(value,columns[col],row,float(rect.top),out); continue; }
                    if(value.special!=special_column::none) { draw_special(value,columns[col],row,float(rect.top),foreground,out,background); continue; }
                    const bool extra=style_.extra_line && !value.state;
                    const auto pbox=primary_line_box(lines,value);
                    const bool link_primary=style_.search_mode && hover_link_row_==row && hover_link_col_==int(col) && !hover_link_secondary_;
                    const bool link_secondary=style_.search_mode && hover_link_row_==row && hover_link_col_==int(col) && hover_link_secondary_;
                    RECT cell{columns[col].rect.left+style_.padding,rect.top,columns[col].rect.right-style_.padding,rect.bottom};
                    if(extra) { cell.top=rect.top+LONG(std::floor(pbox.first)); cell.bottom=cell.top+LONG(std::lround(pbox.second)); }
                    if(cell.right<=cell.left) continue;
                    const UINT flags=DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|(columns[col].align==HDF_RIGHT?DT_RIGHT:columns[col].align==HDF_CENTER?DT_CENTER:DT_LEFT);
                    SelectObject(out,font_); SetTextColor(out,foreground); draw_gdi_line(out,value.text,cell,flags,search_highlight_field(value.primary_fields,search_.field),background,link_primary);
                    if(extra && !value.secondary.empty()) {
                        cell.top=rect.top+LONG(std::floor(lines.top2)); cell.bottom=cell.top+LONG(std::lround(lines.height2)); SelectObject(out,extra_font_?extra_font_:font_);
                        SetTextColor(out,info.playing?foreground:style_.derived_extra_color?mix(background,foreground,165):style_.secondary);
                        draw_gdi_line(out,value.secondary,cell,flags,search_highlight_field(value.secondary_fields,search_.field),background,link_secondary);
                    }
                }
                if(row==focus_ && style_.focus_alpha) {
                    const auto border=row_focus_bounds(visual,bounds,columns);
                    if(border.second>border.first) {
                        const auto old_pen=SelectObject(out,GetStockObject(DC_PEN)), old_brush=SelectObject(out,GetStockObject(NULL_BRUSH));
                        SetDCPenColor(out,mix(background,style_.focus,style_.focus_alpha)); Rectangle(out,border.first,rect.top,border.second,rect.bottom);
                        SelectObject(out,old_pen); SelectObject(out,old_brush);
                    }
                }
            }
            draw_group_columns(range.first,range.second,columns,out);
            draw_search_overlay(out);
            draw_drop_marker(out);
            draw_overlay_scrollbar(out);
            RestoreDC(out,saved);
            if(old_bitmap){BitBlt(dc,0,bounds.top,bounds.right,bounds.bottom-bounds.top,memory,0,bounds.top,SRCCOPY);SelectObject(memory,old_bitmap);}
            if(bitmap) DeleteObject(bitmap); if(memory) DeleteDC(memory);
        }
    }
    // When grouping spans artwork across leading or trailing displayed columns
    // (one or both of Cover and Artist Art), keep the row outline closed inside
    // the neighboring text/data columns; middle artwork columns keep the existing style.
    std::pair<int,int> row_focus_bounds(int visual,const RECT& bounds,const std::vector<column_geometry>& columns) const {
        int left=bounds.left, right=bounds.right;
        if(columns.size()<2 || visual<0 || size_t(visual)>=group_layout_.slots.size()) return {left,right};
        // Track slots carry group==-1 in group_geometry; locate the enclosing band via group_ends/group_slots.
        const auto found=std::upper_bound(group_layout_.group_ends.begin(),group_layout_.group_ends.end(),size_t(visual));
        if(found==group_layout_.group_ends.end()) return {left,right};
        const size_t group_index=size_t(found-group_layout_.group_ends.begin());
        if(group_index>=groups_.size() || group_index>=group_layout_.group_slots.size() || size_t(visual)<group_layout_.group_slots[group_index]) return {left,right};
        const auto& group=groups_[group_index];
        if(group.artwork_in_header || group.collapsed) return {left,right};
        std::vector<int> ordered; ordered.reserve(columns.size());
        for(size_t i=0;i<columns.size();++i) if(columns[i].rect.right>columns[i].rect.left) ordered.push_back(int(i));
        if(ordered.size()<2) return {left,right};
        std::stable_sort(ordered.begin(),ordered.end(),[&](int a,int b) {
            return columns[size_t(a)].rect.left<columns[size_t(b)].rect.left;
        });
        auto has_artwork=[&](int col) {
            return col>=0 && ((group.cover && group.cover_column==col) || (group.artist_art && group.artist_column==col));
        };
        size_t lead=0;
        while(lead<ordered.size() && has_artwork(ordered[lead])) ++lead;
        if(lead>=ordered.size()) return {left,right};
        size_t trail=ordered.size();
        while(trail>lead && has_artwork(ordered[trail-1])) --trail;
        if(lead>0) left=std::max(int(bounds.left),int(columns[size_t(ordered[lead-1])].rect.right));
        if(trail<ordered.size()) right=std::min(int(bounds.right),int(columns[size_t(ordered[trail])].rect.left));
        return {left,right};
    }
    void draw_group_columns(size_t first,size_t end,const std::vector<column_geometry>& columns,HDC dc) {
        const auto bounds=body();
        const auto first_group=std::upper_bound(group_layout_.group_ends.begin(),group_layout_.group_ends.end(),first);
        for(size_t index=size_t(first_group-group_layout_.group_ends.begin());
            index<groups_.size() && group_layout_.group_slots[index]<end;++index) {
            const auto& group=groups_[index];
            if(group.artwork_in_header || group.collapsed) continue;
            const double scroll_y=std::floor(scroll_.displayed+.5);
            const float y=float(style_.header_height+group_layout_.top(group_layout_.group_slots[index]+style_.group_header_rows)-scroll_y);
            const float bottom=float(style_.header_height+group_layout_.top(group_layout_.group_ends[index])-scroll_y);
            if(bottom<=bounds.top || y>=bounds.bottom) continue;
            for(int kind=0;kind<2;++kind) {
                if(kind==0?!group.cover:!group.artist_art) continue;
                const int column=kind==0?group.cover_column:group.artist_column;
                if(column<0 || size_t(column)>=columns.size()) continue;
                const auto& rect=columns[column].rect;
                const int width=rect.right-rect.left;
                RECT clip{std::max(bounds.left,rect.left),LONG(std::max(double(bounds.top),std::floor(double(y)))),
                    std::min(bounds.right,rect.right),LONG(std::min(double(bounds.bottom),std::round(double(bottom))))};
                if(clip.right<=clip.left || clip.bottom<=clip.top) continue;
                const int saved=dc?SaveDC(dc):0;
                if(dc) {
                    IntersectClipRect(dc,clip.left,clip.top,clip.right,clip.bottom);
                    SetDCBrushColor(dc,style_.row); FillRect(dc,&clip,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                } else {
                    target_->PushAxisAlignedClip(D2D1::RectF(float(clip.left),float(clip.top),float(clip.right),float(clip.bottom)),D2D1_ANTIALIAS_MODE_ALIASED);
                    brush_->SetColor(color(style_.row));
                    target_->FillRectangle(D2D1::RectF(float(clip.left),float(clip.top),float(clip.right),float(clip.bottom)),brush_.Get());
                }
                draw_wallpaper(dc,clip);
                // Paint after the rows so subsequent row backgrounds cannot
                // erase artwork spanning several tracks or blank padding.
                if(y+width>bounds.top) {
                    const int margin=std::min(style_.cover_margin,std::max(0,(width-1)/2));
                    viewport_group_request request; request.group=int(index); request.artist=kind==1;
                    request.size=unsigned(std::max(1,width-2*margin));
                    notify(&request.hdr,viewport_group_cover);
                    draw_cover(request.pixels,kind==1,float(rect.left+margin),y+margin,width-2*margin,width-2*margin,dc);
                }
                if(dc) RestoreDC(dc,saved); else target_->PopAxisAlignedClip();
            }
        }
    }
    void draw_group(int index,float y,HDC dc) {
        const auto& g=groups_[index]; const auto bounds=body();
        const int h=line_height(),p=style_.padding,height=h*int(style_.group_header_rows);
        // Translate the complete header on one physical-pixel grid. Fractional
        // origins change DirectWrite glyph coverage differently for each font;
        // independently truncated GDI rectangles also jump as they cross zero.
        // floor(x + .5) keeps the same rounding phase on either side of zero.
        y=std::floor(y+.5f);
        // Keep the text lines centered as one block: two lines in a two-row
        // header, and in a three-row (Larger) one without a third line, as
        // before three-line headers; three lines fill a three-row header.
        const int text_lines=style_.group_header_rows>=3 && g.third_line?3:2;
        const float text_y=y+(height-text_lines*h)/2;
        const int artwork_width=g.artwork_in_header?height*(int(g.cover)+int(g.artist_art)):0;
        const float left=float(artwork_width+p), right=float(text_area_right()-p);
        const int available=std::max(0,int(right-left)), left_width=available*2/3, right_width=available-left_width;
        const auto bg=mix(style_.row,style_.text,12);
        const auto primary=index==playing_group_?style_.focus:style_.text;
        const auto secondary=index==playing_group_?style_.focus:style_.secondary;
        // Two lines, or three in a three-row (Larger) header; each field has
        // its own font, and the third line the bottom line's color.
        const std::wstring lines[]={g.l1,g.r1,g.l2,g.r2,g.l3,g.r3};
        const int count=2*text_lines;
        bool image=false; // A background image or pseudo transparency shows through the header.
        if(dc) {
            RECT band{0,LONG(y),bounds.right,LONG(y+height)}; SetDCBrushColor(dc,bg);
            FillRect(dc,&band,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            if((image=draw_wallpaper(dc,band))) tint(dc,band,style_.row,36);
            for(int line=0;line<count;++line) {
                RECT r{LONG(left+(line%2?left_width:0)),LONG(text_y+(line/2)*h),LONG(line%2?right:left+left_width-p),LONG(text_y+(line/2+1)*h)};
                SelectObject(dc,group_fonts_[line]?group_fonts_[line]:font_);
                SetTextColor(dc,line<2?primary:secondary);
                const bool link=style_.search_mode && hover_link_group_==index && hover_link_slot_==line;
                if(r.right>r.left) draw_gdi_line(dc,lines[line],r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|(line%2?DT_RIGHT:DT_LEFT),search_highlight_field(g.fields[line],search_.field),bg,link);
            }
        } else {
            brush_->SetColor(color(bg)); target_->FillRectangle(D2D1::RectF(0,y,float(bounds.right),y+height),brush_.Get());
            RECT band{0,LONG(std::floor(y)),bounds.right,LONG(std::ceil(y+height))};
            if((image=draw_wallpaper(nullptr,band))) tint(nullptr,band,style_.row,36);
            for(int line=0;line<count;++line) {
                ComPtr<IDWriteTextLayout> layout;
                const bool link=style_.search_mode && hover_link_group_==index && hover_link_slot_==line;
                draw_line(lines[line],layout,group_text_formats_[line].Get(),
                    std::max(0,(line%2?right_width:left_width-p)),h,line%2?HDF_RIGHT:HDF_LEFT,
                    left+(line%2?left_width:0),text_y+(line/2)*h,line<2?primary:secondary,search_highlight_field(g.fields[line],search_.field),bg,link);
            }
        }
        for(int kind=0;g.artwork_in_header && kind<2;++kind) {
            if(kind==0?!g.cover:!g.artist_art) continue;
            const int offset=kind==0?0:height*int(g.cover);
            const int width=height;
            if(offset+width<=0 || offset>=bounds.right) continue;
            const int margin=std::min(style_.cover_margin,std::max(0,(width-1)/2));
            viewport_group_request request; request.group=index; request.artist=kind==1;
            request.size=unsigned(std::max(1,std::min(width,height)-2*margin));
            notify(&request.hdr,viewport_group_cover); auto pixels=request.pixels;
            draw_cover(pixels,kind==1,float(offset+margin),y+margin,width-2*margin,height-2*margin,dc);
        }
        // Use the same origin as the text, background and artwork. Draw last
        // so zero-margin artwork cannot cover the one-pixel separator. Over an
        // image it is a faint translucent tint of the text color, 16/255 (6%)
        // as in JSPlaylist, so the image shows through and the line stays
        // subtle; over the plain row it is an opaque 25% blend. A header at
        // the list's top edge has none: the column header has no bottom line,
        // and the line would extend it by a pixel left of the scrollbar.
        const LONG top=LONG(y);
        if(top<=bounds.top) return;
        const RECT line{bounds.left,top,bounds.right,top+1};
        if(!dc) target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        if(image) tint(dc,line,style_.text,16);
        else if(dc) {
            SetDCBrushColor(dc,mix(style_.row,style_.text,25));
            FillRect(dc,&line,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        } else {
            brush_->SetColor(color(mix(style_.row,style_.text,25)));
            target_->FillRectangle(D2D1::RectF(float(bounds.left),float(top),float(bounds.right),float(top+1)),brush_.Get());
        }
    }

    bool key(WPARAM key) {
        hide_tooltip();
        if (!count()) return false;
        const bool control=(GetKeyState(VK_CONTROL)&0x8000)!=0, shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        const int step=std::max(1,page()/style_.row_height);
        int row=focus_ < 0 ? 0 : focus_;
        switch(key) {
        case VK_UP: --row; break;
        case VK_DOWN: if (focus_>=0) ++row; break;
        case VK_PRIOR: row-=step; break;
        case VK_NEXT: row+=step; break;
        case VK_HOME: row=0; break;
        case VK_END: row=count()-1; break;
        case VK_SPACE: select(row,control,shift); return true;
        default: return false;
        }
        row=std::clamp(row,0,count()-1); scroll_.cancel_inertia();
        if (control && !shift) { focus(row); selection_changed(); }
        else select(row,control,shift);
        reveal(row); return true;
    }
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp) {
        switch(msg) {
        case WM_CREATE: {
            header_=CreateWindowExW(0,WC_HEADERW,L"",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS|HDS_BUTTONS|HDS_FULLDRAG,
                0,0,0,0,window_,nullptr,GetModuleHandleW(nullptr),nullptr);
            if (!header_) return -1;
            if(!scrollbar_.create(window_,[this](double target) {
                if(suspended_) return;
                cancel_edit(); hide_tooltip(); scroll_.cancel_inertia(); scroll_.to(target); animate();
            },[this](HDC dc,const RECT& bounds) {
                // Fetch independently of viewport paint order, in panel coordinates.
                viewport_background_request background; notify(&background.hdr,viewport_background);
                if(!background.pixels) return false;
                POINT origin{}; MapWindowPoints(scrollbar_.window(),window_,&origin,1);
                origin.x+=background.origin.x; origin.y+=background.origin.y;
                const int saved=SaveDC(dc); IntersectClipRect(dc,bounds.left,bounds.top,bounds.right,bounds.bottom);
                draw_surface_gdi(dc,*background.pixels,-origin.x,-origin.y);
                RestoreDC(dc,saved); return true;
            },[this] { if(!suspended_) { NMHDR request{}; notify(&request,viewport_show_playing); } })) return -1;
            GESTURECONFIG pan{GID_PAN,GC_PAN|GC_PAN_WITH_SINGLE_FINGER_VERTICALLY|GC_PAN_WITH_GUTTER,GC_PAN_WITH_INERTIA};
            SetGestureConfig(window_,0,1,&pan,sizeof(pan));
            return 0;
        }
        case WM_DESTROY:
            scrollbar_.destroy();
            cancel_overlay_scrollbar(false);
            KillTimer(window_,overlay_sb_anim_timer); KillTimer(window_,overlay_sb_collapse_timer); KillTimer(window_,overlay_sb_repeat_timer);
            overlay_sb_anim_running_=false;
            cancel_edit();
            stop_timer(); KillTimer(window_,drag_timer); KillTimer(window_,dirty_timer); KillTimer(window_,playback_timer);
            if (tooltip_) { DestroyWindow(tooltip_); tooltip_=nullptr; }
            if (extra_font_) { DeleteObject(extra_font_); extra_font_=nullptr; }
            for(auto& font:group_fonts_) if(font) { DeleteObject(font); font=nullptr; }
            if (queue_font_) { DeleteObject(queue_font_); queue_font_=nullptr; }
            if (accessible_) accessible_->disconnect();
            return 0;
        case WM_GETOBJECT:
            if (static_cast<LONG>(lp)==OBJID_CLIENT) {
                if (!accessible_) accessible_.Attach(new viewport_accessibility(window_));
                return LresultFromObject(IID_IAccessible,wp,accessible_.Get());
            }
            break;
        case viewport_access_action: {
            const int row=static_cast<int>(wp);
            if (suspended_ || row<0 || row>=count()) return FALSE;
            if (lp==-1) {
                select(row,false,false); NMITEMACTIVATE item{}; item.iItem=row; notify(&item.hdr,NM_DBLCLK);
            } else {
                if (lp&SELFLAG_TAKEFOCUS) { SetFocus(window_); focus(row); }
                if (lp&SELFLAG_TAKESELECTION) select(row,false,false);
                else if (lp&SELFLAG_EXTENDSELECTION) select(row,false,true);
                else {
                    if (lp&SELFLAG_ADDSELECTION) selected_[row]=true;
                    if (lp&SELFLAG_REMOVESELECTION) selected_[row]=false;
                    invalidate_row(row); selection_changed();
                }
                reveal(row);
            }
            return TRUE;
        }
        case viewport_drop_hit: drop_hit(*reinterpret_cast<viewport_drop_position*>(lp)); return 0;
        case viewport_drop_clear: drop_slot_=-1; invalidate_body(); return 0;
        case viewport_horizontal_offset: return horizontal_;
        case viewport_content_width: return text_area_right();
        case viewport_scrollbar_capture:
            if(overlay_sb_active_ && overlay_sb_model_.pressed!=scrollbar_part::none && GetCapture()==window_) {
                if(wp==VK_ESCAPE) cancel_overlay_scrollbar();
                return TRUE;
            }
            if(GetCapture()!=scrollbar_.window() || !scrollbar_.window()) return FALSE;
            if(wp==VK_ESCAPE) scrollbar_.cancel();
            return TRUE;
        case viewport_enqueue_query: return style_.enqueue_default;
        case playback_message:
            invalidate_row(playing_row_); playing_row_=static_cast<int>(wp); paused_=lp!=0;
            invalidate_row(playing_row_); playback_clock(); return 0;
        case playing_group_message:
            if(playing_group_!=static_cast<int>(wp)) { playing_group_=static_cast<int>(wp); invalidate_body(); }
            return 0;
        case WM_GETDLGCODE: {
            // The host's dialog navigation otherwise turns Enter into IDOK before
            // the panel sees it, so the playlist's "Enter plays" never ran.
            const auto* key=reinterpret_cast<const MSG*>(lp);
            const bool enter=key && key->message==WM_KEYDOWN && key->wParam==VK_RETURN;
            return DLGC_WANTARROWS|DLGC_WANTCHARS|(enter?DLGC_WANTMESSAGE:0);
        }
        case WM_SETFONT: {
            font_=reinterpret_cast<HFONT>(wp); reset_text();
            LOGFONTW lf{}; GetObjectW(font_,sizeof(lf),&lf); icon_pitch_=int(std::max(1L,std::abs(lf.lfHeight)));
            rebuild_extra_font();
            if(queue_font_) DeleteObject(queue_font_);
            LOGFONTW qlf=lf; qlf.lfHeight=MulDiv(qlf.lfHeight,9,10);
            qlf.lfWeight=std::max<LONG>(qlf.lfWeight,FW_BOLD); queue_font_=CreateFontIndirectW(&qlf);
            // Keep the badge compact even when the row has an extra text line.
            queue_text_height_=int(std::max(1L,std::abs(qlf.lfHeight)));
            reset_group_fonts();
            measure_lines();
            if(lp) invalidate_body(); return 0;
        }
        case WM_GETFONT: return reinterpret_cast<LRESULT>(font_);
        case WM_SETREDRAW: redraw_=wp!=0; if (redraw_) { layout(); invalidate_body(); } return 0;
        case WM_SETTINGCHANGE: layout(); invalidate_body(); return 0;
        case WM_SIZE: scrollbar_.cancel(); cancel_overlay_scrollbar(); cancel_edit(); hide_tooltip(); layout(); invalidate_body(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paint(); return 0;
        case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(wp)); return 0;
        case WM_SETFOCUS: case WM_KILLFOCUS: scrollbar_.cancel(); cancel_overlay_scrollbar(); cancel_edit(); hide_tooltip(); invalidate_row(focus_); return 0;
        case WM_SHOWWINDOW:
            if (!wp) {
                scrollbar_.cancel(); cancel_overlay_scrollbar();
                KillTimer(window_,overlay_sb_anim_timer); KillTimer(window_,overlay_sb_collapse_timer);
                overlay_sb_anim_running_=false; overlay_sb_hovered_=false; overlay_sb_hover_=scrollbar_part::none; overlay_sb_pointer_=-1;
                overlay_sb_expand_=overlay_sb_target_=0.0;
                cancel_edit(); hide_tooltip(); scroll_.cancel_inertia(); stop_timer(); KillTimer(window_,playback_timer); play_timer_running_=false;
            } else animate();
            break;
        case WM_TIMER:
            if(wp==overlay_sb_anim_timer) { tick_overlay_sb_anim(); return 0; }
            if(wp==overlay_sb_collapse_timer) {
                KillTimer(window_,overlay_sb_collapse_timer);
                if(overlay_sb_active_ && !overlay_sb_hovered_ && overlay_sb_model_.pressed==scrollbar_part::none)
                    set_overlay_sb_target(0.0);
                return 0;
            }
            if(wp==overlay_sb_repeat_timer) {
                if(overlay_sb_active_ && overlay_sb_model_.pressed!=scrollbar_part::none && overlay_sb_model_.pressed!=scrollbar_part::thumb) {
                    if(!overlay_sb_repeat_) { overlay_sb_repeat_=true; SetTimer(window_,overlay_sb_repeat_timer,60,nullptr); }
                    POINT p{}; GetCursorPos(&p); ScreenToClient(window_,&p);
                    const RECT sbr=overlay_sb_rect();
                    const bool inside=p.x>=sbr.left && p.x<sbr.right && p.y>=sbr.top && p.y<sbr.bottom;
                    overlay_sb_hovered_=inside;
                    overlay_sb_pointer_=inside?int(p.y-sbr.top):-1;
                    overlay_sb_hover_=inside?overlay_sb_model_.hit(overlay_sb_pointer_):scrollbar_part::none;
                    overlay_sb_scroll_to(overlay_sb_model_.step(overlay_sb_pointer_,style_.row_height));
                    invalidate_overlay_scrollbar();
                } else {
                    KillTimer(window_,overlay_sb_repeat_timer); overlay_sb_repeat_=false;
                }
                return 0;
            }
            if(wp==drag_timer) {
                if(!mouse_down_ || drag_sent_ || suspended_ || !(GetKeyState(VK_LBUTTON)&0x8000)) { KillTimer(window_,drag_timer); return 0; }
                POINT point{}; GetCursorPos(&point); ScreenToClient(window_,&point);
                SendMessageW(window_,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(point.x,point.y)); return 0;
            }
            if(wp==playback_timer) { playback_clock(); if(play_timer_running_) invalidate_row(playing_row_); return 0; }
            if (wp==frame_timer) {
                const auto now=GetTickCount64(); const double elapsed=double(now-last_frame_); last_frame_=now;
                if (scroll_.tick(elapsed)) invalidate_body();
                sync_scrollbar();
                if (!scroll_.moving()) { stop_timer(); if(overlay_sb_active_) invalidate_overlay_scrollbar(); }
                return 0;
            }
            if (wp==dirty_timer) {
                KillTimer(window_,dirty_timer);
                if (dirty_pending_ && redraw_) InvalidateRect(window_,&dirty_,FALSE);
                dirty_pending_=false; return 0;
            }
            break;
        case WM_VSCROLL: cancel_edit(); clear_special_hover(); clear_search_link_hover(); hide_tooltip(); if (!suspended_) vertical(wp); return 0;
        case WM_HSCROLL: return 0;
        case WM_MOUSEWHEEL: {
            cancel_edit(); clear_special_hover(); clear_search_link_hover(); hide_tooltip();
            if (GET_KEYSTATE_WPARAM(wp)&MK_CONTROL) return SendMessageW(GetParent(window_),msg,wp,lp);
            if (suspended_) return 0;
            scroll_.cancel_inertia();
            UINT lines=3; SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&lines,0);
            // Keep sub-detent precision rather than dropping high-resolution input.
            const double distance=lines==WHEEL_PAGESCROLL ? page() : double(lines)*style_.row_height;
            const double delta=-GET_WHEEL_DELTA_WPARAM(wp)*distance/WHEEL_DELTA;
            wheel_remainder_+=static_cast<int>(std::round(delta*1000));
            scroll_.by(wheel_remainder_/1000); wheel_remainder_%=1000;
            animate(); return 0;
        }
        case WM_MOUSEHWHEEL: return 0;
        case WM_KEYDOWN: if(edit_row_>=0) { if(wp==VK_ESCAPE) cancel_edit(); return 0; } if (!suspended_ && key(wp)) return 0; break;
        case WM_LBUTTONDOWN: {
            hide_tooltip();
            click_group_=drag_group_=-1;
            if (suspended_) return 0;
            mouse_start_={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(in_overlay_scrollbar(mouse_start_)) {
                SetFocus(window_);
                if(!overlay_sb_active_ || suspended_) return 0;
                const RECT sbr=overlay_sb_rect();
                const int local_y=int(mouse_start_.y-sbr.top);
                KillTimer(window_,overlay_sb_collapse_timer);
                KillTimer(window_,overlay_sb_anim_timer);
                overlay_sb_anim_running_=false;
                overlay_sb_hovered_=true;
                overlay_sb_expand_=overlay_sb_target_=1.0;
                overlay_sb_pointer_=local_y;
                overlay_sb_hover_=overlay_sb_model_.hit(local_y);
                cancel_edit(); clear_special_hover(); clear_search_link_hover();
                overlay_sb_model_.begin(local_y);
                if(overlay_sb_model_.pressed==scrollbar_part::none) { invalidate_overlay_scrollbar(); return 0; }
                SetCapture(window_);
                invalidate_overlay_scrollbar();
                // Shift+click moves the thumb straight to the pointer, then drags it.
                if((wp&MK_SHIFT) && overlay_sb_model_.jump()) overlay_sb_scroll_to(overlay_sb_model_.drag(local_y));
                if(overlay_sb_model_.pressed!=scrollbar_part::thumb) {
                    overlay_sb_scroll_to(overlay_sb_model_.step(local_y,style_.row_height));
                    overlay_sb_repeat_=false;
                    SetTimer(window_,overlay_sb_repeat_timer,400,nullptr);
                }
                return 0;
            }
            SetFocus(window_); scroll_.interrupt(style_.row_height); animate();
            const int group=group_header_hit(mouse_start_);
            if(group>=0) {
                click_link_row_=click_link_col_=-1; click_link_secondary_=false;
                click_link_group_=click_link_slot_=-1;
                if(style_.search_mode && !(wp&(MK_CONTROL|MK_SHIFT)))
                    hit_group_search_link(mouse_start_,click_link_group_,click_link_slot_);
                click_group_=group; click_group_collapsed_=groups_[group].collapsed;
                viewport_group_request request; request.group=group;
                notify(&request.hdr,viewport_group_select);
                // Dragging the header drags the whole group, collapsed or
                // not, as dragging its selected tracks would.
                if(suspended_ || size_t(group)>=groups_.size()) return 0;
                drag_group_=group; mouse_down_time_=GetTickCount64();
                mouse_down_=true; drag_sent_=false; defer_single_=false;
                SetCapture(window_); SetTimer(window_,drag_timer,30,nullptr);
                return 0;
            }
            if(begin_edit(mouse_start_)) return 0;
            click_link_row_=click_link_col_=-1; click_link_secondary_=false;
            click_link_group_=click_link_slot_=-1;
            if(style_.search_mode && !(wp&(MK_CONTROL|MK_SHIFT))) {
                hit_search_link(mouse_start_,click_link_row_,click_link_col_,click_link_secondary_);
            }
            const int row=hit(mouse_start_);
            mouse_down_time_=GetTickCount64();
            mouse_down_=row>=0; drag_sent_=false; defer_single_=false;
            if (row>=0) {
                const bool control=(wp&MK_CONTROL)!=0, shift=(wp&MK_SHIFT)!=0;
                defer_single_=selected_[row] && !control && !shift;
                if (!defer_single_) select(row,control,shift);
                else { focus(row); selection_changed(); }
                SetCapture(window_); SetTimer(window_,drag_timer,30,nullptr);
            } else if (!(wp&(MK_CONTROL|MK_SHIFT))) {
                std::fill(selected_.begin(),selected_.end(),static_cast<unsigned char>(0)); invalidate_body(); selection_changed();
            }
            return 0;
        }
        case WM_SETCURSOR:
            if(LOWORD(lp)==HTCLIENT && overlay_sb_active_ && (overlay_sb_hovered_ || overlay_sb_model_.pressed!=scrollbar_part::none)) {
                SetCursor(LoadCursor(nullptr,IDC_ARROW)); return TRUE;
            }
            if(LOWORD(lp)==HTCLIENT && style_.search_mode && (hover_link_row_>=0 || hover_link_group_>=0)) {
                SetCursor(LoadCursor(nullptr,IDC_HAND)); return TRUE;
            }
            break;
        case WM_MOUSELEAVE:
            clear_special_hover(); clear_search_link_hover(); hide_tooltip(); hover_row_=-1;
            if(overlay_sb_active_) {
                const bool was_hot=overlay_sb_hovered_ || overlay_sb_hover_!=scrollbar_part::none;
                overlay_sb_hovered_=false; overlay_sb_hover_=scrollbar_part::none; overlay_sb_pointer_=-1;
                if(overlay_sb_model_.pressed==scrollbar_part::none && overlay_sb_target_>0.0)
                    SetTimer(window_,overlay_sb_collapse_timer,300,nullptr);
                if(was_hot) invalidate_overlay_scrollbar();
            }
            return 0;
        case WM_MOUSEHOVER: show_tooltip(); return 0;
        case WM_MOUSEMOVE: {
            const POINT move_pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(overlay_sb_active_ && overlay_sb_model_.pressed!=scrollbar_part::none) {
                const RECT sbr=overlay_sb_rect();
                const bool inside=move_pt.x>=sbr.left && move_pt.x<sbr.right && move_pt.y>=sbr.top && move_pt.y<sbr.bottom;
                overlay_sb_hovered_=inside;
                overlay_sb_pointer_=inside?int(move_pt.y-sbr.top):-1;
                const auto next_part=inside?overlay_sb_model_.hit(overlay_sb_pointer_):scrollbar_part::none;
                if(next_part!=overlay_sb_hover_) { overlay_sb_hover_=next_part; invalidate_overlay_scrollbar(); }
                if(overlay_sb_model_.pressed==scrollbar_part::thumb) overlay_sb_scroll_to(overlay_sb_model_.drag(int(move_pt.y-sbr.top)));
                return 0;
            }
            if(edit_row_>=0) { move_edit(move_pt); return 0; }
            if(!mouse_down_ && !touching_) {
                if(overlay_sb_active_) {
                    update_overlay_sb_hover(move_pt);
                    if(overlay_sb_hovered_) {
                        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window_,0};
                        TrackMouseEvent(&track);
                        return 0;
                    }
                }
                track_hover(move_pt);
            }
            if (mouse_down_ && !drag_sent_ && !suspended_ && GetTickCount64()-mouse_down_time_>=150 &&
                (std::abs(move_pt.x-mouse_start_.x)>=GetSystemMetrics(SM_CXDRAG) ||
                 std::abs(move_pt.y-mouse_start_.y)>=GetSystemMetrics(SM_CYDRAG))) {
                drag_sent_=true; KillTimer(window_,drag_timer); hide_tooltip();
                if(drag_group_>=0) { viewport_group_request request; request.group=drag_group_; notify(&request.hdr,viewport_group_drag); }
                else { NMLISTVIEW drag{}; drag.iItem=focus_; drag.ptAction=mouse_start_; notify(&drag.hdr,LVN_BEGINDRAG); }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const POINT up_pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(overlay_sb_active_ && overlay_sb_model_.pressed!=scrollbar_part::none) {
                cancel_overlay_scrollbar();
                update_overlay_sb_hover(up_pt);
                return 0;
            }
            if(edit_row_>=0) { finish_edit(up_pt); return 0; }
            KillTimer(window_,drag_timer);
            const bool fire_row_link=click_link_row_>=0 && !drag_sent_ && !suspended_;
            const bool fire_group_link=click_link_group_>=0 && !drag_sent_ && !suspended_;
            const int lr=click_link_row_, lc=click_link_col_; const bool ls=click_link_secondary_;
            const int lg=click_link_group_, lgs=click_link_slot_;
            click_link_row_=click_link_col_=-1; click_link_secondary_=false;
            click_link_group_=click_link_slot_=-1;
            if (mouse_down_ && !drag_sent_ && defer_single_ && !suspended_) select(hit(up_pt),false,false);
            mouse_down_=false; defer_single_=false; drag_group_=-1; if (GetCapture()==window_) ReleaseCapture();
            if(fire_row_link) {
                int hr=-1, hc=-1; bool hs=false;
                if(hit_search_link(up_pt,hr,hc,hs) && hr==lr && hc==lc && hs==ls) {
                    viewport_quick_search_request req; req.row=lr; req.column=lc; req.secondary=ls;
                    notify(&req.hdr,viewport_quick_search);
                }
            } else if(fire_group_link) {
                int hg=-1, hgs=-1;
                if(hit_group_search_link(up_pt,hg,hgs) && hg==lg && hgs==lgs) {
                    viewport_quick_search_request req; req.group=lg; req.group_slot=lgs;
                    notify(&req.hdr,viewport_quick_search);
                }
            }
            return 0;
        }
        case WM_CAPTURECHANGED: cancel_overlay_scrollbar(false); cancel_edit(); click_link_row_=click_link_col_=-1; click_link_secondary_=false; click_link_group_=click_link_slot_=-1; KillTimer(window_,drag_timer); mouse_down_=drag_sent_=defer_single_=false; drag_group_=-1; return 0;
        case WM_CANCELMODE:
            cancel_overlay_scrollbar(); cancel_edit(); clear_special_hover(); clear_search_link_hover();
            click_link_row_=click_link_col_=-1; click_link_secondary_=false;
            click_link_group_=click_link_slot_=-1;
            KillTimer(window_,drag_timer);
            touching_=mouse_down_=drag_sent_=false; drag_group_=-1; scroll_.cancel_inertia(); if (GetCapture()==window_) ReleaseCapture(); return 0;
        case WM_CONTEXTMENU:
            if(overlay_sb_active_ && lp!=LPARAM(-1)) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                ScreenToClient(window_,&pt);
                if(in_overlay_scrollbar(pt)) return 0;
            }
            break;
        case WM_RBUTTONDOWN: {
            hide_tooltip();
            if (suspended_) return 0;
            const POINT rpt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(in_overlay_scrollbar(rpt)) return 0;
            SetFocus(window_); scroll_.interrupt(style_.row_height); animate();
            const int row=hit(rpt);
            if (row>=0 && !selected_[row]) select(row,false,false);
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            const int group=click_group_; click_group_=-1;
            if (suspended_) return 0;
            hide_tooltip();
            const POINT dbl_pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(in_overlay_scrollbar(dbl_pt)) {
                if(wp&MK_SHIFT) return message(WM_LBUTTONDOWN,wp,lp);
                const RECT sbr=overlay_sb_rect();
                const int local_y=int(dbl_pt.y-sbr.top);
                const auto part=overlay_sb_model_.hit(local_y);
                cancel_overlay_scrollbar();
                if(part==scrollbar_part::thumb) { NMHDR request{}; notify(&request,viewport_show_playing); }
                else if(part==scrollbar_part::up) overlay_sb_scroll_to(0);
                else if(part==scrollbar_part::down) overlay_sb_scroll_to(overlay_sb_model_.maximum());
                return 0;
            }
            // Toggle the header the first click hit, from its state at that
            // click. Selecting a collapsed group focuses its first track, and
            // revealing that track can expand the group before this message;
            // toggling the current state then collapsed it again.
            if(group>=0) {
                if(size_t(group)<groups_.size()) {
                    viewport_group_request request; request.group=group; request.collapse=!click_group_collapsed_;
                    notify(&request.hdr,viewport_group_toggle);
                }
                return 0;
            }
            if(begin_edit(dbl_pt)) { cancel_edit(); return 0; }
            const int row=hit(dbl_pt);
            if (row>=0) { focus(row); NMITEMACTIVATE item{}; item.iItem=row; notify(&item.hdr,NM_DBLCLK); }
            return 0;
        }
        case WM_GESTURE: {
            cancel_overlay_scrollbar(); cancel_edit();
            GESTUREINFO info{sizeof(info)};
            if (!GetGestureInfo(reinterpret_cast<HGESTUREINFO>(lp),&info)) break;
            if (info.dwID!=GID_PAN) break; // DefWindowProc closes unhandled gesture handles.
            if (!suspended_) {
                POINT point{info.ptsLocation.x,info.ptsLocation.y};
                if (info.dwFlags&GF_BEGIN) {
                    touching_=true; touch_previous_=point; touch_start_=GetTickCount64(); scroll_.cancel_inertia();
                    mouse_down_=drag_sent_=false;
                    // Cancel any promoted mouse drag before touch panning takes over.
                    if (GetCapture()==window_) ReleaseCapture();
                } else if (touching_) { scroll_.by(touch_previous_.y-point.y); touch_previous_=point; }
                if (info.dwFlags&GF_END) { touching_=false; scroll_.fling(double(GetTickCount64()-touch_start_)); }
                animate();
            }
            CloseGestureInfoHandle(reinterpret_cast<HGESTUREINFO>(lp)); return 0;
        }
        case WM_NOTIFY: {
            const auto* hdr=reinterpret_cast<NMHDR*>(lp);
            if (hdr->hwndFrom==header_) {
                if (hdr->code==HDN_ITEMCLICKW || hdr->code==HDN_ITEMCLICKA) {
                    if (!suspended_) { NMLISTVIEW click{}; click.iSubItem=reinterpret_cast<NMHEADERW*>(lp)->iItem; notify(&click.hdr,LVN_COLUMNCLICK); }
                    return 0;
                }
                if (!updating_columns_ && (hdr->code==HDN_ITEMCHANGEDW || hdr->code==HDN_ITEMCHANGEDA || hdr->code==HDN_ENDDRAG)) {
                    cancel_edit(); layout(); invalidate_body();
                }
            }
            break;
        }
        // Compatibility surface for the existing panel/controller. Keeping this
        // small and explicit prevents two competing sources of scroll geometry.
        case viewport_scrollbar_window: return reinterpret_cast<LRESULT>(scrollbar_.window());
        case LVM_GETHEADER: return reinterpret_cast<LRESULT>(header_);
        case LVM_SETEXTENDEDLISTVIEWSTYLE: return 0;
        case LVM_GETITEMCOUNT: return count();
        case LVM_GETITEMTEXTW: {
            const int row=static_cast<int>(wp); auto* item=reinterpret_cast<LVITEMW*>(lp);
            if (row<0 || row>=count() || item->iSubItem<0 || item->iSubItem>=Header_GetItemCount(header_) || item->cchTextMax<=0) return 0;
            // Accessibility can request offscreen names without growing the viewport cache.
            NMLVDISPINFOW request{}; request.item.mask=LVIF_TEXT; request.item.iItem=row; request.item.iSubItem=item->iSubItem;
            notify(&request.hdr,LVN_GETDISPINFOW);
            const auto plain=parse_colors(request.item.pszText?request.item.pszText:L"").text;
            lstrcpynW(item->pszText,plain.c_str(),item->cchTextMax);
            return lstrlenW(item->pszText);
        }
        case LVM_SETITEMCOUNT:
            cancel_edit(); clear_search_link_hover();
            click_link_row_=click_link_col_=click_link_group_=click_link_slot_=-1; click_link_secondary_=false;
            selected_.resize(std::min<size_t>(wp,INT_MAX));
            groups_.clear(); rebuild_group_layout(true);
            if (focus_>=count()) focus_=-1;
            if (anchor_>=count()) anchor_=-1;
            cache_.clear(); scroll_.cancel_inertia(); if(redraw_) layout(); invalidate_body(); return TRUE;
        case LVM_GETITEMSTATE: {
            const int row=static_cast<int>(wp);
            if (row<0 || row>=count()) return 0;
            return ((selected_[row]?LVIS_SELECTED:0)|(focus_==row?LVIS_FOCUSED:0))&lp;
        }
        case LVM_SETITEMSTATE: {
            const auto* item=reinterpret_cast<const LVITEMW*>(lp); const int row=static_cast<int>(wp);
            if (row < -1 || row>=count()) return FALSE;
            bool changed=false;
            const int first=row<0?0:row, end=row<0?count():row+1;
            if (item->stateMask&LVIS_SELECTED) for (int i=first;i<end;++i) {
                const bool value=(item->state&LVIS_SELECTED)!=0;
                if ((selected_[i]!=0)!=value) { selected_[i]=value; if (row>=0) invalidate_row(i); changed=true; }
            }
            if (changed && row<0) invalidate_body();
            if (item->stateMask&LVIS_FOCUSED) {
                const int old=focus_;
                if (item->state&LVIS_FOCUSED) focus(row<0?(count()?0:-1):row);
                else if (row<0 || focus_==row) focus(-1);
                changed|=old!=focus_;
            }
            if (changed) selection_changed(); return TRUE;
        }
        case LVM_GETNEXTITEM: {
            const int start=static_cast<int>(wp)+1;
            if (lp&LVNI_FOCUSED) return focus_>=start?focus_:-1;
            for (int i=std::max(0,start);i<count();++i) if (!(lp&LVNI_SELECTED) || selected_[i]) return i;
            return -1;
        }
        case LVM_GETTOPINDEX: return static_cast<LRESULT>(std::lower_bound(group_layout_.track_slots.begin(),group_layout_.track_slots.end(),group_layout_.visible(scroll_.displayed,1).first)-group_layout_.track_slots.begin());
        case LVM_GETCOUNTPERPAGE: return page()/style_.row_height;
        case LVM_GETITEMRECT: {
            const int row=static_cast<int>(wp); if (row<0 || row>=count()) return FALSE;
            *reinterpret_cast<RECT*>(lp)=row_rect(row); return TRUE;
        }
        case LVM_HITTEST: {
            auto* info=reinterpret_cast<LVHITTESTINFO*>(lp);
            info->iItem=hit(info->pt); info->flags=info->iItem>=0?LVHT_ONITEMLABEL:LVHT_NOWHERE; return info->iItem;
        }
        case LVM_ENSUREVISIBLE: reveal(static_cast<int>(wp),lp!=0); return TRUE;
        case LVM_SCROLL:
            cancel_edit();
            scroll_.by(static_cast<int>(lp)); layout(); animate(); invalidate_body(); return TRUE;
        case LVM_GETCOLUMNORDERARRAY:
            return Header_GetOrderArray(header_,static_cast<int>(wp),reinterpret_cast<int*>(lp));
        case LVM_SETCOLUMNORDERARRAY: {
            cancel_edit();
            const auto result=Header_SetOrderArray(header_,static_cast<int>(wp),reinterpret_cast<int*>(lp)); invalidate_body(); return result;
        }
        case LVM_INSERTCOLUMNW: {
            cancel_edit();
            const auto* col=reinterpret_cast<LVCOLUMNW*>(lp);
            HDITEMW item{}; item.mask=HDI_TEXT|HDI_WIDTH|HDI_FORMAT;
            item.pszText=col->pszText; item.cxy=col->cx; item.fmt=HDF_STRING|(col->fmt&LVCFMT_JUSTIFYMASK);
            const auto result=Header_InsertItem(header_,static_cast<int>(wp),&item);
            cache_.clear(); layout(); invalidate_body(); return result;
        }
        case LVM_DELETECOLUMN: {
            cancel_edit();
            const auto result=Header_DeleteItem(header_,static_cast<int>(wp));
            cache_.clear(); layout(); invalidate_body(); return result;
        }
        case LVM_GETCOLUMNWIDTH: {
            HDITEMW item{}; item.mask=HDI_WIDTH; Header_GetItem(header_,static_cast<int>(wp),&item); return item.cxy;
        }
        case resize_column_pair_message: {
            const auto& pair=*reinterpret_cast<const column_pair_widths*>(lp);
            const int count=Header_GetItemCount(header_);
            if(pair.left<0 || pair.right<0 || pair.left>=count || pair.right>=count ||
               pair.left==pair.right || pair.left_width<0 || pair.right_width<0) return FALSE;
            HDITEMW left{},right{}; left.mask=right.mask=HDI_WIDTH;
            if(!Header_GetItem(header_,pair.left,&left) || !Header_GetItem(header_,pair.right,&right)) return FALSE;
            if(int64_t(left.cxy)+right.cxy!=int64_t(pair.left_width)+pair.right_width) return FALSE;
            if(left.cxy==pair.left_width && right.cxy==pair.right_width) return TRUE;
            cancel_edit();
            const int old_left=left.cxy,old_right=right.cxy;
            const bool visible=(GetWindowLongPtrW(header_,GWL_STYLE)&WS_VISIBLE)!=0;
            updating_columns_=true;
            if(visible) SendMessageW(header_,WM_SETREDRAW,FALSE,0);
            left.cxy=pair.left_width; right.cxy=pair.right_width;
            const bool changed_left=Header_SetItem(header_,pair.left,&left)!=FALSE;
            const bool changed_right=changed_left && Header_SetItem(header_,pair.right,&right)!=FALSE;
            if(!changed_right) {
                left.cxy=old_left; right.cxy=old_right;
                Header_SetItem(header_,pair.left,&left); Header_SetItem(header_,pair.right,&right);
            }
            if(visible) SendMessageW(header_,WM_SETREDRAW,TRUE,0);
            updating_columns_=false;
            // Recompute artwork padding only after both widths are installed.
            // The header never paints either of the intermediate widths.
            layout(); InvalidateRect(header_,nullptr,FALSE); invalidate_body();
            return changed_right;
        }
        case LVM_SETCOLUMNWIDTH: {
            cancel_edit();
            HDITEMW item{}; item.mask=HDI_WIDTH; item.cxy=std::max(0,static_cast<int>(lp));
            const auto result=Header_SetItem(header_,static_cast<int>(wp),&item); layout(); invalidate_body(); return result;
        }
        case search_message:
            search_=*reinterpret_cast<const viewport_search*>(lp); hide_tooltip(); invalidate_body(); return 0;
        case groups_message: {
            cancel_edit(); clear_search_link_hover();
            click_link_group_=click_link_slot_=-1;
            drag_group_=-1; // A pressed header may now be another group's; drag the selection instead.
            hide_tooltip(); groups_=*reinterpret_cast<const std::vector<viewport_group>*>(lp);
            rebuild_group_layout(true); cache_.clear(); if(redraw_) layout(); invalidate_body(); return 0;
        }
        case group_labels_message: {
            const auto& next=*reinterpret_cast<const std::vector<viewport_group>*>(lp);
            if(next.size()!=groups_.size()) return 0;
            bool changed=false;
            for(size_t i=0;i<groups_.size();++i) {
                if(groups_[i].l1!=next[i].l1 || groups_[i].r1!=next[i].r1 ||
                   groups_[i].l2!=next[i].l2 || groups_[i].r2!=next[i].r2 ||
                   groups_[i].l3!=next[i].l3 || groups_[i].r3!=next[i].r3) {
                    groups_[i].l1=next[i].l1; groups_[i].r1=next[i].r1;
                    groups_[i].l2=next[i].l2; groups_[i].r2=next[i].r2;
                    groups_[i].l3=next[i].l3; groups_[i].r3=next[i].r3;
                    changed=true;
                }
            }
            if(changed) invalidate_body();
            return 0;
        }
        case style_message: {
            scrollbar_.cancel();
            cancel_overlay_scrollbar();
            cancel_edit();
            const auto next=*reinterpret_cast<const viewport_style*>(lp);
            const bool group_height_changed=next.group_header_rows!=style_.group_header_rows;
            const bool extra_font_changed=next.extra_line_full_font!=style_.extra_line_full_font;
            if(next.rounded_corners!=style_.rounded_corners) hide_tooltip();
            if(!next.search_mode) clear_search_link_hover();
            if(next.rounded_corners!=style_.rounded_corners || next.logical_row_height!=style_.logical_row_height || next.scrollbar_dpi!=style_.scrollbar_dpi)
                derived_covers_.clear();
            // Keep the rows at the top of the view (and of a running scroll) in
            // place when track rows and header lines change height.
            const auto target=anchor_at(scroll_.target), shown=anchor_at(scroll_.displayed);
            default_cover_pixels_.reset(); artist_placeholder_pixels_.reset(); // Placeholders follow the colors.
            style_=next; scrollbar_.colors(style_.row,style_.text,style_.selection); scrollbar_.icon_weight(style_.thick_icon_strokes); reset_text(); reset_group_fonts();
            if(extra_font_changed) { rebuild_extra_font(); measure_lines(); }
            group_layout_.measure(style_.row_height,line_height());
            if(group_height_changed) rebuild_group_layout(true);
            layout();
            const double to=anchor_position(target), at=anchor_position(shown);
            if(to>=0) scroll_.target=scroll_.clamp(std::round(to));
            if(at>=0) scroll_.displayed=scroll_.clamp(at);
            sync_scrollbar(); invalidate_body(); return 0;
        }
        case invalidate_row_message: queue_dirty(static_cast<int>(wp)); return 0;
        case invalidate_rows_message: {
            // Selected-track tooltips may target an uncached or collapsed row.
            refresh_tooltip(-1);
            const auto& affected=*reinterpret_cast<const std::function<bool(int)>*>(lp);
            for (auto it=cache_.begin();it!=cache_.end();) {
                const int row=it->first; ++it;
                if (affected(row)) queue_dirty(row);
            }
            return 0;
        }
        case reset_scroll_message: scrollbar_.cancel(); cancel_overlay_scrollbar(); hide_tooltip(); scroll_.reset(); stop_timer(); sync_scrollbar(); invalidate_body(); return 0;
        case get_anchor_message: {
            *reinterpret_cast<viewport_scroll_anchor*>(lp)=anchor_at(scroll_.target); return 0;
        }
        case center_row_message: {
            // Smoothly, like reveal(); the ends of the list clamp the position.
            // The row ends one banner pad above the typing search banner in the
            // middle of the view, so the banner never covers it; a view too
            // short for both shows it at the top.
            const int row=static_cast<int>(wp);
            if(row<0 || row>=count()) return FALSE;
            cancel_edit(); hide_tooltip();
            const int above=std::max(0,(page()-search_banner_height())/2-search_banner_pad()-style_.row_height);
            scroll_.to(group_layout_.top(slot(row))-above); animate(); return TRUE;
        }
        case set_anchor_message: {
            if(redraw_) layout(); // The extent must include the current rows.
            const double position=anchor_position(*reinterpret_cast<const viewport_scroll_anchor*>(lp));
            if(position<0) return 0;
            scrollbar_.cancel(); cancel_overlay_scrollbar(); cancel_edit(); hide_tooltip(); stop_timer();
            scroll_.reset(position); sync_scrollbar(); invalidate_body(); return 0;
        }
        case suspend_input_message:
            cancel_overlay_scrollbar(); cancel_edit(); clear_special_hover(); clear_search_link_hover();
            click_link_row_=click_link_col_=-1; click_link_secondary_=false;
            click_link_group_=click_link_slot_=-1;
            suspended_=wp!=0; scrollbar_.enable(!suspended_);
            if (suspended_) {
                KillTimer(window_,overlay_sb_anim_timer); KillTimer(window_,overlay_sb_collapse_timer);
                overlay_sb_anim_running_=false; overlay_sb_hovered_=false; overlay_sb_hover_=scrollbar_part::none; overlay_sb_pointer_=-1;
                overlay_sb_expand_=overlay_sb_target_=0.0;
                hide_tooltip(); hover_row_=-1; drop_slot_=-1; KillTimer(window_,drag_timer);
                scroll_.cancel_inertia(); stop_timer(); touching_=mouse_down_=drag_sent_=false; drag_group_=-1;
                if (GetCapture()==window_) ReleaseCapture();
                cache_.clear();
                invalidate_overlay_scrollbar();
            } else { animate(); invalidate_overlay_scrollbar(); }
            return 0;
        case measure_column_message:
            return measure_column(*reinterpret_cast<const viewport_column_measure*>(lp));
        }
        return DefWindowProcW(window_,msg,wp,lp);
    }
public:
    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self=reinterpret_cast<viewport*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if (msg==WM_NCCREATE) {
            self=new(std::nothrow) viewport;
            if (!self) return FALSE;
            self->window_=window; SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(window,msg,wp,lp);
        if (msg==WM_NCDESTROY) {
            SetWindowLongPtrW(window,GWLP_USERDATA,0); delete self; return DefWindowProcW(window,msg,wp,lp);
        }
        try { return self->message(msg,wp,lp); }
        catch (...) {
            // Never propagate C++ exceptions through a Win32 callback.
            self->laying_out_=false;
            if (msg==WM_CREATE) return -1;
            return 0;
        }
    }
};
}
HWND create_playlist_viewport(HWND parent, HINSTANCE instance) {
    WNDCLASSW wc{}; wc.lpfnWndProc=viewport::proc; wc.hInstance=instance;
    wc.lpszClassName=L"foo_modernplaylist.viewport"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW); wc.style=CS_DBLCLKS;
    RegisterClassW(&wc);
    return CreateWindowExW(0,wc.lpszClassName,L"Playlist",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_CLIPCHILDREN,
        0,0,0,0,parent,nullptr,instance,nullptr);
}
void set_playlist_search(HWND w,const viewport_search& search) { SendMessageW(w,search_message,0,reinterpret_cast<LPARAM>(&search)); }
void set_playlist_groups(HWND w,const std::vector<viewport_group>& groups) { SendMessageW(w,groups_message,0,reinterpret_cast<LPARAM>(&groups)); }
void update_playlist_group_labels(HWND w,const std::vector<viewport_group>& groups) { SendMessageW(w,group_labels_message,0,reinterpret_cast<LPARAM>(&groups)); }
void set_playlist_playback(HWND w,int row,bool paused) { SendMessageW(w,playback_message,static_cast<WPARAM>(row),paused); }
void set_playlist_playing_group(HWND w,int group) { SendMessageW(w,playing_group_message,static_cast<WPARAM>(group),0); }
void configure_playlist_viewport(HWND w,const viewport_style& style) { SendMessageW(w,style_message,0,reinterpret_cast<LPARAM>(&style)); }
void resize_playlist_column_pair(HWND w,int left,int right,int left_width,int right_width) {
    const column_pair_widths pair{left,right,left_width,right_width};
    SendMessageW(w,resize_column_pair_message,0,reinterpret_cast<LPARAM>(&pair));
}
int measure_playlist_column(HWND w,const viewport_column_measure& query) {
    return int(SendMessageW(w,measure_column_message,0,reinterpret_cast<LPARAM>(&query)));
}
void invalidate_playlist_row(HWND w,int row) { SendMessageW(w,invalidate_row_message,static_cast<WPARAM>(row),0); }
void invalidate_playlist_rows(HWND w,const std::function<bool(int)>& affected) { SendMessageW(w,invalidate_rows_message,0,reinterpret_cast<LPARAM>(&affected)); }
void reset_playlist_scroll(HWND w) { SendMessageW(w,reset_scroll_message,0,0); }
viewport_scroll_anchor get_playlist_scroll_anchor(HWND w) {
    viewport_scroll_anchor anchor; SendMessageW(w,get_anchor_message,0,reinterpret_cast<LPARAM>(&anchor)); return anchor;
}
void center_playlist_row(HWND w,int row) { SendMessageW(w,center_row_message,static_cast<WPARAM>(row),0); }
void set_playlist_scroll_anchor(HWND w,const viewport_scroll_anchor& anchor) { SendMessageW(w,set_anchor_message,0,reinterpret_cast<LPARAM>(&anchor)); }
void suspend_playlist_input(HWND w,bool suspended) { SendMessageW(w,suspend_input_message,suspended,0); }
}
