# JUCE editors with OpenGL

For whoever ports a JUCE plugin whose editor uses `juce::OpenGLContext`. The kit runs it on WebGL 2 in the plugin's page, so
the plugin keeps its renderer and its shaders. Written with the port of WT Synth (JUCE, 42 shaders, one
context for the whole editor). Statements marked *untested* follow from the source only.

## Turning it on

In the port's `wclap/CMakeLists.txt`, in the editor's half, after including `cmake/circuit-forge-juce.cmake`:

```cmake
circuit_forge_opengl(my_target)   # the target the editor's sources belong to
```

`#include <juce_opengl/juce_opengl.h>` then finds the kit's version. The module (DSP) half has no `juce_opengl`: keep
editor sources out of it. The page needs nothing beyond the kit's `webclap-ui.js` and `webclap-ui-worker.js`.

## How it works

| File | What it does |
| --- | --- |
| `modules/wclap_juce/opengl/juce_opengl/juce_opengl.h` | the module header in place of JUCE's: OpenGL ES 3, plus desktop names that ES lacks |
| `modules/wclap_juce/juce_opengl_wclap.cpp` | compiles JUCE's own textures, framebuffers, shader programs and graphics context |
| `modules/wclap_juce/native/opengl.cpp` | `OpenGLContext`: attaching, rendering, resizing, `copyTexture` |
| `modules/wclap_juce/native/glsl.h` | translates shaders to GLSL ES 3.00 |
| `modules/wclap_juce/native/opengl_compat.cpp` | replaces the `gl…` functions that behave differently in WebGL |
| `modules/wclap_juce/native/windowing.cpp` | leaves the windows transparent where a GL picture shows |
| `modules/wclap_juce/page/webclap-ui-worker.js` | puts GL pictures and windows together |
| `tools/gl-check`, `scripts/check-gl.sh` | the test, see below |

- Every attached context with a renderer has its own `OffscreenCanvas` with a WebGL 2 context, in the editor's worker.
- There is **one thread**. `renderOpenGL()` runs inside `webclap::tick()`, after messages, timers and repaints: once per
  frame with continuous repainting, otherwise after `triggerRepaint()`, a repaint of the component or a resize.
  `executeOnGLThread()` runs at once, or before the next render if the context isn't ready.
- A context exists while its component is on screen with a size. Hiding it calls `openGLContextClosing()`, showing it
  again `newOpenGLContextCreated()`.
- A context **without a renderer** (attached only to speed up JUCE's drawing) creates no WebGL context. The component
  paints in software like any other, and `isAttached()` is true.
- Without WebGL 2 the component shows a sentence saying so (*untested*).

### Together with software-drawn components

Per frame the worker draws, from back to front: grey (24, 24, 24), the GL canvases, then the layer with all JUCE windows. In
that layer the GL component's area is cleared to transparent and then painted over by its own `paint()` and children (if
component painting is on), siblings in front of it, and other windows such as menus. Half transparent components blend with
the GL picture. A sibling *behind* the GL component is hidden, also where the GL picture is transparent.

An editor without a GL surface takes the same path as before, without the extra layer.

### Resize and high-DPI

The canvas has the component's size in physical pixels. A change of size or scale resizes it before the next render,
`getRenderingScale()` is the factor, and the viewport is set before every `renderOpenGL()`.

## Shaders

Translated when the plugin calls `glShaderSource`, also through `OpenGLShaderProgram`:

- `#version` lines are replaced by `#version 300 es`; desktop `#extension` lines and those built into ES 3.00 are dropped
- `attribute`, `varying`, `gl_FragColor`, `gl_FragData[n]`, `texture2D` and its variants, `texture3D`, `textureCube`
- `precision highp float` and `int` as defaults, which ES requires in fragment shaders
- line numbers in error messages stay those of the plugin's source

JUCE's `translateVertexShaderToV3` and `translateFragmentShaderToV3` may stay. Only attributes, varyings, `gl_FragColor`,
`texture2D`, `#version`, one `GL_ARB_` extension and precisions are tested; the rest of the list is *untested*.

By hand:

- **int to float.** Desktop GLSL converts by itself, ES doesn't: `float x = 1;` and `2 * x` must become `1.0` and `2.0 * x`.
- **Precision words in odd places**, such as `mediump x = …` for an existing variable.
- **Calls that JUCE 8's `context.extensions` lacks**: write `juce::gl::glTransformFeedbackVaryings (…)` and so on.
- **`using namespace juce::gl;`** in files that call `gl…` directly, if the plugin was written before JUCE 6.1.

A shader that fails logs `[webclap-ui] a shader did not compile: …` or `a shader program did not link: …` to the console,
in release builds too. Look for that line first when something is missing or black.

