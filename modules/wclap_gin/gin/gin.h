/*
    What ports of plugins made with Gin use of it (https://github.com/FigBug/Gin, the plugin's own checkout), in place of the headers of its modules gin, gin_simd,
    gin_dsp, gin_gui, gin_graphics and gin_plugin. The gin_*.{h,cpp} beside this file are Gin's with changes, docs/gin.md says which.

    With GIN_HEADLESS (module.wasm) there is no look and feel and no editor. Neither half has Gin's shared memory, semaphores,
    downloads, folder watcher, checks for updates and news, and none of its threads.
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>

#if ! GIN_HEADLESS
 #include <juce_audio_utils/juce_audio_utils.h>
 #include <juce_gui_basics/juce_gui_basics.h>
 #include <juce_gui_extra/juce_gui_extra.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <numeric>
#include <optional>

namespace gin
{
#include <gin/utilities/gin_util.h>
#include <gin/utilities/gin_easing.h>
#include "gin_realtimeasyncupdater.h"

#include <gin_dsp/dsp/gin_audioutil.h>
#include <gin_dsp/dsp/gin_audiofifo.h>
#include <gin_dsp/dsp/gin_easedvaluesmoother.h>
#include <gin_dsp/dsp/gin_lfo.h>
#include <gin_dsp/dsp/gin_valuesmoother.h>

#include "gin_parameter.h"
#include "gin_program.h"
#include "gin_processor.h"
#include <gin_plugin/plugin/gin_smoothedparameter.h>

#if ! GIN_HEADLESS
 #include <gin_gui/utilities/gin_asyncutilities.h>
 #include <gin_gui/utilities/gin_coalescedtimer.h>
 #include <gin_gui/images/gin_imageutilities.h>
 #include <gin_gui/components/gin_componentutils.h>
 #include <gin_gui/components/gin_ginlookandfeel.h>
 #include <gin_gui/components/gin_svgbutton.h>
 #include <gin_dsp/dsp/gin_scratchbuffer.h>
 #if GIN_LAYOUTS
  #include <gin_gui/components/gin_componentgrid.h>
  #include <gin_gui/utilities/gin_componentmap.h>
  #include <gin/utilities/gin_equationparser.h>
  using juce::Point; // gin_geometry.h has it without its namespace
  #include <gin/geometry/gin_catenary.h>
  #include <gin/geometry/gin_geometry.h>
  #include <gin_gui/utilities/gin_varianthelpers.h>
  #include "gin_layoutsupport.h"
 #endif
 #include <gin_dsp/components/gin_triggeredscope.h>
 #include <gin_dsp/components/gin_xyscope.h>

/** Only its colours, which the look and feel sets. */
struct WavetableComponent
{
    enum ColourIds
    {
        lineColourId       = 0x3331e10,
        backgroundColourId = 0x3331e11,
        waveColourId       = 0x3331e12,
        activeWaveColourId = 0x3331f13,
        phaseWaveColourId  = 0x3331f14
    };
};

bool wantsAccessibleKeyboard (juce::Component&);

 #include <gin_plugin/lookandfeel/gin_pluginlookandfeel.h>
 #include <gin_plugin/lookandfeel/gin_copperlookandfeel.h>
 #include <gin_plugin/lookandfeel/gin_images.h>
 #include <gin_plugin/lookandfeel/gin_resources.h>

 #include <gin_plugin/plugin/gin_imodmatrix.h>
 #include <gin_plugin/plugin/gin_modmatrix.h>
 #include <gin_plugin/plugin/gin_midilearn.h>

 #include <gin_plugin/components/gin_assets.h>
 #include "gin_pluginalertwindow.h"
 #include <gin_plugin/components/gin_modulationdepthslider.h>
 #include <gin_plugin/components/gin_pluginbutton.h>
 #include <gin_plugin/components/gin_plugincombobox.h>
 #include <gin_plugin/components/gin_pluginslider.h>
 #include <gin_plugin/components/gin_readout.h>
 #include <gin_plugin/components/gin_paramcomponent.h>
 #include <gin_plugin/components/gin_switch.h>
 #include <gin_plugin/components/gin_select.h>
 #include <gin_plugin/components/gin_knob.h>
 #include <gin_plugin/components/gin_patchbrowser.h>
 #include "gin_plugineditor.h"
 #include <gin_plugin/components/gin_scaledplugineditor.h>
#endif
} // namespace gin
