#include "GameUi.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ce::gameui
{
namespace
{
using Clock = std::chrono::steady_clock;
double dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }

bool nodeVisible(const Node& node) { return flag(node.properties, "visible", node.kind != "tooltip"); }
double positive(const var& properties, const char* kind, double fallback = 0)
{
    return std::max(0.0, number(properties, kind, fallback));
}

Rect inset(Rect area, double space)
{
    return {area.x + space, area.y + space, std::max(0.0, area.w - 2 * space),
        std::max(0.0, area.h - 2 * space)};
}
double dimension(const var& properties, double proposed, const char* low, const char* high)
{
    const auto minimum = positive(properties, low);
    return std::clamp(proposed, minimum, std::max(minimum, positive(properties, high, 8192)));
}
}

bool Rect::contains(Point point) const
{
    return w > 0 && h > 0 && point.x >= x && point.x < x + w && point.y >= y && point.y < y + h;
}
Rect Rect::intersect(Rect other) const
{
    const auto left = std::max(x, other.x), top = std::max(y, other.y);
    return {left, top, std::max(0.0, std::min(x+w, other.x+other.w)-left),
        std::max(0.0, std::min(y+h, other.y+other.h)-top)};
}
std::optional<Point> Plane::intersect(Vec3 eye, Vec3 ray, Point dimensions) const
{
    const Vec3 normal{across.y*down.z-across.z*down.y, across.z*down.x-across.x*down.z,
        across.x*down.y-across.y*down.x};
    const auto denominator = dot(normal, ray);
    const auto aa = dot(across, across), ad = dot(across, down), dd = dot(down, down);
    const auto determinant = aa*dd-ad*ad;
    if (std::abs(denominator) < 1e-9 || determinant < 1e-12) return {};
    const auto t = dot(normal, sub(origin, eye))/denominator;
    if (t < 0 || !std::isfinite(t)) return {};
    const auto offset = sub({eye.x+t*ray.x, eye.y+t*ray.y, eye.z+t*ray.z}, origin);
    return Point{(dot(offset, across)*dd-dot(offset, down)*ad)/determinant*dimensions.x,
        (dot(offset, down)*aa-dot(offset, across)*ad)/determinant*dimensions.y};
}
Point Placement::toCanvas(Point p) const { return {(p.x-screen.x)*extent.x/screen.w, (p.y-screen.y)*extent.y/screen.h}; }
Rect Placement::toScreen(Rect box) const
{
    const auto sx=screen.w/extent.x, sy=screen.h/extent.y;
    return {screen.x+sx*box.x, screen.y+sy*box.y, sx*box.w, sy*box.h};
}
Placement Placement::fit(Rect viewport, Point extent, bool stretch)
{
    if (stretch) return {viewport, extent};
    const auto factor = std::min(viewport.w/extent.x, viewport.h/extent.y);
    const auto width=extent.x*factor, height=extent.y*factor;
    return {{viewport.x+(viewport.w-width)/2, viewport.y+(viewport.h-height)/2, width, height}, extent};
}

void Instance::layout()
{
    if (!dirty_) return;
    const auto start=Clock::now();
    boxes_.clear();
    const Rect area{0,0,interface_.extent.x,interface_.extent.y};
    if (shown_) arrange({}, area, area, true, 0);
    dirty_=false;
    layoutMicros_=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
}

