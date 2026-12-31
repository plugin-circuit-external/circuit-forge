// VSTGUI on a canvas (2D context) in the page. It draws as VSTGUI's macOS platform does (mac/coregraphicsdevicecontext.mm): the
// same alignment to pixels, line offsets and clipping. Menus and text fields are VSTGUI's generic ones.

#include "vstgui_web.h"

#include "vstgui/lib/cclipboard.h"
#include "vstgui/lib/cdropsource.h"
#include "vstgui/lib/cframe.h"
#include "vstgui/lib/cinvalidrectlist.h"
#include "vstgui/lib/clinestyle.h"
#include "vstgui/lib/controls/coptionmenu.h"
#include "vstgui/lib/events.h"
#include "vstgui/lib/platform/common/fileresourceinputstream.h"
#include "vstgui/lib/platform/common/genericoptionmenu.h"
#include "vstgui/lib/platform/common/generictextedit.h"
#include "vstgui/lib/platform/common/gradientbase.h"
#include "vstgui/lib/platform/iplatformbitmap.h"
#include "vstgui/lib/platform/iplatformfileselector.h"
#include "vstgui/lib/platform/iplatformfont.h"
#include "vstgui/lib/platform/iplatformframe.h"
#include "vstgui/lib/platform/iplatformgraphicsdevice.h"
#include "vstgui/lib/platform/iplatformgraphicspath.h"
#include "vstgui/lib/platform/iplatformstring.h"
#include "vstgui/lib/platform/iplatformtaskexecutor.h"
#include "vstgui/lib/platform/iplatformtextedit.h"
#include "vstgui/lib/platform/iplatformtimer.h"
#include "vstgui/lib/platform/iplatformviewlayer.h"

#include <emscripten.h>

#include <cmath>
#include <cstdio>
#include <deque>
#include <stack>
#include <string>
#include <vector>

//==============================================================================
// Bitmaps are {source, width, height} in Module.bitmaps. Context 0 is the page's canvas, any other the bitmap of that number.
// clang-format off
EM_JS (void, web_setup, (), {
    Module.bitmaps = new Map();
    Module.nextBitmap = 1;
    Module.colour = c => `rgba(${c & 255},${c >> 8 & 255},${c >> 16 & 255},${(c >>> 24) / 255})`;
    Module.canvasOf = id => { // a decoded picture becomes a canvas when something wants to draw on it or read it
        const bitmap = Module.bitmaps.get(id);
        if (!(bitmap.source instanceof HTMLCanvasElement)) {
            const canvas = document.createElement("canvas");
            canvas.width = bitmap.width;
            canvas.height = bitmap.height;
            if (bitmap.source) canvas.getContext("2d").drawImage(bitmap.source, 0, 0);
            bitmap.source = canvas;
        }
        return bitmap.source;
    };
    Module.addBitmap = (source, width, height) => {
        Module.bitmaps.set(Module.nextBitmap, {source, width, height});
        return Module.nextBitmap++;
    };
})
EM_JS (int, web_bitmap_new, (int width, int height), { return Module.addBitmap(null, width, height); })
EM_JS (int, web_bitmap_named, (const char* name), {
    const image = Module["images"].get(UTF8ToString(name));
    return image ? Module.addBitmap(image, image.width, image.height) : 0;
})
EM_JS (int, web_bitmap_decode, (const uint8_t* data, int size), {
    const bytes = HEAPU8.slice(data, data + size), view = new DataView(bytes.buffer);
    if (size < 24 || view.getUint32(0) !== 0x89504e47) return 0;
    const id = Module.addBitmap(null, view.getUint32(16), view.getUint32(20)); // its size is known at once, the picture a moment later
    Module["decodeImage"](bytes).then(image => {
        const bitmap = Module.bitmaps.get(id);
        if (!bitmap || bitmap.source) return;
        bitmap.source = image;
        _web_redraw();
    }, error => console.error("[webclap-ui] a picture:", error));
    return id;
})
EM_JS (int, web_bitmap_width, (int id), { return Module.bitmaps.get(id).width; })
EM_JS (int, web_bitmap_height, (int id), { return Module.bitmaps.get(id).height; })
EM_JS (void, web_bitmap_free, (int id), { Module.bitmaps.delete(id); })
EM_JS (void, web_bitmap_read, (int id, uint8_t* pixels), {
    const canvas = Module.canvasOf(id);
    HEAPU8.set(canvas.getContext("2d").getImageData(0, 0, canvas.width, canvas.height).data, pixels);
})
EM_JS (void, web_bitmap_write, (int id, const uint8_t* pixels), {
    const canvas = Module.canvasOf(id), data = new ImageData(canvas.width, canvas.height);
    data.data.set(HEAPU8.subarray(pixels, pixels + data.data.length));
    canvas.getContext("2d").putImageData(data, 0, 0);
})
EM_JS (int, web_bitmap_png, (int id, uint8_t* pixels, int capacity), { // the size without pixels
    const text = atob(Module.canvasOf(id).toDataURL("image/png").split(",")[1]);
    if (pixels) for (let i = 0; i < Math.min(text.length, capacity); ++i) HEAPU8[pixels + i] = text.charCodeAt(i);
    return text.length;
})

