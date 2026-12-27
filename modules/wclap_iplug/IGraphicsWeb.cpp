#include "IGraphicsWeb.h"

#include "ITextEntryControl.h"
#include "IPopupMenuControl.h"
#include "IPlugPaths.h"
#include "config.h"

#include <emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sys/stat.h>

using namespace iplug;
using namespace igraphics;

IGraphicsWeb* IGraphicsWeb::current = nullptr;

//==============================================================================
// Instead of IPlugPaths.cpp: the editor's files are in /resources (circuit_forge_iplug_editor)

BEGIN_IPLUG_NAMESPACE
void AppSupportPath (WDL_String& path, bool) { path.Set ("/tmp"); }
void DesktopPath (WDL_String& path) { path.Set (""); }
void UserHomePath (WDL_String& path) { path.Set (""); }
void VST3PresetsPath (WDL_String& path, const char*, const char*, bool) { path.Set (""); }

EResourceLocation LocateResource (const char* name, const char*, WDL_String& result, const char*, void*, const char*)
{
    if (! CStringHasContents (name))
        return EResourceLocation::kNotFound;
    WDL_String path (name);
    result.SetFormatted (1024, "/resources/%s", path.get_filepart());
    struct stat info;
    return stat (result.Get(), &info) == 0 ? EResourceLocation::kAbsolutePath : EResourceLocation::kNotFound;
}
END_IPLUG_NAMESPACE

//==============================================================================
static bool readFile (const char* path, std::vector<uint8_t>& bytes)
{
    auto* f = std::fopen (path, "rb");
    if (f == nullptr)
        return false;
    std::fseek (f, 0, SEEK_END);
    bytes.resize ((size_t) std::ftell (f));
    std::fseek (f, 0, SEEK_SET);
    bytes.resize (std::fread (bytes.data(), 1, bytes.size(), f));
    std::fclose (f);
    return true;
}

class IGraphicsWeb::Font : public PlatformFont
{
public:
    Font (const char* name, const void* data, int size) : PlatformFont (false), descriptor { name, "" }
    {
        contents.Set (static_cast<const uint8_t*> (data), size);
    }

    FontDescriptor GetDescriptor() override { return &descriptor; }
    IFontDataPtr GetFontData() override { return IFontDataPtr (new IFontData (contents.Get(), contents.GetSize(), 0)); }

private:
    std::pair<WDL_String, WDL_String> descriptor;
    WDL_TypedBuf<uint8_t> contents;
};

PlatformFontPtr IGraphicsWeb::LoadPlatformFont (const char* fontID, const char* fileNameOrResID)
{
    WDL_String path;
    if (LocateResource (fileNameOrResID, "ttf", path, nullptr, nullptr, nullptr) == EResourceLocation::kNotFound)
        return nullptr;
    std::vector<uint8_t> bytes;
    readFile (path.Get(), bytes);
    return PlatformFontPtr (new Font (fontID, bytes.data(), (int) bytes.size()));
}

PlatformFontPtr IGraphicsWeb::LoadPlatformFont (const char* fontID, void* pData, int dataSize)
{
    return PlatformFontPtr (new Font (fontID, pData, dataSize));
}

//==============================================================================
IGraphicsWeb::IGraphicsWeb (IGEditorDelegate& dlg, int w, int h, int fps, float scale) : IGRAPHICS_DRAW_CLASS (dlg, w, h, fps, scale) { current = this; }

IGraphicsWeb::~IGraphicsWeb()
{
    if (current == this)
        current = nullptr;
}

static int screenScale() { return (int) std::ceil (std::max (emscripten_get_device_pixel_ratio(), 1.0)); }

void* IGraphicsWeb::OpenWindow (void*)
{
    EmscriptenWebGLContextAttributes attributes;
    emscripten_webgl_init_context_attributes (&attributes);
    attributes.stencil = attributes.depth = true;
    attributes.alpha = false; // an editor is opaque
#ifdef IGRAPHICS_GLES3
    attributes.majorVersion = 2;
#endif
    emscripten_webgl_make_context_current (emscripten_webgl_create_context ("#canvas", &attributes));

    OnViewInitialized (nullptr);
    isOpen = true;
    SetScreenScale ((float) screenScale());
    GetDelegate()->LayoutUI (this);
    AttachTextEntryControl();   // both do nothing if the plugin has attached its own
    AttachPopupMenuControl();
    GetDelegate()->OnUIOpen();
    return this;
}