void Instance::arrange(const String& parent, Rect area, Rect clip, bool enabled, int depth)
{
    if (depth > 32 || clip.w <= 0 || clip.h <= 0) return;
    const auto* container = find(parent);
    const auto properties = container ? container->properties : var{};
    const auto containerStyle = container ? style(*container) : var{};
    const auto padding=positive(properties,"padding",positive(containerStyle,"padding"));
    const auto spacing=positive(properties,"gap",positive(containerStyle,"gap",6));
    auto inside=inset(area,padding);
    const auto mode=text(properties,"layout","absolute");
    const auto columns=std::clamp(static_cast<int>(number(properties,"columns",2)),1,32);
    double offset=0;
    int index=0;
    if (container && container->kind=="scroll") inside.y -= scroll_[parent];
    if (container && container->kind=="tabs") {
        inside.y += 37;
        inside.h = std::max(0.0, inside.h-37);
    }
    const auto tabIndex = static_cast<int>(number(properties,"selectedIndex"));
    const auto tabItems = get(properties,"items");
    const auto selectedTab = tabItems.isArray() ? tabItems.getArray()->operator[](tabIndex).toString() : String{};

    for (const auto& child : interface_.nodes) {
        if (child.parent != parent || !nodeVisible(child)) continue;
        const auto opts=child.properties;
        const auto childStyle=style(child);
        const auto tab=text(opts,"tab");
        if (tab.isNotEmpty() && selectedTab != tab) continue;
        const auto margin=positive(opts,"margin",positive(childStyle,"margin"));
        auto b=inset(inside,margin);
        const auto font=positive(opts,"fontSize",positive(childStyle,"fontSize",16));
        auto width=flag(opts,"autoWidth") ? text(opts,"text").length()*font*0.59+20 : positive(opts,"width",144);
        auto height=flag(opts,"autoHeight") ? font*1.45+12 : positive(opts,"height",36);
        if (flag(opts,"relative")) { width*=inside.w; height*=inside.h; }
        if (mode=="grid") {
            width=std::max(0.0,(inside.w-(columns-1)*spacing)/columns-2*margin);
            height=positive(properties,"rowHeight",height)-2*margin;
            b.x=inside.x+(index%columns)*(width+2*margin+spacing)+margin;
            b.y=inside.y+(index/columns)*(height+2*margin+spacing)+margin;
        } else if (mode=="horizontal" || mode=="vertical") {
            const auto alignment=text(opts,"align",text(properties,"align","start"));
            if (mode=="horizontal") {
                b.x+=offset;
                if (alignment=="center") b.y=inside.y+(inside.h-height)/2;
                if (alignment=="end") b.y=inside.y+inside.h-height-margin;
                if (alignment=="stretch") height=b.h;
            } else {
                b.y+=offset;
                if (alignment=="center") b.x=inside.x+(inside.w-width)/2;
                if (alignment=="end") b.x=inside.x+inside.w-width-margin;
                if (alignment=="stretch") width=b.w;
            }
        } else {
            const bool relative=flag(opts,"relative");
            b.x+=number(opts,"x")*(relative ? inside.w : 1);
            b.y+=number(opts,"y")*(relative ? inside.h : 1);
            const auto left=get(opts,"left"), top=get(opts,"top"), right=get(opts,"right"), bottom=get(opts,"bottom");
            if (!left.isVoid()) b.x=inside.x+static_cast<double>(left)+margin;
            if (!top.isVoid()) b.y=inside.y+static_cast<double>(top)+margin;
            if (!right.isVoid()) {
                if (left.isVoid()) b.x=inside.x+inside.w-static_cast<double>(right)-width-margin;
                else width=inside.x+inside.w-static_cast<double>(right)-margin-b.x;
            }
            if (!bottom.isVoid()) {
                if (top.isVoid()) b.y=inside.y+inside.h-static_cast<double>(bottom)-height-margin;
                else height=inside.y+inside.h-static_cast<double>(bottom)-margin-b.y;
            }
        }
        b.w=dimension(opts,width,"minWidth","maxWidth");
        b.h=dimension(opts,height,"minHeight","maxHeight");
        if (mode=="horizontal") offset+=b.w+spacing+2*margin;
        if (mode=="vertical") offset+=b.h+spacing+2*margin;
        ++index;
        const bool active=enabled && flag(opts,"enabled",true);
        boxes_.push_back({child.id,b,clip,active});
        const auto childClip=flag(opts,"clip",child.kind=="scroll" || child.kind=="tabs") ? clip.intersect(b) : clip;
        arrange(child.id,b,childClip,active,depth+1);
    }
}
}
