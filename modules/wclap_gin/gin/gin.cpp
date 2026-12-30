// The sources of what gin.h declares.
#include "gin.h"

#if GIN_LAYOUTS
 #include "BinaryData.h"
#endif

namespace gin
{
#include <gin/utilities/gin_util.cpp>
#include <gin_dsp/dsp/gin_audioutil.cpp>

#include "gin_processor.cpp"
#include "gin_program.cpp"
#include "gin_parameter.cpp"

#if ! GIN_HEADLESS
 #include <gin_gui/utilities/gin_asyncutilities.cpp>
 #include <gin_gui/images/gin_imageutilities.cpp>
 #include <gin_gui/components/gin_ginlookandfeel.cpp>
 #include <gin_dsp/dsp/gin_scratchbuffer.cpp>
 #if GIN_LAYOUTS
  #include <gin_gui/components/gin_componentgrid.cpp>
  #include <gin_gui/utilities/gin_componentmap.cpp>
  #include <gin_gui/utilities/gin_varianthelpers.cpp>
  #include "gin_layoutsupport.cpp"
 #endif
 #include <gin_dsp/components/gin_triggeredscope.cpp>
 #include <gin_dsp/components/gin_xyscope.cpp>

 #include <gin_plugin/plugin/gin_modmatrix.cpp>
 #include <gin_plugin/plugin/gin_midilearn.cpp>

 #include "gin_assets.cpp"
 #include "gin_plugineditor.cpp"
 #include <gin_plugin/components/gin_patchbrowser.cpp>
 #include <gin_plugin/components/gin_readout.cpp>
 #include <gin_plugin/components/gin_paramcomponent.cpp>
 #include <gin_plugin/components/gin_switch.cpp>
 #include <gin_plugin/components/gin_select.cpp>
 #include <gin_plugin/components/gin_knob.cpp>

 #include <gin_plugin/lookandfeel/gin_images.cpp>
 #include <gin_plugin/lookandfeel/gin_pluginlookandfeel.cpp>
 #include <gin_plugin/lookandfeel/gin_copperlookandfeel.cpp>
 #include <gin_plugin/lookandfeel/gin_resources.cpp>
#endif
} // namespace gin
