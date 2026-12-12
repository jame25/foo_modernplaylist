#pragma once
#include <algorithm>
#include <vector>
#include <numeric>
#include <string>
namespace modern_playlist {
struct manager_status_geometry { int count_width, button_width; };
inline manager_status_geometry manager_status_layout(int width,int desired_button_width,int button_count=2) {
    width=std::max(0,width);
    button_count=std::max(1,button_count);
    const int button=std::min(std::max(0,desired_button_width),width/(button_count+1));
    return {width-button_count*button,button};
}
struct tab_list_slot { int left, right; };
// Right-side horizontal span reserved for the overflow playlist button, aligned
// with the search row's three right-hand buttons (Ungrouped / Grouped / Sort).
// Shared by layout() when overflowing and show_tab_list() when middle-clicking.
inline tab_list_slot manager_list_slot(int width,int button_width,int spacing) {
    width=std::max(0,width); button_width=std::max(0,button_width); spacing=std::max(0,spacing);
    const int slot3_x=std::max(0,width-spacing-button_width);
    const int slot2_x=std::max(0,slot3_x-spacing-button_width);
    const int slot1_x=std::max(0,slot2_x-spacing-button_width);
    const int list_w=std::min(button_width,std::max(0,slot2_x-spacing-slot1_x));
    return {slot1_x,slot1_x+list_w};
}
inline std::wstring manager_status_text(bool active,size_t total,size_t selected=0,size_t shown=size_t(-1)) {
    if(!active) return L"No active playlist";
    if(selected>0) return std::to_wstring(selected)+L"/"+std::to_wstring(total)+L" items";
    if(shown<total) return std::to_wstring(shown)+L"/"+std::to_wstring(total)+L" items";
    return std::to_wstring(total)+(total==1?L" item":L" items");
}
// One pixel coordinate system for painting, hit testing, scrolling and drops.
// Padding is empty strip before the first and after the last tab; it is part
// of the scrollable content, so both end tabs can show their outer flares.
struct manager_geometry {
    std::vector<int> widths;
    int offset=0, viewport=0, padding=0;
    int total() const { int value=widths.empty()?0:2*padding; for(auto width:widths) value+=width; return value; }
    void clamp() { offset=std::clamp(offset,0,std::max(0,total()-viewport)); }
    int left(int index) const { int x=padding-offset; for(int i=0;i<index;++i) x+=widths[i]; return x; }
    int hit(int x) const {
        if(x<0 || x>=viewport) return -1;
        int edge=padding-offset;
        if(x<edge) return -1;
        for(size_t i=0;i<widths.size();++i) { edge+=widths[i]; if(x<edge) return int(i); }
        return -1;
    }
    int insertion(int x) const {
        int edge=padding-offset;
        for(size_t i=0;i<widths.size();++i) { if(x<edge+widths[i]/2) return int(i); edge+=widths[i]; }
        return int(widths.size());
    }
    // Scroll just far enough to show the tab together with its flare padding,
    // or center the tab in the strip when requested (e.g. from the overflow list).
    void reveal(int index,bool center=false) {
        if(index<0 || size_t(index)>=widths.size()) return;
        const int x=left(index);
        if(center) {
            if(widths[index]>viewport-2*padding) offset+=x-padding;
            else offset+=x+widths[index]/2-viewport/2;
        } else {
            if(x<padding) offset+=x-padding;
            else if(x+widths[index]>viewport-padding) offset+=x+widths[index]-(viewport-padding);
        }
        clamp();
    }
};
inline int manager_drop_destination(int from,int before,int count,int pinned=-1) {
    if(from<0 || from>=count || from==pinned || before<0 || before>count) return -1;
    const int to=before>from?before-1:before;
    return pinned==0?std::max(1,to):to;
}
// Stable sorting keeps duplicate names in their existing order; the pinned
// library is excluded from the permutation's sortable range.
template<class Less> std::vector<size_t> manager_name_order(size_t count,bool pinned,Less less) {
    std::vector<size_t> order(count); std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin()+(pinned && count?1:0),order.end(),less);
    return order;
}

// Custom playlist overflow panel layout, hover-scroll, hit-testing, placement,
// and drag-and-drop insertion geometry (Edge bookmarks style).
enum class overflow_popup_zone { none, top_arrow, bottom_arrow, item };
struct overflow_popup_hit {
    overflow_popup_zone zone=overflow_popup_zone::none;
    int item=-1;
};
struct overflow_popup_metrics {
    int width=0, height=0;
    int border=1, pad_y=0, row_h=0, arrow_h=0;
    int item_count=0;
    int inner_top=0, inner_bottom=0;
    int content_height=0, max_scroll=0;
    bool overflowing=false;
};
struct overflow_popup_rect { int x=0, y=0, width=0, height=0; };