EM_JS (void, web_enter, (int target, double base, double x, double y, double width, double height, const double* m, double alpha), {
    const c = Module.context = target ? Module.canvasOf(target).getContext("2d") : Module["canvas"].getContext("2d");
    c.save();
    c.setTransform(base, 0, 0, base, 0, 0);
    c.beginPath();
    c.rect(x, y, width, height);
    c.clip();
    m >>= 3;
    c.transform(HEAPF64[m], HEAPF64[m + 2], HEAPF64[m + 1], HEAPF64[m + 3], HEAPF64[m + 4], HEAPF64[m + 5]);
    c.globalAlpha = alpha;
    c.beginPath();
})
EM_JS (void, web_leave, (), { Module.context.restore(); })
EM_JS (void, web_translate, (double x, double y), { Module.context.translate(x, y); })
EM_JS (void, web_line_style, (double width, int cap, int join, const double* dashes, int count, double phase), {
    const c = Module.context;
    c.lineWidth = width;
    c.lineCap = ["butt", "round", "square"][cap];
    c.lineJoin = ["miter", "round", "bevel"][join];
    c.setLineDash(Array.from(HEAPF64.subarray(dashes >> 3, (dashes >> 3) + count)));
    c.lineDashOffset = phase;
})
// Adds to the current path. transform applies to the points, not to the line's width
EM_JS (void, web_path, (const double* data, int count, const double* m), {
    const c = Module.context, d = HEAPF64.subarray(data >> 3, (data >> 3) + count);
    c.save();
    if (m) {
        m >>= 3;
        c.transform(HEAPF64[m], HEAPF64[m + 2], HEAPF64[m + 1], HEAPF64[m + 3], HEAPF64[m + 4], HEAPF64[m + 5]);
    }
    for (let i = 0; i < count;) switch (d[i++]) {
        case 0: c.moveTo(d[i++], d[i++]); break;
        case 1: c.lineTo(d[i++], d[i++]); break;
        case 2: c.bezierCurveTo(d[i++], d[i++], d[i++], d[i++], d[i++], d[i++]); break;
        case 3: c.closePath(); break;
    }
    c.restore();
})
EM_JS (void, web_fill, (unsigned colour, bool evenOdd), {
    Module.context.fillStyle = Module.colour(colour);
    Module.context.fill(evenOdd ? "evenodd" : "nonzero");
})
EM_JS (void, web_stroke, (unsigned colour), {
    Module.context.strokeStyle = Module.colour(colour);
    Module.context.stroke();
})
// stops: pairs of place and colour. A radial gradient if radius isn't negative: from the point x1 y1 to the circle around x2 y2
EM_JS (void, web_gradient, (double x1, double y1, double x2, double y2, double radius, const double* stops, int count, bool evenOdd, bool stroke), {
    const c = Module.context, s = HEAPF64.subarray(stops >> 3, (stops >> 3) + 2 * count);
    const g = radius >= 0 ? c.createRadialGradient(x1, y1, 0, x2, y2, radius) : c.createLinearGradient(x1, y1, x2, y2);
    for (let i = 0; i < 2 * count; i += 2) g.addColorStop(Math.min(1, Math.max(0, s[i])), Module.colour(s[i + 1]));
    if (stroke) {
        c.strokeStyle = g;
        c.stroke();
    } else {
        c.fillStyle = g;
        c.fill(evenOdd ? "evenodd" : "nonzero");
    }
})
EM_JS (void, web_clear, (double x, double y, double width, double height), { Module.context.clearRect(x, y, width, height); })
EM_JS (void, web_image, (int id, double clipX, double clipY, double clipWidth, double clipHeight, double x, double y, double width, double height, double alpha, int quality), {
    const c = Module.context, bitmap = Module.bitmaps.get(id);
    if (!bitmap || !bitmap.source) return;
    c.rect(clipX, clipY, clipWidth, clipHeight);
    c.clip();
    c.globalAlpha *= alpha;
    c.imageSmoothingEnabled = quality !== 1;
    c.imageSmoothingQuality = quality === 3 ? "high" : "medium";
    c.drawImage(bitmap.source, x, y, width, height);
})
EM_JS (void, web_font, (const char* font), { Module.measure ||= document.createElement("canvas").getContext("2d"); Module.measure.font = Module.font = UTF8ToString(font); })
EM_JS (double, web_font_metric, (int which), {
    const m = Module.measure.measureText("H");
    return [m.fontBoundingBoxAscent, m.fontBoundingBoxDescent, m.actualBoundingBoxAscent][which];
})
EM_JS (double, web_text_width, (const char* text), { return Module.measure.measureText(UTF8ToString(text)).width; })
EM_JS (void, web_text, (const char* text, double x, double y, unsigned colour), {
    const c = Module.context;
    c.font = Module.font;
    c.fillStyle = Module.colour(colour);
    c.fillText(UTF8ToString(text), x, y);
})

EM_JS (void, web_cursor, (const char* name), { Module["canvas"].style.cursor = UTF8ToString(name); })
EM_JS (void, web_tooltip, (const char* text, double x, double y, double width, double height), { Module["tooltip"](text ? UTF8ToString(text) : "", x, y, width, height); })
EM_JS (void, web_copy, (const char* text), { Module["copy"](UTF8ToString(text)); })
EM_JS (int, web_num_fonts, (), { return Module["fonts"].length; })
EM_JS (char*, web_font_name, (int i), {
    const bytes = new TextEncoder().encode(Module["fonts"][i]), p = _malloc(bytes.length + 1);
    HEAPU8.set(bytes, p);
    HEAPU8[p + bytes.length] = 0;
    return p;
})
// clang-format on

namespace VSTGUI
{
namespace
{
using Matrix = CGraphicsTransform;

CPoint apply (const Matrix& m, CPoint p) { return m.transform (p); }
uint32_t rgba (CColor c) { return (uint32_t) (c.red | c.green << 8 | c.blue << 16) | (uint32_t) c.alpha << 24; }

/** For the canvas: m11 m12 m21 m22 dx dy. */
struct Raw
{
    explicit Raw (const Matrix& m) : v { m.m11, m.m12, m.m21, m.m22, m.dx, m.dy } {}
    double v[6];
};

//==============================================================================
class Bitmap final : public IPlatformBitmap
{
public:
    explicit Bitmap (int i) : id (i), size (web_bitmap_width (i), web_bitmap_height (i)) {}
    ~Bitmap() noexcept override { web_bitmap_free (id); }

    const CPoint& getSize() const override { return size; }
    void setScaleFactor (double factor) override { scaleFactor = factor; }
    double getScaleFactor() const override { return scaleFactor; }

    SharedPointer<IPlatformBitmapPixelAccess> lockPixels (bool alphaPremultiplied) override
    {
        return makeOwned<Access> (this, alphaPremultiplied);
    }

    const int id;

private:
    /** The canvas has the colours without alpha multiplied in. */
    struct Access final : IPlatformBitmapPixelAccess
    {
        Access (Bitmap* b, bool p) : bitmap (shared (b)), premultiplied (p), pixels ((size_t) (b->size.x * b->size.y) * 4)
        {
            web_bitmap_read (b->id, pixels.data());
            if (premultiplied)
                each ([] (int c, int a) { return (c * a + 127) / 255; });
        }
        ~Access() noexcept override
        {
            if (premultiplied)
                each ([] (int c, int a) { return a == 0 ? 0 : std::min (255, (c * 255 + a / 2) / a); });
            web_bitmap_write (bitmap->id, pixels.data());
        }
        template <typename F>
        void each (F&& f)
        {
            for (size_t i = 0; i < pixels.size(); i += 4)
                for (size_t c = 0; c < 3; ++c)
                    pixels[i + c] = (uint8_t) f (pixels[i + c], pixels[i + 3]);
        }
        uint8_t* getAddress() const override { return const_cast<uint8_t*> (pixels.data()); }
        uint32_t getBytesPerRow() const override { return (uint32_t) bitmap->size.x * 4; }
        PixelFormat getPixelFormat() const override { return kRGBA; }

        SharedPointer<Bitmap> bitmap;
        bool premultiplied;
        std::vector<uint8_t> pixels;
    };

