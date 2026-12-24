// The editor that check.mjs looks at. Layout at 400 x 300, everything scales with the window:
//
//   left half     a component with an OpenGLContext, OpenGLRenderer and its own paint() on top
//   right top     a component whose context has no renderer (only "accelerates" paint())
//   right bottom  a button that switches between two window sizes
//   middle        a half transparent software component across the edge of the GL component
//   'm' key       a menu (a window of its own) over the GL component
//   'h' key       hides or shows the GL component: its context closes and is created again
//   'c' key       from continuous repainting to one repaint on request, with the image in the lower half

#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_opengl/juce_opengl.h>

#include <emscripten.h>
#include <wclap_juce/editor.h>

using namespace juce;
using namespace juce::gl;

namespace
{
// Written as for desktop OpenGL 2: a #version, no precisions, and names that GLSL ES 3.00 has dropped
constexpr auto vertexShader = R"(#version 120
attribute vec2 position; // attribute in a comment
varying vec2 where;
void main()
{
    where = position * 0.5 + 0.5;
    gl_Position = vec4 (position, 0.0, 1.0);
}
)";

constexpr auto fragmentShader = R"(#version 120
#extension GL_ARB_texture_rectangle : enable
varying vec2 where;
uniform sampler2D image;
uniform float textured;
void main()
{
    gl_FragColor = textured > 0.5 ? texture2D (image, where) : vec4 (where, 0.0, 1.0);
}
)";

struct GlView final : Component, private OpenGLRenderer
{
    GlView()
    {
        context.setOpenGLVersionRequired (OpenGLContext::openGL3_2);
        context.setRenderer (this);
        context.setContinuousRepainting (true);
        context.attachTo (*this);
    }

    ~GlView() override { context.detach(); }

    void paint (Graphics& g) override
    {
        g.setColour (Colours::blue);
        g.fillRect (getLocalBounds().removeFromTop (getHeight() / 10)); // painted over the GL picture
    }

    void newOpenGLContextCreated() override
    {
        program = std::make_unique<OpenGLShaderProgram> (context);
        ok = program->addVertexShader (OpenGLHelpers::translateVertexShaderToV3 (vertexShader))
             && program->addFragmentShader (OpenGLHelpers::translateFragmentShaderToV3 (fragmentShader)) && program->link();

        const float corners[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
        context.extensions.glGenBuffers (1, &buffer);
        context.extensions.glBindBuffer (GL_ARRAY_BUFFER, buffer);
        context.extensions.glBufferData (GL_ARRAY_BUFFER, sizeof (corners), corners, GL_STATIC_DRAW);

        // Not a power of two. Red above, green below.
        Image image (Image::ARGB, 37, 21, true);
        image.clear ({ 0, 0, 37, 10 }, Colours::red);
        image.clear ({ 0, 10, 37, 11 }, Colours::lime);
        glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); // an error in WebGL: nothing is bound
        texture.loadImage (image);
        ok = ok && texture.getWidth() == 37 && texture.getHeight() == 21;

        // JUCE's own drawing on the GPU. Magenta above, cyan below.
        ok = ok && offscreen.initialise (context, 30, 30);
        const auto graphics = createOpenGLGraphicsContext (context, offscreen);
        Graphics g (*graphics);
        g.fillAll (Colours::magenta);
        g.setColour (Colours::cyan);
        g.fillRect (0, 15, 30, 15);
    }

    void renderOpenGL() override
    {
        const auto w = roundToInt (getWidth() * context.getRenderingScale()), h = roundToInt (getHeight() * context.getRenderingScale());
        OpenGLHelpers::clear (ok ? Colours::black : Colours::white);
        glEnable (GL_LINE_SMOOTH); // desktop only
        glHint (GL_LINE_SMOOTH_HINT, GL_NICEST);
        ok = ok && glGetError() == GL_NO_ERROR;
        program->use();
        draw (0, 0, w, h / 2, plain ? texture.getTextureID() : 0);     // lower half: a gradient, or the image
        draw (0, h / 2, w / 2, h / 2, texture.getTextureID());         // upper left: the image
        draw (w / 2, h / 2, w / 2, h / 2, offscreen.getTextureID());   // upper right: the framebuffer

        glViewport (0, 0, w, h);
        glBindTexture (GL_TEXTURE_2D, offscreen.getTextureID());
        const Rectangle<int> area (0, h * 6 / 10, w / 4, h / 5);
        context.copyTexture (area, area, w, h, false);                 // and again, on the gradient
    }

    void openGLContextClosing() override
    {
        context.extensions.glDeleteBuffers (1, &buffer);
        program = nullptr;
        texture.release();
        offscreen.release();
    }

