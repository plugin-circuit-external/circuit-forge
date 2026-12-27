// Found before iPlug2's file of this name: IGraphics in the kit's page. iPlug2's own class has no file dialog, no menus and no
// tooltips, and takes its events through embind. Here the page's script (page/webclap-iplug.js) calls the functions exported by
// editor.cpp. Drawing is iPlug2's: NanoVG on WebGL.
#pragma once

#include "IPlugPlatform.h"
#include "IGraphics_select.h"

#include <string>
#include <vector>

BEGIN_IPLUG_NAMESPACE
BEGIN_IGRAPHICS_NAMESPACE

class IGraphicsWeb final : public IGRAPHICS_DRAW_CLASS
{
    class Font;

public:
    IGraphicsWeb (IGEditorDelegate& dlg, int w, int h, int fps, float scale);
    ~IGraphicsWeb() override;

    static IGraphicsWeb* current;

    // from the page
    enum Pointer { down, up, move, doubleClick, enter, leave, cancel };
    void pointer (Pointer type, float x, float y, bool left, bool right, bool shift, bool command, bool alt, ITouchID touch);
    void wheel (float x, float y, bool shift, bool command, bool alt, float notches);
    bool key (bool isDown, const char* text, int code, bool shift, bool command, bool alt);
    void paste (const char* text);
    void filesChosen (const std::vector<std::string>& paths, const std::string& folder);
    void dropped (const std::vector<std::string>& paths, float x, float y);
    void messageBoxClosed (int result);
    /** The page has this size now: the plugin adopts it, or is scaled to fit. */
    void pageResized (int width, int height);
    void frame();

    // IGraphics
    void DrawResize() override;
    const char* GetPlatformAPIStr() override { return "WEB"; }
    void HideMouseCursor (bool hide, bool lock) override;
    void MoveMouseCursor (float, float) override {}
    ECursor SetMouseCursor (ECursor cursorType) override;
    void GetMouseLocation (float& x, float& y) const override { x = mouseX; y = mouseY; }
    void ForceEndUserEdit() override {}
    void* OpenWindow (void*) override;
    void CloseWindow() override;
    void* GetWindow() override { return isOpen ? this : nullptr; }
    bool WindowIsOpen() override { return isOpen; }
    bool GetTextFromClipboard (WDL_String& str) override;
    bool SetTextInClipboard (const char* str) override;
    void UpdateTooltips() override {}
    /** Never waits: returns kNoResult, the answer goes to the completion handler. */
    EMsgBoxResult ShowMessageBox (const char* str, const char* caption, EMsgBoxType type, IMsgBoxCompletionHandlerFunc completionHandler) override;
    /** Opening only. All chosen files come into one folder, the handler gets the first. */
    void PromptForFile (WDL_String& filename, WDL_String& path, EFileAction action, const char* ext, IFileDialogCompletionHandlerFunc completionHandler) override;
    void PromptForDirectory (WDL_String& path, IFileDialogCompletionHandlerFunc completionHandler) override;
    bool PromptForColor (IColor&, const char*, IColorPickerHandlerFunc) override { return false; }
    bool OpenURL (const char* url, const char* msgWindowTitle, const char* confirmMsg, const char* errMsgOnFailure) override;
    bool PlatformSupportsMultiTouch() const override { return true; }

protected:
    IPopupMenu* CreatePlatformPopupMenu (IPopupMenu&, const IRECT, bool&) override { return nullptr; }
    void CreatePlatformTextEntry (int, const IText&, const IRECT&, int, const char*) override {} // OpenWindow attaches iPlug2's own

private:
    PlatformFontPtr LoadPlatformFont (const char* fontID, const char* fileNameOrResID) override;
    PlatformFontPtr LoadPlatformFont (const char*, const char*, ETextStyle) override { return nullptr; } // the module can't see the system's fonts
    PlatformFontPtr LoadPlatformFont (const char* fontID, void* pData, int dataSize) override;
    void CachePlatformFont (const char*, const PlatformFontPtr&) override {}

    void updateTooltip();

    struct Touch
    {
        ITouchID id;
        float x, y;
    };
    std::vector<Touch> pressed;
    float mouseX = -1.0f, mouseY = -1.0f;
    int tooltipFor = -2;
    std::string tooltip;
    bool isOpen = false, cursorHidden = false;
    int pageWidth = 0, pageHeight = 0;
    WDL_String clipboard;
    IFileDialogCompletionHandlerFunc fileHandler;
    bool wantsFolder = false;
    IMsgBoxCompletionHandlerFunc messageHandler;
};

END_IGRAPHICS_NAMESPACE
END_IPLUG_NAMESPACE