    CPoint size;
    double scaleFactor = 1.0;
};

PlatformBitmapPtr bitmapOrNothing (int id) { return id == 0 ? nullptr : makeOwned<Bitmap> (id); }

//==============================================================================
/** As a list for web_path(): 0 move, 1 line, 2 curve, 3 close, each followed by its points. Arcs become curves. */
class Path final : public IPlatformGraphicsPath
{
public:
    explicit Path (PlatformGraphicsPathFillMode m = PlatformGraphicsPathFillMode::Winding) : fillMode (m) {}

    void beginSubpath (const CPoint& p) override { add (0, { p }); }
    void addLine (const CPoint& p) override { add (1, { p }); }
    void addBezierCurve (const CPoint& a, const CPoint& b, const CPoint& end) override { add (2, { a, b, end }); }
    void closeSubpath() override { add (3, {}); }
    void finishBuilding() override {}
    void addRect (const CRect& r) override
    {
        add (0, { r.getTopLeft() });
        add (1, { r.getTopRight() });
        add (1, { r.getBottomRight() });
        add (1, { r.getBottomLeft() });
        add (3, {});
    }
    void addEllipse (const CRect& r) override
    {
        beginSubpath ({ r.right, r.getCenter().y });
        curves (r, 0.0, 2.0 * M_PI);
        closeSubpath();
    }
    void addArc (const CRect& r, double startAngle, double endAngle, bool clockwise) override
    {
        const auto rx = r.getWidth() / 2.0, ry = r.getHeight() / 2.0;
        auto start = startAngle * M_PI / 180.0, end = endAngle * M_PI / 180.0;
        const auto isFull = std::abs (end - start) >= 2.0 * M_PI - 1e-9;
        if (rx != ry)
        {
            start = std::atan2 (std::sin (start) * rx, std::cos (start) * ry);
            end = std::atan2 (std::sin (end) * rx, std::cos (end) * ry);
        }
        auto sweep = isFull ? 2.0 * M_PI : std::fmod (clockwise ? end - start : start - end, 2.0 * M_PI);
        if (sweep < 0.0)
            sweep += 2.0 * M_PI;
        sweep = std::max (sweep, 1e-4); // a canvas leaves out what has no length, macOS draws its round ends: a knob at zero is a dot
        const CPoint first (r.getCenter().x + rx * std::cos (start), r.getCenter().y + ry * std::sin (start));
        add (data.empty() ? 0 : 1, { first });
        curves (r, start, clockwise ? sweep : -sweep);
    }

    bool hitTest (const CPoint& point, bool evenOdd, CGraphicsTransform* transform) const override
    {
        const auto p = transform == nullptr ? point : apply (*transform, point);
        int winding = 0, crossings = 0;
        CPoint start, last;
        const auto edge = [&] (CPoint to)
        {
            if ((last.y <= p.y) != (to.y <= p.y) && p.x < last.x + (p.y - last.y) / (to.y - last.y) * (to.x - last.x))
            {
                winding += to.y > last.y ? 1 : -1;
                ++crossings;
            }
            last = to;
        };
        each ([&] (int type, const CPoint* q)
        {
            if (type == 0)
            {
                edge (start);
                start = last = q[0];
            }
            else if (type == 1)
                edge (q[0]);
            else if (type == 2)
            {
                const auto from = last;
                for (int i = 1; i <= 16; ++i)
                {
                    const auto t = i / 16.0, u = 1.0 - t;
                    const auto at = [&] (double a, double b, double c, double d) { return u * u * u * a + 3 * u * u * t * b + 3 * u * t * t * c + t * t * t * d; };
                    edge ({ at (from.x, q[0].x, q[1].x, q[2].x), at (from.y, q[0].y, q[1].y, q[2].y) });
                }
            }
            else
                edge (start);
        });
        edge (start);
        return evenOdd ? (crossings & 1) != 0 : winding != 0;
    }

    CRect getBoundingBox() const override
    {
        CRect box;
        bool any = false;
        each ([&] (int type, const CPoint* q)
        {
            for (int i = 0; i < numPoints (type); ++i)
            {
                if (! any)
                    box = { q[i], CPoint() };
                any = true;
                box.left = std::min (box.left, q[i].x);
                box.right = std::max (box.right, q[i].x);
                box.top = std::min (box.top, q[i].y);
                box.bottom = std::max (box.bottom, q[i].y);
            }
        });
        return box;
    }
    PlatformGraphicsPathFillMode getFillMode() const override { return fillMode; }

    /** With every point changed. */
    template <typename F>
    Path with (F&& change) const
    {
        Path result (fillMode);
        each ([&] (int type, const CPoint* q)
        {
            result.data.push_back (type);
            for (int i = 0; i < numPoints (type); ++i)
            {
                const auto p = change (q[i]);
                result.data.insert (result.data.end(), { p.x, p.y });
            }
        });
        return result;
    }

    std::vector<double> data;

private:
    static int numPoints (int type) { return type == 3 ? 0 : type == 2 ? 3 : 1; }
    void add (int type, std::initializer_list<CPoint> points)
    {
        data.push_back (type);
        for (const auto& p : points)
            data.insert (data.end(), { p.x, p.y });
    }
    void curves (const CRect& r, double angle, double sweep)
    {
        const auto count = std::max (1, (int) std::ceil (std::abs (sweep) / (M_PI / 2.0) - 1e-9));
        const auto step = sweep / count, k = 4.0 / 3.0 * std::tan (step / 4.0);
        const auto at = [&r] (double x, double y) { return CPoint (r.getCenter().x + r.getWidth() / 2.0 * x, r.getCenter().y + r.getHeight() / 2.0 * y); };
        for (int i = 0; i < count; ++i, angle += step)
        {
            const auto c1 = std::cos (angle), s1 = std::sin (angle), c2 = std::cos (angle + step), s2 = std::sin (angle + step);
            addBezierCurve (at (c1 - k * s1, s1 + k * c1), at (c2 + k * s2, s2 - k * c2), at (c2, s2));
        }
    }
    template <typename F>
    void each (F&& use) const
    {
        for (size_t i = 0; i < data.size();)
        {
            const auto type = (int) data[i++];
            CPoint q[3];
            for (int n = 0; n < numPoints (type); ++n, i += 2)
                q[n] = { data[i], data[i + 1] };
            use (type, q);
        }
    }
    PlatformGraphicsPathFillMode fillMode;
};

struct PathFactory final : IPlatformGraphicsPathFactory
{
    PlatformGraphicsPathPtr createPath (PlatformGraphicsPathFillMode mode) override { return std::make_unique<Path> (mode); }
    PlatformGraphicsPathPtr createTextPath (const PlatformFontPtr&, UTF8StringPtr) override { return nullptr; } // a canvas doesn't tell a letter's outline
};

struct Gradient final : PlatformGradientBase
{
    std::vector<double> list() const
    {
        std::vector<double> result;
        for (const auto& [place, colour] : getColorStops())
            result.insert (result.end(), { place, (double) rgba (colour) });
        return result;
    }
};

//==============================================================================
class Device final : public IPlatformGraphicsDevice
{
public:
    PlatformGraphicsDeviceContextPtr createBitmapContext (const PlatformBitmapPtr& bitmap) const override;
};

struct DeviceFactory final : IPlatformGraphicsDeviceFactory
{
    PlatformGraphicsDevicePtr getDeviceForScreen (ScreenInfo::Identifier) const override { return device; }
    std::shared_ptr<Device> device = std::make_shared<Device>();
};

DeviceFactory& deviceFactory()
{
    static DeviceFactory factory;
    return factory;
}

class Context final : public IPlatformGraphicsDeviceContext, public IPlatformGraphicsDeviceContextGradientExt
{
public:
    Context (int t, double pixelsPerUnit, SharedPointer<Bitmap> b = nullptr) : target (t), base (pixelsPerUnit), bitmap (std::move (b)) {}