## What behaves differently from WebGL

`opengl_compat.cpp` replaces these for the whole editor: unknown capabilities and hints (`GL_LINE_SMOOTH`, `GL_MULTISAMPLE`)
are ignored; BGRA pixels are converted on upload and read-back; texture 0 is a real, empty texture as on the desktop;
`glMapBufferRange` and `glUnmapBuffer` work on a copy.

## Not supported

- geometry, tessellation and compute shaders; fixed-function GL (`glBegin`, matrices), `GL_QUADS`, vertex data without a buffer
- smoothed lines; lines wider than what WebGL offers
- sharing objects between contexts (`setNativeSharedContext` does nothing)
- a render thread, `setSwapInterval`
- `glMapBufferRange` without waiting for the GPU: reading back is synchronous. Firefox warns that it "likely causes pipeline
  stalls". WT Synth reads transform feedback this way in every frame.
- Lost contexts: the renderer is closed and created again when the browser restores one. *Untested.*

## What was checked

`scripts/check-gl.sh` builds a small editor and compares 13 points of page screenshots with known colours:
a component painted over GL, a texture that is no power of two, JUCE `Graphics` into an `OpenGLFrameBuffer`, `copyTexture`,
a GLSL 1.20 shader, a half transparent overlay across the edge, and a context without a renderer. It does so small, resized,
small again, with a menu open, after hiding and showing, and with a single requested repaint. Run it after every change to
the files above.

Last result: **PASS** in Chromium 158, WebKit 27.2 and Firefox 159, each at 1x and 2x, without a GL error in the console.

WT Synth itself was opened and looked at in all three browsers at 1x and 2x, and used by mouse and keyboard in Chromium.
All of this ran headless. Measured at 1x and 1400 x 820:

| Browser | Frames/s | Putting the layers together |
| --- | --- | --- |
| Chromium with GPU (`--use-angle=metal --enable-gpu`) | 60 | 0.03 ms on the CPU |
| Chromium without GPU | 30 | 19 ms |
| WebKit | 60 | not noted |

A visible browser window, several GL components with a renderer at once, and depth or stencil buffers are *untested*.

## Problems and their causes

| Symptom | Cause | Fix |
| --- | --- | --- |
| The editor is 1 x 1 pixel | JUCE 8.0.18 asks for `logicalBounds`, `userBounds` and `physicalBounds` of a display, the kit filled only the older fields | in `windowing.cpp` |
| Controls are black; "No precision specified for (float)" | ES needs a default precision | translator |
| One shader: syntax error at an assignment | a stray `mediump`, accepted by desktop compilers | removed in the plugin |
| Texts and images shrink when they are drawn again | JUCE takes any earlier GL error for "this texture size is not possible" and rounds up to a power of two | errors are cleared before a texture is allocated |
| The same, only for some images | the plugin itself computed with power-of-two texture sizes, which JUCE 8 no longer has | plugin uses the image's size |
| `GL_LINE_SMOOTH` undeclared; errors from `glEnable` | not part of ES | names in the header, ignored at run time |
| WebKit and Firefox log "texParameter: no texture" | texture 0 is no texture in WebGL | stand-in texture |
| Scopes, meters and other regular updates never reach the page, in some hosts | JUCE's millisecond counter stood still: a clock that counts from 1970 doesn't fit in 32 bits, and WebAssembly's conversion stays at the maximum instead of wrapping. Not an OpenGL problem, and it affects every JUCE port | `patches/juce-8.0.18-wclap.patch` |
| An edited curve jumps back | the module sent the whole state to the page after every edit made there | `PageExtension::pageEditedState` instead of `updateHostDisplay` |
| The first screenshot in headless WebKit lacks the canvas | also with a plain 2D canvas drawn by a worker, so not this code | the test looks again |
| At pixel density 2 every click lands at half its distance from the corner | the plugin lays out its components in pixels, and its own changed JUCE converted the mouse positions (`getPixelScaling`) | the editor gives that component its size in pixels and `setTransform (scale (1 / scale))` |
| Knobs and curves ignore modulation, or sit at zero | the editor reads outputs of the audio engine directly, which in the page is a copy that doesn't run | the port sends these values, see `vital/wclap/sync.h` |

## Other plugins

Read, not built:

- **Helm**: one renderer for the editor, simple shaders with float literals, `GL_LINE_SMOOTH`, `glDrawElements`,
  `OpenGLTexture`. Everything it calls is covered. Expected to work once it compiles with JUCE 8; its lines will not be smoothed.
- **Frequalizer** and **The Kiss of Shame**: attach a context without a renderer. That path is part of the test.
