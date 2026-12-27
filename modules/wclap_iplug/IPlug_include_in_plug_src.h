// Found before iPlug2's file of this name, see IPlug_include_in_plug_hdr.h. The entry points are in plugin.cpp and editor.cpp.
#pragma once

BEGIN_IPLUG_NAMESPACE

Plugin* MakePlug (const InstanceInfo& info) { return new PLUG_CLASS_NAME (info); }

static Config MakeConfig (int nParams, int nPresets)
{
    return Config (nParams, nPresets, PLUG_CHANNEL_IO, PLUG_NAME, PLUG_NAME, PLUG_MFR, PLUG_VERSION_HEX, PLUG_UNIQUE_ID, PLUG_MFR_ID, PLUG_LATENCY,
                   PLUG_DOES_MIDI_IN, PLUG_DOES_MIDI_OUT, PLUG_DOES_MPE, PLUG_DOES_STATE_CHUNKS, PLUG_TYPE, PLUG_HAS_UI, PLUG_WIDTH, PLUG_HEIGHT,
                   PLUG_HOST_RESIZE, PLUG_MIN_WIDTH, PLUG_MAX_WIDTH, PLUG_MIN_HEIGHT, PLUG_MAX_HEIGHT, BUNDLE_ID);
}

END_IPLUG_NAMESPACE

#ifndef NO_IGRAPHICS
BEGIN_IPLUG_NAMESPACE
BEGIN_IGRAPHICS_NAMESPACE
IGraphics* MakeGraphics (IGEditorDelegate& dlg, int w, int h, int fps = 0, float scale = 1.) { return new IGraphicsWeb (dlg, w, h, fps, scale); }
END_IGRAPHICS_NAMESPACE
END_IPLUG_NAMESPACE
#endif