    const IPlatformGraphicsDevice& getDevice() const override { return *deviceFactory().device; }
    PlatformGraphicsPathFactoryPtr getGraphicsPathFactory() const override
    {
        static const auto factory = std::make_shared<PathFactory>();
        return factory;
    }
    bool beginDraw() const override { return true; }
    bool endDraw() const override { return true; }

    bool drawLine (LinePair line) const override { return drawLines ({ line }); }
    bool drawLines (const LineList& lines) const override
    {
        draw (integral(), [&]
        {
            Path path;
            for (const auto& [from, to] : lines)
            {
                path.beginSubpath (alignIf (from));
                path.addLine (alignIf (to));
            }
            if (integral())
                offsetLine();
            paint (path, false, true);
        });
        return true;
    }
    bool drawPolygon (const PointList& points, PlatformGraphicsDrawStyle style) const override
    {
        if (points.empty())
            return false;
        draw (integral(), [&]
        {
            Path path;
            for (size_t i = 0; i < points.size(); ++i)
                i == 0 ? path.beginSubpath (alignIf (points[i])) : path.addLine (alignIf (points[i]));
            paint (path, style);
        });
        return true;
    }
    bool drawRect (CRect rect, PlatformGraphicsDrawStyle style) const override
    {
        draw (integral(), [&]
        {
            auto r = withoutEdge (rect, style);
            if (integral())
            {
                r = align (r);
                if (style != PlatformGraphicsDrawStyle::Filled)
                    offsetLine();
            }
            Path path;
            path.addRect (r);
            paint (path, style);
        });
        return true;
    }
    bool drawArc (CRect rect, double startAngle, double endAngle, PlatformGraphicsDrawStyle style) const override
    {
        draw (integral(), [&]
        {
            Path path;
            path.addArc (rect, startAngle, endAngle, true);
            paint (path, style);
        });
        return true;
    }
    bool drawEllipse (CRect rect, PlatformGraphicsDrawStyle style) const override
    {
        draw (integral(), [&]
        {
            auto r = withoutEdge (rect, style);
            if (integral())
            {
                if (style != PlatformGraphicsDrawStyle::Filled)
                    offsetLine();
                r = align (r);
            }
            Path path;
            path.addEllipse (r);
            paint (path, style);
        });
        return true;
    }
    bool drawPoint (CPoint, CColor) const override { return false; }
    bool drawBitmap (IPlatformBitmap& platformBitmap, CRect dest, CPoint offset, double alpha, BitmapInterpolationQuality quality) const override
    {
        auto* image = dynamic_cast<Bitmap*> (&platformBitmap);
        if (image == nullptr)
            return false;
        draw (true, [&]
        {
            const auto factor = image->getScaleFactor();
            const auto corner = align (dest.getTopLeft());
            web_image (image->id, corner.x, corner.y, dest.getWidth(), dest.getHeight(), dest.left - offset.x, dest.top - offset.y,
                       image->getSize().x / factor, image->getSize().y / factor, alpha, (int) quality);
        });
        return true;
    }
    bool clearRect (CRect rect) const override
    {
        draw (integral(), [&]
        {
            const auto r = integral() ? align (rect) : rect;
            web_clear (r.left, r.top, r.getWidth(), r.getHeight());
        });
        return true;
    }
    bool drawGraphicsPath (IPlatformGraphicsPath& platformPath, PlatformGraphicsPathDrawMode mode, TransformMatrix* transform) const override
    {
        const auto* path = dynamic_cast<Path*> (&platformPath);
        if (path == nullptr)
            return false;
        draw (integral(), [&]
        {
            put (*path, transform, oddLine() ? 0.5 : 0.0);
            if (mode == PlatformGraphicsPathDrawMode::Stroked)
            {
                applyLineStyle();
                web_stroke (rgba (state.frameColor));
            }
            else
                web_fill (rgba (state.fillColor), mode == PlatformGraphicsPathDrawMode::FilledEvenOdd);
        });
        return true;
    }
    bool fillLinearGradient (IPlatformGraphicsPath& path, const IPlatformGradient& gradient, CPoint start, CPoint end, bool evenOdd, TransformMatrix* transform) const override
    {
        return fillGradient (path, gradient, evenOdd, transform, [&] { return std::array<double, 5> { alignIf (start).x, alignIf (start).y, alignIf (end).x, alignIf (end).y, -1.0 }; });
    }
    bool fillRadialGradient (IPlatformGraphicsPath& path, const IPlatformGradient& gradient, CPoint center, CCoord radius, CPoint originOffset, bool evenOdd, TransformMatrix* transform) const override
    {
        return fillGradient (path, gradient, evenOdd, transform, [&] { return std::array<double, 5> { center.x + originOffset.x, center.y + originOffset.y, center.x, center.y, radius }; });
    }
    bool drawLinearGradientLine (const PointList& line, const IPlatformGradient& platformGradient, CCoord lineWidth, LineCap cap, LineJoin join) const override
    {
        const auto* gradient = dynamic_cast<const Gradient*> (&platformGradient);
        if (gradient == nullptr)
            return false;
        if (line.empty())
            return true;
        draw (integral(), [&]
        {
            Path path;
            for (size_t i = 0; i < line.size(); ++i)
            {
                const auto p = integral() && state.drawMode.aliasing() ? align (line[i]) : line[i];
                i == 0 ? path.beginSubpath (p) : path.addLine (p);
            }
            put (path, nullptr, 0.0);
            web_line_style (lineWidth, (int) cap, (int) join, nullptr, 0, 0.0);
            const auto stops = gradient->list();
            const auto start = alignIf (line.front()), end = alignIf (line.back());
            web_gradient (start.x, start.y, end.x, end.y, -1.0, stops.data(), (int) stops.size() / 2, false, true);
        });
        return true;
    }

