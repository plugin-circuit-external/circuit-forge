// A small DPF plugin with parameters, a state and an editor: shows and tests modules/wclap_dpf, see docs/dpf.md
#pragma once

#define DISTRHO_PLUGIN_BRAND "circuit-forge"
#define DISTRHO_PLUGIN_NAME "DPF Example"
#define DISTRHO_PLUGIN_URI "urn:circuit-forge:dpf-example"
#define DISTRHO_PLUGIN_CLAP_ID "circuit-forge.dpf-example"
#define DISTRHO_PLUGIN_BRAND_ID CirF
#define DISTRHO_PLUGIN_UNIQUE_ID DpfE

#define DISTRHO_PLUGIN_HAS_UI 1
#define DISTRHO_PLUGIN_WANT_DIRECT_ACCESS 0
#define DISTRHO_PLUGIN_IS_RT_SAFE 1
#define DISTRHO_PLUGIN_NUM_INPUTS 2
#define DISTRHO_PLUGIN_NUM_OUTPUTS 2
#define DISTRHO_PLUGIN_WANT_STATE 1
#define DISTRHO_PLUGIN_WANT_FULL_STATE 1
#define DISTRHO_UI_USE_NANOVG 1
#define DISTRHO_UI_USER_RESIZABLE 0
#define DISTRHO_UI_DEFAULT_WIDTH 360
#define DISTRHO_UI_DEFAULT_HEIGHT 220

enum Parameters { kGain, kDrive, kPeak, kParameterCount };