void IGraphicsWeb::CloseWindow()
{
    isOpen = false;
    OnViewDestroyed();
}

void IGraphicsWeb::DrawResize()
{
    EM_ASM ({
        const canvas = Module["canvas"];
        canvas.style.width = $0 + "px";
        canvas.style.height = $1 + "px";
        canvas.width = $0 * $2;
        canvas.height = $1 * $2;
    }, WindowWidth(), WindowHeight(), (int) GetScreenScale());
    IGRAPHICS_DRAW_CLASS::DrawResize();
}

void IGraphicsWeb::pageResized (int width, int height)
{
    pageWidth = width;
    pageHeight = height;
    if (! pressed.empty()) // the corner is being dragged: the host's answers come late
        return;
#if PLUG_HOST_RESIZE
    GetDelegate()->OnParentWindowResize (width, height);
#else
    // As it is, if it fits to the pixel
    if (WindowWidth() == width && WindowHeight() == height)
        return;
    Resize (Width(), Height(), (float) std::min ((double) (width + 0.5) / Width(), (double) (height + 0.5) / Height()), false);
#endif
}

void IGraphicsWeb::frame()
{
    if (const auto scale = screenScale(); scale != (int) GetScreenScale())
        SetScreenScale ((float) scale);
    IRECTList rects;
    if (IsDirty (rects))
    {
        SetAllControlsClean();
        Draw (rects);
    }
}

//==============================================================================
void IGraphicsWeb::pointer (Pointer type, float x, float y, bool left, bool right, bool shift, bool command, bool alt, ITouchID touch)
{
    x /= GetDrawScale();
    y /= GetDrawScale();
    IMouseInfo info;
    info.x = x;
    info.y = y;
    info.ms = IMouseMod (left, right, shift, command, alt, touch);

    const auto held = std::find_if (pressed.begin(), pressed.end(), [touch] (const Touch& t) { return t.id == touch; });
    if (held != pressed.end())
    {
        info.dX = x - held->x;
        info.dY = y - held->y;
        held->x = x;
        held->y = y;
    }
    mouseX = x;
    mouseY = y;
    const std::vector<IMouseInfo> list { info };

    switch (type)
    {
        case down:
            if (held == pressed.end())
                pressed.push_back ({ touch, x, y });
            OnMouseDown (list);
            break;
        case doubleClick:
            if (held == pressed.end())
                pressed.push_back ({ touch, x, y });
            OnMouseDblClick (x, y, info.ms);
            break;
        case up:
        case cancel:
            if (held == pressed.end())
                break;
            pressed.erase (held);
            type == up ? OnMouseUp (list) : OnTouchCancelled (list);
            if (pressed.empty() && pageWidth > 0)
                pageResized (pageWidth, pageHeight);
            break;
        case move:
            held != pressed.end() ? OnMouseDrag (list) : (void) OnMouseOver (x, y, info.ms);
            break;
        case enter:
            OnSetCursor();
            break;
        case leave:
            if (pressed.empty())
                OnMouseOut();
            break;
    }
    if (type != down && type != doubleClick)
        updateTooltip();
}

void IGraphicsWeb::updateTooltip()
{
    // The browser shows the canvas's title after a moment, like a system's tooltip
    auto* control = TooltipsEnabled() && pressed.empty() && GetMouseOver() >= 0 ? GetControl (GetMouseOver()) : nullptr;
    const std::string text = control != nullptr && control->GetTooltip() != nullptr ? control->GetTooltip() : "";
    if (text == tooltip)
        return;
    tooltip = text;
    EM_ASM ({ Module["canvas"].title = UTF8ToString ($0) }, tooltip.c_str());
}

void IGraphicsWeb::wheel (float x, float y, bool shift, bool command, bool alt, float notches)
{
    OnMouseWheel (x / GetDrawScale(), y / GetDrawScale(), IMouseMod (false, false, shift, command, alt), notches);
}

bool IGraphicsWeb::key (bool isDown, const char* text, int code, bool shift, bool command, bool alt)
{
    const IKeyPress press { text, code, shift, command, alt }; // the browsers' codes are Windows', like iPlug2's
    return isDown ? GetDelegate()->OnKeyDown (press) : GetDelegate()->OnKeyUp (press);
}

void IGraphicsWeb::paste (const char* text)
{
    clipboard.Set (text);
    key (true, "v", 'V', false, true, false);
    key (false, "v", 'V', false, true, false);
}