    void saveGlobalState() const override { stack.push (state); }
    void restoreGlobalState() const override
    {
        if (stack.empty())
            return;
        state = stack.top();
        stack.pop();
    }
    void setLineStyle (const CLineStyle& style) const override { state.lineStyle = style; }
    void setLineWidth (CCoord width) const override { state.lineWidth = width; }
    void setDrawMode (CDrawMode mode) const override { state.drawMode = mode; }
    void setClipRect (CRect clip) const override { state.clipRect = clip; }
    void setFillColor (CColor color) const override { state.fillColor = color; }
    void setFrameColor (CColor color) const override { state.frameColor = color; }
    void setGlobalAlpha (double alpha) const override { state.globalAlpha = alpha; }
    void setTransformMatrix (const TransformMatrix& tm) const override { state.tm = tm; }
    const IPlatformGraphicsDeviceContextBitmapExt* asBitmapExt() const override { return nullptr; } // VSTGUI does it with drawBitmap()

    void drawText (const char* text, CPoint p, CColor color, bool underline, bool strikeThrough, double size, double xHeight) const
    {
        draw (integral(), [&]
        {
            p = alignIf (p);
            web_text (text, p.x, p.y, rgba (color));
            if (! underline && ! strikeThrough)
                return;
            const auto width = web_text_width (text), thickness = std::max (1.0, size / 14.0);
            Path path;
            if (underline)
                path.addRect ({ p.x, p.y + thickness, p.x + width, p.y + 2.0 * thickness });
            if (strikeThrough)
                path.addRect ({ p.x, p.y - xHeight / 2.0 - thickness, p.x + width, p.y - xHeight / 2.0 });
            put (path, nullptr, 0.0);
            web_fill (rgba (color), false);
        });
    }

private:
    struct State
    {
        CLineStyle lineStyle { kLineSolid };
        CCoord lineWidth = 1.0;
        CDrawMode drawMode;
        CRect clipRect;
        CColor fillColor, frameColor;
        double globalAlpha = 1.0;
        TransformMatrix tm;
    };

    bool integral() const { return state.drawMode.integralMode(); }

    template <typename F>
    void draw (bool aligned, F&& proc) const
    {
        if (state.clipRect.isEmpty())
            return;
        const auto toPixels = Matrix().scale (base, base);
        ctm = toPixels;
        auto clip = state.clipRect;
        auto tm = state.tm;
        if (aligned)
        {
            clip = align (clip);
            const auto d = align (CPoint (tm.dx, tm.dy));
            tm.dx = d.x;
            tm.dy = d.y;
        }
        ctm = toPixels * tm;
        web_enter (target, base, clip.left, clip.top, clip.getWidth(), clip.getHeight(), Raw (tm).v, state.globalAlpha);
        proc();
        web_leave();
    }

    // To whole pixels
    CPoint align (CPoint p) const
    {
        p = apply (ctm, p);
        return apply (ctm.inverse(), { std::round (p.x), std::round (p.y) });
    }
    CPoint alignIf (CPoint p) const { return integral() ? align (p) : p; }
    CRect align (const CRect& r) const
    {
        const auto origin = align (r.getTopLeft());
        auto sizeOnly = ctm;
        sizeOnly.dx = sizeOnly.dy = 0.0;
        const auto size = apply (sizeOnly, { r.getWidth(), r.getHeight() });
        return { origin, apply (sizeOnly.inverse(), { std::round (size.x), std::round (size.y) }) };
    }

    static CRect withoutEdge (CRect r, PlatformGraphicsDrawStyle style)
    {
        if (style != PlatformGraphicsDrawStyle::Filled)
        {
            r.right -= 1.0;
            r.bottom -= 1.0;
        }
        return r;
    }
    bool oddLine() const { return std::floor (state.lineWidth) == state.lineWidth && (int) state.lineWidth % 2 != 0; }
    void offsetLine() const
    {
        if (! oddLine())
            return;
        web_translate (0.5, 0.5);
        ctm = ctm * Matrix().translate (0.5, 0.5);
    }
    void applyLineStyle() const
    {
        const auto cap = state.lineStyle.getLineCap();
        const auto join = state.lineStyle.getLineJoin();
        std::vector<double> dashes;
        for (uint32_t i = 0; i < state.lineStyle.getDashCount(); ++i)
            dashes.push_back (state.lineWidth * state.lineStyle.getDashLengths()[i]);
        web_line_style (state.lineWidth, cap == CLineStyle::kLineCapRound ? 1 : cap == CLineStyle::kLineCapSquare ? 2 : 0,
                        join == CLineStyle::kLineJoinRound ? 1 : join == CLineStyle::kLineJoinBevel ? 2 : 0, dashes.data(), (int) dashes.size(), state.lineStyle.getDashPhase());
    }
    void put (const Path& path, const TransformMatrix* transform, double lineOffset) const
    {
        const auto send = [&] (const Path& p)
        {
            if (transform != nullptr)
                web_path (p.data.data(), (int) p.data.size(), Raw (*transform).v);
            else
                web_path (p.data.data(), (int) p.data.size(), nullptr);
        };
        if (! integral() || ! state.drawMode.aliasing())
            return send (path);
        const auto before = ctm;
        if (transform != nullptr)
            ctm = ctm * *transform;
        ctm = ctm * Matrix().translate (lineOffset, lineOffset);
        const auto aligned = path.with ([this] (CPoint p) { return align (p); });
        ctm = before;
        send (aligned);
    }
    void paint (const Path& path, bool fill, bool stroke) const
    {
        web_path (path.data.data(), (int) path.data.size(), nullptr);
        if (fill)
            web_fill (rgba (state.fillColor), false);
        if (! stroke)
            return;
        applyLineStyle();
        web_stroke (rgba (state.frameColor));
    }
    void paint (const Path& path, PlatformGraphicsDrawStyle style) const
    {
        paint (path, style != PlatformGraphicsDrawStyle::Stroked, style != PlatformGraphicsDrawStyle::Filled);
    }
    template <typename Geometry>
    bool fillGradient (IPlatformGraphicsPath& platformPath, const IPlatformGradient& platformGradient, bool evenOdd, TransformMatrix* transform, Geometry&& geometry) const
    {
        const auto* path = dynamic_cast<Path*> (&platformPath);
        const auto* gradient = dynamic_cast<const Gradient*> (&platformGradient);
        if (path == nullptr || gradient == nullptr)
            return false;
        draw (integral(), [&]
        {
            put (*path, transform, 0.0);
            const auto stops = gradient->list();
            const auto [x1, y1, x2, y2, radius] = geometry();
            web_gradient (x1, y1, x2, y2, radius, stops.data(), (int) stops.size() / 2, evenOdd, false);
        });
        return true;
    }

