// VSTGUI's platform for WebAssembly: on a canvas in the page (vstgui_web.cpp), nothing at all in the module (vstgui_none.cpp).
// The kit's patch lets VSTGUI's platformfactory.cpp include this file.
#pragma once

#include "vstgui/lib/cresourcedescription.h"
#include "vstgui/lib/platform/platformfactory.h"

namespace VSTGUI
{
class WebFactory final : public IPlatformFactory
{
public:
    explicit WebFactory (PlatformInstanceHandle) {}

    void finalize() noexcept override {}
    uint64_t getTicks() const noexcept override;
    PlatformFramePtr createFrame (IPlatformFrameCallback* frame, const CRect& size, void* parent, PlatformType parentType, IPlatformFrameConfig* config) const noexcept override;
    PlatformFontPtr createFont (const UTF8String& name, const CCoord& size, const int32_t& style) const noexcept override;
    bool getAllFontFamilies (const FontFamilyCallback& callback) const noexcept override;
    PlatformBitmapPtr createBitmap (const CPoint& size) const noexcept override;
    PlatformBitmapPtr createBitmap (const CResourceDescription& desc) const noexcept override;
    PlatformBitmapPtr createBitmapFromPath (UTF8StringPtr absolutePath) const noexcept override;
    PlatformBitmapPtr createBitmapFromMemory (const void* ptr, uint32_t memSize) const noexcept override;
    PNGBitmapBuffer createBitmapMemoryPNGRepresentation (const PlatformBitmapPtr& bitmap) const noexcept override;
    PlatformResourceInputStreamPtr createResourceInputStream (const CResourceDescription& desc) const noexcept override;
    PlatformStringPtr createString (UTF8StringPtr utf8String) const noexcept override;
    PlatformTimerPtr createTimer (IPlatformTimerCallback* callback) const noexcept override;
    bool setClipboard (const DataPackagePtr& data) const noexcept override;
    DataPackagePtr getClipboard() const noexcept override;
    PlatformGradientPtr createGradient() const noexcept override;
    PlatformFileSelectorPtr createFileSelector (PlatformFileSelectorStyle style, IPlatformFrame* frame) const noexcept override;
    const IPlatformGraphicsDeviceFactory& getGraphicsDeviceFactory() const noexcept override;
    const IPlatformTaskExecutor& getTaskExecutor() const noexcept override;
    bool replaceTaskExecutor (const ReplaceTaskExecFunc&) const noexcept override { return false; }
    const LinuxFactory* asLinuxFactory() const noexcept override { return nullptr; }
    const MacFactory* asMacFactory() const noexcept override { return nullptr; }
    const Win32Factory* asWin32Factory() const noexcept override { return nullptr; }
};

/** What editor.cpp needs beside VSTGUI's own interface. */
namespace Web
{
    /** Timers and tasks, and if draw is set what has changed in the picture. */
    void tick (bool draw);
    /** From the view's own size to pixels of the canvas. Everything gets drawn again. */
    void setScale (double pixelsPerUnit);
    void setPasted (const char* text);

    enum class Pointer { down, up, move, leave, cancel };
    /** modifiers: 1 shift, 2 alt, 4 control (command on a Mac), 8 super (control on a Mac). Returns whether the plugin has used it. */
    bool pointer (Pointer type, double x, double y, uint32_t buttons, uint32_t modifiers, uint32_t clicks);
    bool wheel (double x, double y, double deltaX, double deltaY, uint32_t modifiers);
    bool key (bool isDown, const char* text, uint32_t virtualKey, uint32_t modifiers, bool isRepeat);
    void focus (bool hasFocus);
}
} // namespace VSTGUI
