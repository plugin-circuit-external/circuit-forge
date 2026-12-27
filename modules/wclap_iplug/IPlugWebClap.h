/*
    iPlug2's API class for the kit, used by both programs of a port: the module (plugin.cpp) and the editor (editor.cpp) each
    have a whole plugin. The editor's one makes no sound, it has the plugin's values, files and drawing code. What crosses
    between the two goes through Link.

    Files: a WCLAP can't open what is on the user's disk. The editor reads a chosen file into its folder kFileFolder and sends
    it to the module, which has it under the same path. ListSessionFiles() names those that a session has to carry.
*/
#pragma once

#include "IPlugAPIBase.h"
#include "IPlugProcessor.h"

#include <string>
#include <vector>

BEGIN_IPLUG_NAMESPACE

/** Implemented by plugin.cpp and editor.cpp. Main thread, except setTail(). */
struct WebClapLink
{
    virtual ~WebClapLink() = default;

    // editor: to the module
    virtual void beginGesture (int) {}
    virtual void valueFromEditor (int, double) {}
    virtual void endGesture (int) {}
    virtual void messageFromEditor (int, int, int, const void*) {}
    virtual void midiFromEditor (const IMidiMsg&) {}
    virtual void fileFromEditor (const char*) {}
    virtual bool resize (int, int) { return false; }

    // module: to the page
    virtual void controlValue (int, double) {}
    virtual void controlMessage (int, int, int, const void*) {}
    virtual void message (int, int, const void*) {}

    // module: from the audio thread to the host
    virtual bool midiToHost (const IMidiMsg&) { return false; }
};

struct InstanceInfo
{
    WebClapLink* link = nullptr;
};

class IPlugWebClap : public IPlugAPIBase, public IPlugProcessor
{
public:
    static constexpr const char* kFileFolder = "/files/";

    IPlugWebClap (const InstanceInfo& info, const Config& config)
        : IPlugAPIBase (config, kAPIWEB), IPlugProcessor (config, kAPIWEB), link (*info.link) {}

    /** Files below kFileFolder that the state refers to: they are saved with it. */
    virtual void ListSessionFiles (std::vector<std::string>&) const {}

    /** The host wants silence, on the audio thread. Many plugins allocate or lock in OnReset(): then only clear the sound here. */
    virtual void OnHostReset() { OnReset(); }

    /** For the editor: the module gets this message, the editor's own plugin doesn't. */
    void SendMessageToModule (int msgTag, int ctrlTag = kNoTag, int dataSize = 0, const void* pData = nullptr) { link.messageFromEditor (msgTag, ctrlTag, dataSize, pData); }

    // IPlugProcessor
    bool SendMidiMsg (const IMidiMsg& msg) override { return link.midiToHost (msg); }
    bool SendSysEx (const ISysEx&) override { return false; }

    // IPlugAPIBase, from the editor's controls
    void BeginInformHostOfParamChange (int idx) override { link.beginGesture (idx); }
    void InformHostOfParamChange (int idx, double normalizedValue) override { link.valueFromEditor (idx, normalizedValue); }
    void EndInformHostOfParamChange (int idx) override { link.endGesture (idx); }
    void SendMidiMsgFromUI (const IMidiMsg& msg) override { link.midiFromEditor (msg); }
    void SendArbitraryMsgFromUI (int msgTag, int ctrlTag = kNoTag, int dataSize = 0, const void* pData = nullptr) override
    {
        IPlugAPIBase::SendArbitraryMsgFromUI (msgTag, ctrlTag, dataSize, pData);
        link.messageFromEditor (msgTag, ctrlTag, dataSize, pData);
    }
    bool EditorResize (int width, int height) override
    {
        SetEditorSize (width, height);
        return link.resize (width, height);
    }

#ifdef NO_IGRAPHICS // the module has no controls: they are in the page
    void SendControlValueFromDelegate (int ctrlTag, double normalizedValue) override { link.controlValue (ctrlTag, normalizedValue); }
    void SendControlMsgFromDelegate (int ctrlTag, int msgTag, int dataSize = 0, const void* pData = nullptr) override { link.controlMessage (ctrlTag, msgTag, dataSize, pData); }
    void SendArbitraryMsgFromDelegate (int msgTag, int dataSize = 0, const void* pData = nullptr) override { link.message (msgTag, dataSize, pData); }
#endif

private:
    friend struct WebClapAccess;
    WebClapLink& link;
};

/** What the wrappers need of iPlug2's protected members. */
struct WebClapAccess
{
    IPlugWebClap& p;

    void prepare (double rate, int maxFrames) { p.SetSampleRate (rate); p.SetBlockSize (maxFrames); }
    void setTime (const ITimeInfo& info) { p.SetTimeInfo (info); }
    void process (float** inputs, int numIn, float** outputs, int numOut, int frames)
    {
        const auto attach = [&] (ERoute direction, float** data, int num)
        {
            p.SetChannelConnections (direction, 0, p.MaxNChannels (direction), false);
            p.SetChannelConnections (direction, 0, num, true);
            p.AttachBuffers (direction, 0, num, data, frames);
        };
        attach (ERoute::kInput, inputs, numIn);
        attach (ERoute::kOutput, outputs, numOut);
        p.ProcessBuffers (0.0f, frames);
    }
    void idle() { p.OnIdle(); }
};

IPlugWebClap* MakePlug (const InstanceInfo& info);

END_IPLUG_NAMESPACE