    void draw (int x, int y, int w, int h, GLuint id)
    {
        glViewport (x, y, w, h);
        context.extensions.glActiveTexture (GL_TEXTURE0);
        glBindTexture (GL_TEXTURE_2D, id);
        program->setUniform ("image", 0);
        program->setUniform ("textured", id != 0 ? 1.0f : 0.0f);
        OpenGLShaderProgram::Attribute position (*program, "position");
        context.extensions.glBindBuffer (GL_ARRAY_BUFFER, buffer);
        context.extensions.glVertexAttribPointer (position.attributeID, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        context.extensions.glEnableVertexAttribArray (position.attributeID);
        glDrawArrays (GL_TRIANGLE_STRIP, 0, 4);
        context.extensions.glDisableVertexAttribArray (position.attributeID);
    }

    OpenGLContext context;
    std::unique_ptr<OpenGLShaderProgram> program;
    OpenGLTexture texture;
    OpenGLFrameBuffer offscreen;
    GLuint buffer = 0;
    bool ok = false, plain = false;
};

struct AttachedView final : Component
{
    AttachedView() { context.setComponentPaintingEnabled (true); context.attachTo (*this); }
    ~AttachedView() override { context.detach(); }
    void paint (Graphics& g) override { g.fillAll (context.isAttached() ? Colours::orange : Colours::white); }
    OpenGLContext context;
};

struct Overlay final : Component
{
    Overlay() { setInterceptsMouseClicks (false, false); }
    void paint (Graphics& g) override { g.fillAll (Colours::white.withAlpha (0.5f)); }
};

struct Editor final : Component
{
    Editor()
    {
        addAndMakeVisible (gl);
        addAndMakeVisible (attached);
        addAndMakeVisible (size);
        addAndMakeVisible (overlay);
        size.onClick = [this] { setSize (getWidth() == 400 ? 600 : 400, getHeight() == 300 ? 450 : 300); };
        setWantsKeyboardFocus (true);
        setSize (400, 300);
    }

    void paint (Graphics& g) override { g.fillAll (Colours::darkgrey); }

    void resized() override
    {
        const auto w = getWidth(), h = getHeight();
        gl.setBounds (0, 0, w / 2, h);
        attached.setBounds (w / 2, 0, w / 2, h / 2);
        size.setBounds (w * 3 / 4, h * 3 / 4, w / 5, h / 6);
        overlay.setBounds (w * 3 / 8, h * 6 / 10, w / 4, h / 5);
    }

    bool keyPressed (const KeyPress& key) override
    {
        if (key.getTextCharacter() == 'h')
        {
            gl.setVisible (! gl.isVisible());
            return true;
        }

        if (key.getTextCharacter() == 'c')
        {
            gl.context.setContinuousRepainting (false);
            gl.context.executeOnGLThread ([this] (OpenGLContext&) { gl.plain = true; }, true);
            gl.context.triggerRepaint();
            return true;
        }

        if (key.getTextCharacter() != 'm')
            return false;
        PopupMenu menu;
        menu.addColouredItem (1, "A menu over the GL picture", Colours::black);
        menu.showMenuAsync (PopupMenu::Options().withTargetScreenArea ({ 20, 60, 1, 1 }).withMinimumWidth (120));
        return true;
    }

    GlView gl;
    AttachedView attached;
    TextButton size { "Size" };
    Overlay overlay;
};

std::unique_ptr<ScopedJuceInitialiser_GUI> juceInitialiser;
Editor* editor = nullptr;
double ratio = 1.0;
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_screen (int w, int h) { webclap::setScreenSize (w, h); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_init (double pixelRatio)
{
    ratio = pixelRatio;
    webclap::setDesktop (400, 300, pixelRatio);
    juceInitialiser = std::make_unique<ScopedJuceInitialiser_GUI>();
    editor = new Editor;
    editor->addToDesktop (0);
    editor->setVisible (true);
    editor->grabKeyboardFocus();
    return 1;
}
EMSCRIPTEN_KEEPALIVE int wclap_ui_frame (double time)
{
    const auto changed = webclap::tick (time);
    if (webclap::getFramebufferWidth() != roundToInt (editor->getWidth() * ratio))
        webclap::setDesktop (editor->getWidth(), editor->getHeight(), ratio);
    return changed ? (int) webclap::getDirtyRects().size() : 0;
}
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_desktop (int w, int h, double pixelRatio) { ratio = pixelRatio; webclap::setDesktop (w, h, pixelRatio); }
EMSCRIPTEN_KEEPALIVE const uint8_t* wclap_ui_framebuffer() { return webclap::getFramebuffer(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_width() { return webclap::getFramebufferWidth(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_height() { return webclap::getFramebufferHeight(); }
EMSCRIPTEN_KEEPALIVE const int* wclap_ui_dirty_rects() { return reinterpret_cast<const int*> (webclap::getDirtyRects().data()); }
EMSCRIPTEN_KEEPALIVE void wclap_ui_mouse (int type, float x, float y, int buttons, int modifiers) { webclap::mouse ((webclap::MouseEventType) type, x, y, buttons, modifiers); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_wheel (float x, float y, float dx, float dy, int smooth, int modifiers) { return webclap::wheel (x, y, dx, dy, smooth != 0, modifiers) ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE int wclap_ui_key (int down, int code, int character, int modifiers) { return webclap::key (down != 0, code, (juce_wchar) character, modifiers) ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE void wclap_ui_focus (int focused) { webclap::focus (focused != 0); }
EMSCRIPTEN_KEEPALIVE void wclap_ui_clipboard (const char* text) { webclap::setClipboardText (String::fromUTF8 (text)); }
EMSCRIPTEN_KEEPALIVE void wclap_ui_receive (const uint8_t*, int) {}
}