    const int target;
    const double base;
    const SharedPointer<Bitmap> bitmap; // stays alive
    mutable State state;
    mutable std::stack<State> stack;
    mutable Matrix ctm;
};

PlatformGraphicsDeviceContextPtr Device::createBitmapContext (const PlatformBitmapPtr& platformBitmap) const
{
    auto bitmap = platformBitmap.cast<Bitmap>();
    return bitmap == nullptr ? nullptr : std::make_shared<Context> (bitmap->id, bitmap->getScaleFactor(), shared (bitmap));
}

//==============================================================================
struct Text final : IPlatformString
{
    explicit Text (UTF8StringPtr t) { setUTF8String (t); }
    void setUTF8String (UTF8StringPtr t) override { text = t == nullptr ? "" : t; }
    std::string text;
};

class Font final : public IPlatformFont, public IFontPainter
{
public:
    Font (const UTF8String& family, double s, int32_t st) : size (s), style (st)
    {
        std::string name = family.getString();
        name.erase (std::remove (name.begin(), name.end(), '"'), name.end());
        char number[32];
        std::snprintf (number, sizeof (number), "%.4gpx", size);
        font = std::string ((style & kItalicFace) != 0 ? "italic " : "") + ((style & kBoldFace) != 0 ? "bold " : "") + number + " \"" + name + "\", Arial, sans-serif";
        web_font (font.c_str());
        ascent = web_font_metric (0);
        descent = web_font_metric (1);
        capHeight = web_font_metric (2);
    }
    double getAscent() const override { return ascent; }
    double getDescent() const override { return descent; }
    double getLeading() const override { return 0.0; }
    double getCapHeight() const override { return capHeight; }
    const IFontPainter* getPainter() const override { return this; }

    void drawString (const PlatformGraphicsDeviceContextPtr& context, IPlatformString* string, const CPoint& p, const CColor& color, bool) const override
    {
        const auto web = std::dynamic_pointer_cast<Context> (context);
        const auto* text = dynamic_cast<Text*> (string);
        if (web == nullptr || text == nullptr)
            return;
        web_font (font.c_str());
        web->drawText (text->text.c_str(), p, color, (style & kUnderlineFace) != 0, (style & kStrikethroughFace) != 0, size, capHeight * 0.7);
    }
    CCoord getStringWidth (const PlatformGraphicsDeviceContextPtr&, IPlatformString* string, bool) const override
    {
        const auto* text = dynamic_cast<Text*> (string);
        if (text == nullptr)
            return 0.0;
        web_font (font.c_str());
        return web_text_width (text->text.c_str());
    }

private:
    std::string font;
    double size, ascent = 0.0, descent = 0.0, capHeight = 0.0;
    int32_t style;
};

//==============================================================================
class PlatformTimer final : public IPlatformTimer
{
public:
    explicit PlatformTimer (IPlatformTimerCallback* c) : callback (c) {}
    ~PlatformTimer() noexcept override { stop(); }
    bool start (uint32_t fireTime) override
    {
        stop();
        interval = std::max<uint32_t> (1, fireTime);
        next = emscripten_get_now() + interval;
        all().push_back (this);
        return true;
    }
    bool stop() override
    {
        all().erase (std::remove (all().begin(), all().end(), this), all().end());
        return true;
    }
    static void tick()
    {
        const auto now = emscripten_get_now();
        const auto due = all(); // a callback may add or stop timers
        for (auto* timer : due)
            if (std::find (all().begin(), all().end(), timer) != all().end() && now >= timer->next)
            {
                const auto alive = shared (timer);
                timer->next = now + timer->interval;
                timer->callback->fire();
            }
    }

private:
    static std::vector<PlatformTimer*>& all()
    {
        static std::vector<PlatformTimer*> timers;
        return timers;
    }
    IPlatformTimerCallback* callback;
    double interval = 0.0, next = 0.0;
};

/** No threads: every task waits for the next tick. */
struct Executor final : IPlatformTaskExecutor
{
    const Tasks::Queue& getMainQueue() const override { return mainQueue; }
    const Tasks::Queue& getBackgroundQueue() const override { return backgroundQueue; }
    Tasks::Queue makeSerialQueue (const char*) const override { return { nextQueue++ }; }
    void releaseSerialQueue (const Tasks::Queue&) const override {}
    void schedule (const Tasks::Queue&, Tasks::Task&& task) const override { tasks.push_back (std::move (task)); }
    void waitAllTasksExecuted (const Tasks::Queue&) const override { run(); }
    void waitAllTasksExecuted() const override { run(); }
    void run() const
    {
        for (auto count = tasks.size(); count > 0 && ! tasks.empty(); --count)
        {
            const auto task = std::move (tasks.front());
            tasks.pop_front();
            task();
        }
    }
    const Tasks::Queue mainQueue { 0 }, backgroundQueue { 1 };
    mutable uint64_t nextQueue = 2;
    mutable std::deque<Tasks::Task> tasks;
};

Executor& executor()
{
    static Executor e;
    return e;
}

//==============================================================================
double scale = 1.0; // pixels per unit
std::string clipboard;

class Frame final : public IPlatformFrame, public IGenericOptionMenuListener
{
public:
    Frame (IPlatformFrameCallback* callback, const CRect& r) : IPlatformFrame (callback), size (r) { current = this; }
    ~Frame() noexcept override
    {
        if (current == this)
            current = nullptr;
    }
    static Frame* current;

