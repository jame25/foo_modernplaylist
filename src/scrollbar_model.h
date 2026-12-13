#pragma once
#include <algorithm>
#include <cmath>

namespace modern_playlist {
enum class scrollbar_part { none, up, down, thumb, page_up, page_down };
// Pixel geometry and interaction policy, independent of Win32 and any playlist.
struct scrollbar_model {
    int length=0, width=0, arrow=0;
    double content=0, page=0, position=0;
    scrollbar_part pressed=scrollbar_part::none;
    int grab=0;
    double maximum() const { return std::max(0.0,content-page); }
    int track_length() const { return std::max(0,length-2*arrow); }
    int thumb_length() const {
        const int track=track_length();
        if(content<=0) return track;
        return std::clamp(int(std::round(track*std::clamp(page/content,0.0,1.0))),std::min(track,std::max(1,width-2)),track);
    }
    int travel() const { return track_length()-thumb_length(); }
    int thumb_top() const {
        return arrow+(maximum()>0?int(std::round(std::clamp(position/maximum(),0.0,1.0)*travel())):0);
    }
    void geometry(int height,int thickness,int arrow_height,double total,double visible,double target) {
        length=std::max(0,height); width=std::max(0,thickness);
        arrow=std::clamp(arrow_height,0,length/2);
        content=std::max(0.0,total); page=std::max(0.0,visible);
        position=std::clamp(target,0.0,maximum());
    }
    scrollbar_part hit(int y) const {
        if(y<0 || y>=length || maximum()<=0) return scrollbar_part::none;
        if(y<arrow) return scrollbar_part::up;
        if(y>=length-arrow) return scrollbar_part::down;
        if(y<thumb_top()) return scrollbar_part::page_up;
        if(y>=thumb_top()+thumb_length()) return scrollbar_part::page_down;
        return scrollbar_part::thumb;
    }
    void begin(int y) { pressed=hit(y); grab=y-thumb_top(); }
    // Shift+click on the track or thumb: center the thumb on the pointer and
    // keep dragging it from there. Arrows keep their normal line steps.
    bool jump() {
        if(pressed!=scrollbar_part::page_up && pressed!=scrollbar_part::page_down && pressed!=scrollbar_part::thumb) return false;
        pressed=scrollbar_part::thumb; grab=thumb_length()/2; return true;
    }
    void cancel() { pressed=scrollbar_part::none; }
    double drag(int y) const {
        return travel()>0?std::clamp(double(y-grab-arrow)/travel(),0.0,1.0)*maximum():position;
    }
    // Repeat only while still over the originally pressed part; page repeats
    // stop when the thumb reaches the pointer. Dragging never changes display.
    double step(int y,double line) const {
        if(hit(y)!=pressed) return position;
        double delta=0;
        switch(pressed) {
        case scrollbar_part::up: delta=-line; break;
        case scrollbar_part::down: delta=line; break;
        case scrollbar_part::page_up: delta=-page; break;
        case scrollbar_part::page_down: delta=page; break;
        default: break;
        }
        return std::clamp(position+delta,0.0,maximum());
    }
};

// Thin overlay scrollbar metrics and smooth expand/collapse geometry.
// Expanded width is 12 logical px (reduced from Windows' 17px SM_CXVSCROLL for a
// balanced expanded/collapsed ratio); collapsed thin thumb is 3 logical px with
// arrows and track hidden.
struct overlay_scrollbar_metrics {
    int expanded_width=12;
    int thin_width=3;
    int thin_margin=2;
    int expanded_inset=2;
    int arrow_height=12;
    int collapsed_pad=3;
};
inline overlay_scrollbar_metrics compute_overlay_scrollbar_metrics(unsigned dpi) {
    auto scale=[&](int px) { return std::max(1,int(std::lround(px*std::max(1U,dpi)/96.0))); };
    overlay_scrollbar_metrics m{};
    m.expanded_width=std::max(8,scale(12));
    m.thin_width=std::max(2,scale(3));
    m.thin_margin=std::max(1,scale(2));
    m.expanded_inset=std::max(1,scale(2));
    m.arrow_height=m.expanded_width;
    m.collapsed_pad=std::max(2,scale(3));
    return m;
}
struct overlay_thumb_rect { int left=0, top=0, right=0, bottom=0; };
// Interpolate thumb bounds between narrow (t=0, no arrows, full travel) and
// expanded (t=1, semi-transparent track with up/down arrows).
inline overlay_thumb_rect compute_overlay_thumb(
    const scrollbar_model& expanded_model,
    const overlay_scrollbar_metrics& metrics,
    int right_edge,int top_offset,double t) {
    t=std::clamp(t,0.0,1.0);
    scrollbar_model collapsed_model=expanded_model;
    collapsed_model.geometry(
        expanded_model.length,
        std::max(expanded_model.width,metrics.expanded_width),
        metrics.collapsed_pad,
        expanded_model.content,
        expanded_model.page,
        expanded_model.position);
    const int left0=right_edge-metrics.thin_margin-metrics.thin_width;
    const int right0=right_edge-metrics.thin_margin;
    const int top0=top_offset+collapsed_model.thumb_top();
    const int bot0=top0+collapsed_model.thumb_length();
    const int left1=right_edge-metrics.expanded_width+metrics.expanded_inset;
    const int right1=right_edge-metrics.expanded_inset;
    const int top1=top_offset+expanded_model.thumb_top();
    const int bot1=top1+expanded_model.thumb_length();
    auto lerp=[&](int a,int b) { return int(std::lround(a+(b-a)*t)); };
    const int l=lerp(left0,left1);
    const int r=std::max(l+1,lerp(right0,right1));
    const int tp=lerp(top0,top1);
    const int bt=std::max(tp+1,lerp(bot0,bot1));
    return {l,tp,r,bt};
}
// Neutral monotonic opacity progression for the thin overlay scrollbar thumb
// (suspended < idle_collapsed <= idle_expanded < hover < dragging), matching
// Windows 11 Fluent contrast so hover is not overly dark and dragging is
// always clearly deeper than hover regardless of host selection color.
inline unsigned overlay_scrollbar_thumb_alpha(bool suspended,bool pressed,bool hot,double ease) {
    if(suspended) return 35U;
    if(pressed) return 155U;
    if(hot) return 115U;
    return unsigned(std::lround(75.0+10.0*std::clamp(ease,0.0,1.0)));
}
}