bool IGraphicsWeb::GetTextFromClipboard (WDL_String& str)
{
    str.Set (clipboard.Get());
    return str.GetLength() > 0;
}

bool IGraphicsWeb::SetTextInClipboard (const char* str)
{
    clipboard.Set (str);
    EM_ASM ({ if (navigator.clipboard) navigator.clipboard.writeText (UTF8ToString ($0)).catch (() => {}) }, str);
    return true;
}

void IGraphicsWeb::HideMouseCursor (bool hide, bool)
{
    if (hide == cursorHidden)
        return;
    cursorHidden = hide;
    if (hide)
        EM_ASM ({ Module["canvas"].style.cursor = "none" });
    else
        OnSetCursor();
}

ECursor IGraphicsWeb::SetMouseCursor (ECursor cursorType)
{
    static constexpr const char* names[] = { "default", "text", "wait", "crosshair", "n-resize", "nwse-resize", "nesw-resize",
                                             "ew-resize", "ns-resize", "move", "not-allowed", "pointer", "progress", "help" };
    const auto index = (size_t) cursorType;
    if (! cursorHidden)
        EM_ASM ({ Module["canvas"].style.cursor = UTF8ToString ($0) }, index < std::size (names) ? names[index] : "default");
    return IGraphics::SetMouseCursor (cursorType);
}

//==============================================================================
EMsgBoxResult IGraphicsWeb::ShowMessageBox (const char* str, const char* caption, EMsgBoxType type, IMsgBoxCompletionHandlerFunc completionHandler)
{
    ReleaseMouseCapture();
    pressed.clear();
    messageHandler = std::move (completionHandler);
    EM_ASM ({ Module["showMessage"] (UTF8ToString ($0), UTF8ToString ($1), $2) }, str, caption, (int) type);
    return kNoResult;
}

void IGraphicsWeb::messageBoxClosed (int result)
{
    if (auto handler = std::move (messageHandler))
        handler ((EMsgBoxResult) result);
}

void IGraphicsWeb::PromptForFile (WDL_String& filename, WDL_String&, EFileAction action, const char* ext, IFileDialogCompletionHandlerFunc completionHandler)
{
    filename.Set ("");
    if (action != EFileAction::Open)
    {
        EM_ASM ({ console.warn ("[webclap-iplug] saving files isn't supported") });
        return;
    }
    ReleaseMouseCapture();
    pressed.clear();
    fileHandler = std::move (completionHandler);
    wantsFolder = false;
    EM_ASM ({ Module["chooseFiles"] (UTF8ToString ($0), false) }, ext);
}

void IGraphicsWeb::PromptForDirectory (WDL_String& path, IFileDialogCompletionHandlerFunc completionHandler)
{
    path.Set ("");
    ReleaseMouseCapture();
    pressed.clear();
    fileHandler = std::move (completionHandler);
    wantsFolder = true;
    EM_ASM ({ Module["chooseFiles"] ("", true) });
}

void IGraphicsWeb::filesChosen (const std::vector<std::string>& paths, const std::string& folder)
{
    const auto handler = std::move (fileHandler);
    fileHandler = nullptr;
    if (handler && ! paths.empty())
        handler (wantsFolder ? WDL_String() : WDL_String (paths.front().c_str()), WDL_String (folder.c_str()));
}

void IGraphicsWeb::dropped (const std::vector<std::string>& paths, float x, float y)
{
    std::vector<const char*> list;
    for (const auto& path : paths)
        list.push_back (path.c_str());
    if (list.size() == 1)
        OnDrop (list.front(), x / GetDrawScale(), y / GetDrawScale());
    else if (! list.empty())
        OnDropMultiple (list, x / GetDrawScale(), y / GetDrawScale());
}

bool IGraphicsWeb::OpenURL (const char* url, const char*, const char*, const char*)
{
    if (std::vector<uint8_t> text; url[0] == '/' && readFile (url, text)) // one of the resources
    {
        text.push_back (0);
        EM_ASM ({ Module["showMessage"] (UTF8ToString ($0), UTF8ToString ($1), 0) }, text.data(), WDL_String (url).get_filepart());
        return true;
    }
    EM_ASM ({ window.open (UTF8ToString ($0), "_blank", "noopener") }, url); // a host's webview may ignore it
    return true;
}

//==============================================================================
#if defined IGRAPHICS_NANOVG
 #include "IGraphicsNanoVG.cpp"
 #include "nanovg.c"
#else
 #error "Only IGRAPHICS_NANOVG has been tried"
#endif