    bool getGlobalPosition (CPoint& p) const override
    {
        p = {};
        return true;
    }
    bool setSize (const CRect& r) override
    {
        size = r;
        redraw();
        return true;
    }
    bool getSize (CRect& r) const override
    {
        r = size;
        return true;
    }
    bool getCurrentMousePosition (CPoint& p) const override
    {
        p = mouse;
        return true;
    }
    bool getCurrentMouseButtons (CButtonState& result) const override
    {
        result = ((buttons & 1) != 0 ? kLButton : 0) | ((buttons & 2) != 0 ? kRButton : 0) | ((buttons & 4) != 0 ? kMButton : 0);
        return true;
    }
    bool getCurrentModifiers (Modifiers& result) const override
    {
        result = modifiers;
        return true;
    }
    bool setMouseCursor (CCursorType type) override
    {
        static constexpr const char* names[] = { "default", "wait", "ew-resize", "ns-resize", "move", "nesw-resize", "nwse-resize", "copy", "not-allowed", "pointer", "text" };
        web_cursor ((size_t) type < std::size (names) ? names[type] : "default");
        return true;
    }
    bool invalidRect (const CRect& r) override
    {
        auto whole = r;
        whole.bound (CRect (CPoint(), size.getSize()));
        if (whole.isEmpty())
            return true;
        // To whole pixels: a clip in between would show an edge
        dirty.add ({ std::floor (whole.left * scale) / scale, std::floor (whole.top * scale) / scale, std::ceil (whole.right * scale) / scale, std::ceil (whole.bottom * scale) / scale });
        return true;
    }
    bool scrollRect (const CRect&, const CPoint&) override { return false; }
    bool showTooltip (const CRect& r, const char* text) override
    {
        web_tooltip (text, r.left, r.top, r.getWidth(), r.getHeight());
        return true;
    }
    bool hideTooltip() override
    {
        web_tooltip (nullptr, 0, 0, 0, 0);
        return true;
    }
    void* getPlatformRepresentation() const override { return const_cast<Frame*> (this); }
    SharedPointer<IPlatformTextEdit> createPlatformTextEdit (IPlatformTextEditCallback* edit) override { return makeOwned<GenericTextEdit> (edit); }
    SharedPointer<IPlatformOptionMenu> createPlatformOptionMenu() override
    {
        auto menu = makeOwned<GenericOptionMenu> (dynamic_cast<CFrame*> (frame), MouseEventButtonState (MouseButton::Left), theme == nullptr ? GenericOptionMenuTheme() : *theme);
        menu->setListener (this);
        return menu;
    }
    SharedPointer<IPlatformViewLayer> createPlatformViewLayer (IPlatformViewLayerDelegate*, IPlatformViewLayer*) override { return nullptr; } // optional
#if VSTGUI_ENABLE_DEPRECATED_METHODS
    DragResult doDrag (IDataPackage*, const CPoint&, CBitmap*) override { return kDragError; }
#endif
    bool doDrag (const DragDescription&, const SharedPointer<IDragCallback>&) override { return false; }
    PlatformType getPlatformType() const override { return PlatformType::kDefaultNative; }
    void onFrameClosed() override { frame = nullptr; }
    Optional<UTF8String> convertCurrentKeyEventToText() override { return keyText.empty() ? Optional<UTF8String>() : Optional<UTF8String> (UTF8String (keyText)); }
    bool setupGenericOptionMenu (bool, GenericOptionMenuTheme* t) override // always the generic one
    {
        theme = t == nullptr ? nullptr : std::make_unique<GenericOptionMenuTheme> (*t);
        return true;
    }
    void optionMenuPopupStarted() override {}
    void optionMenuPopupStopped() override {}

    void redraw() { invalidRect ({ CPoint(), size.getSize() }); }
    void draw()
    {
        if (frame == nullptr || dirty.empty())
            return;
        const auto rects = std::exchange (dirty, {}).data();
        const auto context = std::make_shared<Context> (0, scale);
        for (const auto& r : rects)
        {
            context->setClipRect (r);
            context->clearRect (r);
        }
        frame->platformDrawRects (context, scale, rects);
    }
    bool send (Event& event)
    {
        const auto alive = shared (this);
        if (frame != nullptr)
            frame->platformOnEvent (event);
        return (bool) event.consumed;
    }
    IPlatformFrameCallback* callback() const { return frame; }