inline overflow_popup_metrics compute_overflow_popup_metrics(
    int item_count,int width,int row_h,int pad_y,int arrow_h,int max_height,int border=1) {
    overflow_popup_metrics m{};
    m.item_count=std::max(0,item_count);
    m.border=std::max(0,border);
    m.row_h=std::max(1,row_h);
    m.pad_y=std::max(0,pad_y);
    m.width=std::max(2*m.border+1,width);
    const int clamped_max_h=std::max(2*m.border+m.row_h,max_height);
    m.content_height=m.item_count*m.row_h;
    const int desired_h=2*m.border+2*m.pad_y+m.content_height;
    m.overflowing=desired_h>clamped_max_h;
    m.height=m.overflowing?clamped_max_h:desired_h;
    m.inner_top=m.border+m.pad_y;
    m.inner_bottom=std::max(m.inner_top,m.height-m.border-m.pad_y);
    if(m.overflowing) {
        const int visible_h=std::max(1,m.inner_bottom-m.inner_top);
        m.max_scroll=std::max(0,m.content_height-visible_h);
        const int max_arrow=std::max(0,(m.height-2*m.border-m.row_h)/2);
        m.arrow_h=std::min(std::max(0,arrow_h),max_arrow);
    } else {
        m.max_scroll=0;
        m.arrow_h=0;
    }
    return m;
}
inline int overflow_popup_clamp_scroll(const overflow_popup_metrics& m,int scroll_y) {
    return std::clamp(scroll_y,0,m.max_scroll);
}
inline bool overflow_popup_has_top_arrow(const overflow_popup_metrics& m,int scroll_y) {
    return m.overflowing && m.arrow_h>0 && overflow_popup_clamp_scroll(m,scroll_y)>0;
}
inline bool overflow_popup_has_bottom_arrow(const overflow_popup_metrics& m,int scroll_y) {
    return m.overflowing && m.arrow_h>0 && overflow_popup_clamp_scroll(m,scroll_y)<m.max_scroll;
}
inline int overflow_popup_list_top(const overflow_popup_metrics& m,int scroll_y) {
    return overflow_popup_has_top_arrow(m,scroll_y)?m.border+m.arrow_h:m.inner_top;
}
inline int overflow_popup_list_bottom(const overflow_popup_metrics& m,int scroll_y) {
    return overflow_popup_has_bottom_arrow(m,scroll_y)?m.height-m.border-m.arrow_h:m.inner_bottom;
}
inline overflow_popup_hit overflow_popup_hit_test(const overflow_popup_metrics& m,int scroll_y,int x,int y) {
    if(x<m.border || x>=m.width-m.border || y<m.border || y>=m.height-m.border) return {};
    scroll_y=overflow_popup_clamp_scroll(m,scroll_y);
    if(overflow_popup_has_top_arrow(m,scroll_y) && y<m.border+m.arrow_h)
        return {overflow_popup_zone::top_arrow,-1};
    if(overflow_popup_has_bottom_arrow(m,scroll_y) && y>=m.height-m.border-m.arrow_h)
        return {overflow_popup_zone::bottom_arrow,-1};
    const int list_top=overflow_popup_list_top(m,scroll_y);
    const int list_bottom=overflow_popup_list_bottom(m,scroll_y);
    if(y>=list_top && y<list_bottom && m.row_h>0) {
        const int content_y=y-m.inner_top+scroll_y;
        const int idx=content_y>=0?content_y/m.row_h:-1;
        if(idx>=0 && idx<m.item_count) return {overflow_popup_zone::item,idx};
    }
    return {};
}
inline int overflow_popup_scroll_step(const overflow_popup_metrics& m,int scroll_y,int direction,int step_px) {
    scroll_y=overflow_popup_clamp_scroll(m,scroll_y);
    if(!m.overflowing || direction==0 || step_px<=0) return scroll_y;
    return overflow_popup_clamp_scroll(m,scroll_y+(direction>0?step_px:-step_px));
}
inline int overflow_popup_ensure_visible(const overflow_popup_metrics& m,int scroll_y,int index) {
    scroll_y=overflow_popup_clamp_scroll(m,scroll_y);
    if(!m.overflowing || index<0 || index>=m.item_count) return scroll_y;
    if(index==0) return 0;
    if(index==m.item_count-1) return m.max_scroll;
    const int top_limit=m.border+m.arrow_h;
    const int bottom_limit=m.height-m.border-m.arrow_h;
    const int row_top=m.inner_top+index*m.row_h;
    const int row_bottom=row_top+m.row_h;
    if(row_top-scroll_y<top_limit) scroll_y=row_top-top_limit;
    else if(row_bottom-scroll_y>bottom_limit) scroll_y=row_bottom-bottom_limit;
    return overflow_popup_clamp_scroll(m,scroll_y);
}
inline int overflow_popup_insertion(const overflow_popup_metrics& m,int scroll_y,int y,int pinned=-1) {
    if(m.item_count<=0 || m.row_h<=0) return 0;
    scroll_y=overflow_popup_clamp_scroll(m,scroll_y);
    const int content_y=y-m.inner_top+scroll_y;
    int before=content_y<=0?0:std::min(m.item_count,(content_y+m.row_h/2)/m.row_h);
    if(pinned==0) before=std::max(1,before);
    return before;
}
inline overflow_popup_rect overflow_popup_placement(
    int anchor_left,int anchor_top,int anchor_right,int anchor_bottom,
    int work_left,int work_top,int work_right,int work_bottom,
    int width,int desired_height,bool manager_bottom) {
    const int work_w=std::max(1,work_right-work_left);
    const int work_h=std::max(1,work_bottom-work_top);
    width=std::clamp(width,1,work_w);
    const int height=std::clamp(desired_height,1,work_h);
    const int space_below=std::max(0,work_bottom-anchor_bottom);
    const int space_above=std::max(0,anchor_top-work_top);
    int y=work_top;
    if(!manager_bottom && height<=space_below) y=anchor_bottom;
    else if(manager_bottom && height<=space_above) y=anchor_top-height;
    else if(height<=space_below) y=anchor_bottom;
    else if(height<=space_above) y=anchor_top-height;
    else if(height<work_h) {
        y=manager_bottom
            ? std::clamp(anchor_top-height,work_top,work_bottom-height)
            : std::clamp(anchor_bottom,work_top,work_bottom-height);
    } else y=work_top;
    const bool overlaps_anchor_y=y<anchor_bottom && y+height>anchor_top;
    int x=anchor_right-width;
    if(overlaps_anchor_y && anchor_left-width>=work_left) x=anchor_left-width;
    x=std::clamp(x,work_left,std::max(work_left,work_right-width));
    return {x,y,width,height};
}

}
