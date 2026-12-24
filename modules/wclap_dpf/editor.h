// A DPF plugin's UI in a web page, the counterpart of plugin.h. editor.cpp takes the place of DistrhoUIMain.cpp: DGL
// draws with WebGL into the page's canvas through DPF's own web backend, on the page's main thread.
#pragma once

#include <cstddef>
#include <cstdint>

namespace wclap_dpf
{
/** Sends a frame of the plugin's own type (protocol.h: firstPluginType and up) to its PageExtension. */
void sendToPlugin (uint8_t type, const void* payload, size_t size);

/** Define it to get the frames the PageExtension sends. The UI exists by then and has its parameters and states. */
void receiveFromPlugin (uint8_t type, const uint8_t* payload, size_t size);
} // namespace wclap_dpf