    CPoint mouse;
    uint32_t buttons = 0;
    Modifiers modifiers;
    std::string keyText;
    bool ignoreUntilDown = false;

private:
    CRect size;
    CInvalidRectList dirty;
    std::unique_ptr<GenericOptionMenuTheme> theme;
};
Frame* Frame::current = nullptr;

Modifiers toModifiers (uint32_t bits)
{
    Modifiers m;
    if ((bits & 1) != 0) m.add (ModifierKey::Shift);
    if ((bits & 2) != 0) m.add (ModifierKey::Alt);
    if ((bits & 4) != 0) m.add (ModifierKey::Control);
    if ((bits & 8) != 0) m.add (ModifierKey::Super);
    return m;
}

MouseEventButtonState toButtons (uint32_t bits)
{
    MouseEventButtonState b;
    if ((bits & 1) != 0) b.add (MouseButton::Left);
    if ((bits & 2) != 0) b.add (MouseButton::Right);
    if ((bits & 4) != 0) b.add (MouseButton::Middle);
    return b;
}
} // namespace

//==============================================================================
namespace Web
{
void tick (bool draw)
{
    PlatformTimer::tick();
    executor().run();
    if (draw && Frame::current != nullptr)
        Frame::current->draw();
}

void setScale (double pixelsPerUnit)
{
    scale = pixelsPerUnit;
    if (auto* f = Frame::current)
    {
        if (f->callback() != nullptr)
            f->callback()->platformScaleFactorChanged (scale);
        f->redraw();
    }
}

void setPasted (const char* text) { clipboard = text; }

bool pointer (Pointer type, double x, double y, uint32_t buttons, uint32_t modifiers, uint32_t clicks)
{
    auto* f = Frame::current;
    if (f == nullptr)
        return false;
    const auto released = f->buttons;
    f->mouse = { x, y };
    f->modifiers = toModifiers (modifiers);
    f->buttons = buttons;
    const auto fill = [&] (auto&& event, uint32_t which)
    {
        event.mousePosition = f->mouse;
        event.modifiers = f->modifiers;
        event.buttonState = toButtons (which);
        event.timestamp = (uint64_t) emscripten_get_now();
        return f->send (event);
    };
    switch (type)
    {
        case Pointer::down:
        {
            MouseDownEvent event;
            event.clickCount = clicks;
            const auto used = fill (event, buttons);
            if (Frame::current != nullptr)
                Frame::current->ignoreUntilDown = event.ignoreFollowUpMoveAndUpEvents();
            return used;
        }
        case Pointer::move:
            return ! f->ignoreUntilDown && fill (MouseMoveEvent(), buttons);
        case Pointer::up:
        {
            if (std::exchange (f->ignoreUntilDown, false))
                return false;
            MouseUpEvent event;
            event.clickCount = clicks;
            return fill (event, released);
        }
        case Pointer::leave:
            return fill (MouseExitEvent(), buttons);
        case Pointer::cancel:
        {
            MouseCancelEvent event;
            f->ignoreUntilDown = false;
            return f->send (event);
        }
    }
    return false;
}

bool wheel (double x, double y, double deltaX, double deltaY, uint32_t modifiers)
{
    auto* f = Frame::current;
    if (f == nullptr)
        return false;
    f->mouse = { x, y };
    MouseWheelEvent event;
    event.mousePosition = f->mouse;
    event.modifiers = f->modifiers = toModifiers (modifiers);
    event.deltaX = deltaX;
    event.deltaY = deltaY;
    event.timestamp = (uint64_t) emscripten_get_now();
    return f->send (event);
}

bool key (bool isDown, const char* text, uint32_t virtualKey, uint32_t modifiers, bool isRepeat)
{
    auto* f = Frame::current;
    if (f == nullptr)
        return false;
    KeyboardEvent event (isDown ? EventType::KeyDown : EventType::KeyUp);
    event.modifiers = f->modifiers = toModifiers (modifiers);
    event.virt = static_cast<VirtualKey> (virtualKey);
    event.isRepeat = isRepeat;
    event.timestamp = (uint64_t) emscripten_get_now();
    const std::u32string characters = [text]
    {
        std::u32string result; // the page sends valid UTF-8
        for (const auto* p = reinterpret_cast<const unsigned char*> (text); *p != 0;)
        {
            const auto more = *p < 0x80 ? 0 : *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
            char32_t c = more == 0 ? *p : *p & (0x3f >> more);
            ++p;
            for (int i = 0; i < more && *p != 0; ++i, ++p)
                c = c << 6 | (*p & 0x3f);
            result += c;
        }
        return result;
    }();
    if (! characters.empty()) // lower case with Shift too, as VSTGUI's own platforms send it: plugins compare with 'z' and the modifier
        event.character = characters.front() >= U'A' && characters.front() <= U'Z' ? characters.front() + (U'a' - U'A') : characters.front();
    f->keyText = isDown && (modifiers & 12) == 0 ? text : "";
    const auto used = f->send (event);
    if (Frame::current != nullptr)
        Frame::current->keyText.clear();
    return used;
}

void focus (bool hasFocus)
{
    if (auto* f = Frame::current; f != nullptr && f->callback() != nullptr)
    {
        f->callback()->platformOnActivate (hasFocus);
        if (Frame::current != nullptr && Frame::current->callback() != nullptr)
            Frame::current->callback()->platformOnWindowActivate (hasFocus);
    }
}
} // namespace Web

//==============================================================================
uint64_t WebFactory::getTicks() const noexcept { return (uint64_t) emscripten_get_now(); }
PlatformFramePtr WebFactory::createFrame (IPlatformFrameCallback* frame, const CRect& size, void*, PlatformType, IPlatformFrameConfig*) const noexcept { return makeOwned<Frame> (frame, size); }
PlatformFontPtr WebFactory::createFont (const UTF8String& name, const CCoord& size, const int32_t& style) const noexcept { return makeOwned<Font> (name, size, style); }
PlatformBitmapPtr WebFactory::createBitmap (const CPoint& size) const noexcept { return size.x < 1 || size.y < 1 ? nullptr : bitmapOrNothing (web_bitmap_new ((int) size.x, (int) size.y)); }
PlatformStringPtr WebFactory::createString (UTF8StringPtr text) const noexcept { return makeOwned<Text> (text); }
PlatformTimerPtr WebFactory::createTimer (IPlatformTimerCallback* callback) const noexcept { return makeOwned<PlatformTimer> (callback); }
PlatformGradientPtr WebFactory::createGradient() const noexcept { return std::make_unique<Gradient>(); }
PlatformFileSelectorPtr WebFactory::createFileSelector (PlatformFileSelectorStyle, IPlatformFrame*) const noexcept { return nullptr; }
const IPlatformGraphicsDeviceFactory& WebFactory::getGraphicsDeviceFactory() const noexcept { return deviceFactory(); }
const IPlatformTaskExecutor& WebFactory::getTaskExecutor() const noexcept { return executor(); }

bool WebFactory::getAllFontFamilies (const FontFamilyCallback& callback) const noexcept
{
    for (int i = 0; i < web_num_fonts(); ++i)
    {
        auto* name = web_font_name (i);
        const auto more = callback (name);
        std::free (name);
        if (! more)
            break;
    }
    return true;
}

PlatformBitmapPtr WebFactory::createBitmap (const CResourceDescription& desc) const noexcept
{
    char number[24];
    std::snprintf (number, sizeof (number), "bmp%05d.png", (int) desc.u.id);
    const char* name = desc.type == CResourceDescription::kIntegerType ? number : desc.u.name;
    return name == nullptr ? nullptr : bitmapOrNothing (web_bitmap_named (name));
}

PlatformBitmapPtr WebFactory::createBitmapFromMemory (const void* data, uint32_t size) const noexcept { return bitmapOrNothing (web_bitmap_decode (static_cast<const uint8_t*> (data), (int) size)); }

PlatformBitmapPtr WebFactory::createBitmapFromPath (UTF8StringPtr path) const noexcept
{
    auto* file = std::fopen (path, "rb");
    if (file == nullptr)
        return nullptr;
    std::vector<uint8_t> bytes, block (65536);
    for (size_t size; (size = std::fread (block.data(), 1, block.size(), file)) > 0;)
        bytes.insert (bytes.end(), block.begin(), block.begin() + (std::ptrdiff_t) size);
    std::fclose (file);
    return createBitmapFromMemory (bytes.data(), (uint32_t) bytes.size());
}

PNGBitmapBuffer WebFactory::createBitmapMemoryPNGRepresentation (const PlatformBitmapPtr& platformBitmap) const noexcept
{
    const auto bitmap = platformBitmap.cast<Bitmap>();
    if (bitmap == nullptr)
        return {};
    PNGBitmapBuffer result ((size_t) web_bitmap_png (bitmap->id, nullptr, 0));
    web_bitmap_png (bitmap->id, result.data(), (int) result.size());
    return result;
}

PlatformResourceInputStreamPtr WebFactory::createResourceInputStream (const CResourceDescription& desc) const noexcept
{
    return desc.type != CResourceDescription::kStringType ? nullptr : FileResourceInputStream::create (std::string ("/resources/") + desc.u.name);
}

bool WebFactory::setClipboard (const DataPackagePtr& data) const noexcept
{
    for (uint32_t i = 0; data != nullptr && i < data->getCount(); ++i)
        if (data->getDataType (i) == IDataPackage::kText)
        {
            const void* text = nullptr;
            IDataPackage::Type type {};
            const auto size = data->getData (i, text, type);
            clipboard.assign (static_cast<const char*> (text), size);
            clipboard = clipboard.c_str(); // some count the final 0
            web_copy (clipboard.c_str());
            return true;
        }
    return false;
}

WebFactory::DataPackagePtr WebFactory::getClipboard() const noexcept
{
    return clipboard.empty() ? nullptr : CDropSource::create (clipboard.data(), (uint32_t) clipboard.size(), IDataPackage::kText);
}

/** Before the plugin's static objects make fonts and pictures: called by the first of the module's initialisers. */
static const auto setup = [] { web_setup(); return true; }();
} // namespace VSTGUI

extern "C" EMSCRIPTEN_KEEPALIVE void web_redraw()
{
    if (auto* f = VSTGUI::Frame::current)
        f->redraw();
}
