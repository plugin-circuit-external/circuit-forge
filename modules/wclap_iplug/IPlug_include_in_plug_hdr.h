// Found before iPlug2's file of this name, which knows no CLAP and no module without a system. The plugin includes it as always.
// The defaults are iPlug2's.
#pragma once

#include <cstdio>
#include "IPlugPlatform.h"
#include "config.h"
#include "IPlugWebClap.h"

#define PLUGIN_API_BASE IPlugWebClap
#define API_EXT "clap"
#define API_EXT2
#define BUNDLE_ID ""
#define EXPORT __attribute__ ((visibility ("default")))

BEGIN_IPLUG_NAMESPACE
using Plugin = PLUGIN_API_BASE;
END_IPLUG_NAMESPACE

#ifndef NO_IGRAPHICS
 #include "IGraphics_include_in_plug_hdr.h"
#endif

#ifndef PLUG_LATENCY
 #define PLUG_LATENCY 0
#endif
#ifndef PLUG_DOES_MIDI_IN
 #define PLUG_DOES_MIDI_IN 0
#endif
#ifndef PLUG_DOES_MIDI_OUT
 #define PLUG_DOES_MIDI_OUT 0
#endif
#ifndef PLUG_DOES_MPE
 #define PLUG_DOES_MPE 0
#endif
#ifndef PLUG_DOES_STATE_CHUNKS
 #define PLUG_DOES_STATE_CHUNKS 0
#endif
#ifndef PLUG_HAS_UI
 #define PLUG_HAS_UI 0
#endif
#ifndef PLUG_WIDTH
 #define PLUG_WIDTH 500
#endif
#ifndef PLUG_HEIGHT
 #define PLUG_HEIGHT 500
#endif
#ifndef PLUG_MIN_WIDTH
 #define PLUG_MIN_WIDTH (PLUG_WIDTH / 2)
#endif
#ifndef PLUG_MIN_HEIGHT
 #define PLUG_MIN_HEIGHT (PLUG_HEIGHT / 2)
#endif
#ifndef PLUG_MAX_WIDTH
 #define PLUG_MAX_WIDTH (PLUG_WIDTH * 2)
#endif
#ifndef PLUG_MAX_HEIGHT
 #define PLUG_MAX_HEIGHT (PLUG_HEIGHT * 2)
#endif
#ifndef PLUG_FPS
 #define PLUG_FPS 60
#endif
#ifndef PLUG_HOST_RESIZE
 #define PLUG_HOST_RESIZE 0
#endif
#ifndef PLUG_URL_STR
 #define PLUG_URL_STR ""
#endif
#ifndef SHARED_RESOURCES_SUBPATH
 #define SHARED_RESOURCES_SUBPATH PLUG_NAME
#endif
