// VSTGUI in module.wasm: a plugin's controller refers to its editor, but nothing opens one there.

#include "vstgui_web.h"
#include "vstgui/lib/idatapackage.h"
#include "vstgui/lib/platform/iplatformbitmap.h"
#include "vstgui/lib/platform/iplatformfileselector.h"
#include "vstgui/lib/platform/iplatformfont.h"
#include "vstgui/lib/platform/iplatformframe.h"
#include "vstgui/lib/platform/iplatformgradient.h"
#include "vstgui/lib/platform/iplatformgraphicsdevice.h"
#include "vstgui/lib/platform/iplatformresourceinputstream.h"
#include "vstgui/lib/platform/iplatformstring.h"
#include "vstgui/lib/platform/iplatformtaskexecutor.h"
#include "vstgui/lib/platform/iplatformtextedit.h"
#include "vstgui/lib/platform/iplatformtimer.h"

namespace VSTGUI
{
uint64_t WebFactory::getTicks() const noexcept { return 0; }
PlatformFramePtr WebFactory::createFrame (IPlatformFrameCallback*, const CRect&, void*, PlatformType, IPlatformFrameConfig*) const noexcept { return {}; }
PlatformFontPtr WebFactory::createFont (const UTF8String&, const CCoord&, const int32_t&) const noexcept { return {}; }
bool WebFactory::getAllFontFamilies (const FontFamilyCallback&) const noexcept { return false; }
PlatformBitmapPtr WebFactory::createBitmap (const CPoint&) const noexcept { return {}; }
PlatformBitmapPtr WebFactory::createBitmap (const CResourceDescription&) const noexcept { return {}; }
PlatformBitmapPtr WebFactory::createBitmapFromPath (UTF8StringPtr) const noexcept { return {}; }
PlatformBitmapPtr WebFactory::createBitmapFromMemory (const void*, uint32_t) const noexcept { return {}; }
PNGBitmapBuffer WebFactory::createBitmapMemoryPNGRepresentation (const PlatformBitmapPtr&) const noexcept { return {}; }
PlatformResourceInputStreamPtr WebFactory::createResourceInputStream (const CResourceDescription&) const noexcept { return {}; }
PlatformStringPtr WebFactory::createString (UTF8StringPtr) const noexcept { return {}; }
PlatformTimerPtr WebFactory::createTimer (IPlatformTimerCallback*) const noexcept { return {}; }
bool WebFactory::setClipboard (const DataPackagePtr&) const noexcept { return false; }
WebFactory::DataPackagePtr WebFactory::getClipboard() const noexcept { return {}; }
PlatformGradientPtr WebFactory::createGradient() const noexcept { return {}; }
PlatformFileSelectorPtr WebFactory::createFileSelector (PlatformFileSelectorStyle, IPlatformFrame*) const noexcept { return {}; }

const IPlatformGraphicsDeviceFactory& WebFactory::getGraphicsDeviceFactory() const noexcept
{
    struct None final : IPlatformGraphicsDeviceFactory
    {
        PlatformGraphicsDevicePtr getDeviceForScreen (ScreenInfo::Identifier) const override { return {}; }
    };
    static None none;
    return none;
}

const IPlatformTaskExecutor& WebFactory::getTaskExecutor() const noexcept
{
    struct AtOnce final : IPlatformTaskExecutor
    {
        const Tasks::Queue& getMainQueue() const override { return queue; }
        const Tasks::Queue& getBackgroundQueue() const override { return queue; }
        Tasks::Queue makeSerialQueue (const char*) const override { return queue; }
        void releaseSerialQueue (const Tasks::Queue&) const override {}
        void schedule (const Tasks::Queue&, Tasks::Task&& task) const override { task(); }
        void waitAllTasksExecuted (const Tasks::Queue&) const override {}
        void waitAllTasksExecuted() const override {}
        Tasks::Queue queue { 0 };
    };
    static AtOnce executor;
    return executor;
}
} // namespace VSTGUI
