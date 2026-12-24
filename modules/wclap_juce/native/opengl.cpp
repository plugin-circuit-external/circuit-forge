/*
    juce_webclap: OpenGLContext on WebGL 2.

    Each attached context draws into an OffscreenCanvas of its own, which the worker puts under the software-painted
    windows (see "GL surfaces" in editor.h). The component's area in its window is made transparent, and what is painted on
    top of it (its own paint() if component painting is on, siblings in front, other windows) covers the GL picture.
    JUCE paints the same way into a texture on top of the renderer's output.

    Everything runs on the editor's one thread: a render is part of webclap::tick(), after messages, timers and
    repaints. There is no render thread and nothing to lock. Continuous repainting renders once per frame of the page.

    Contexts can't share objects (WebGL has no sharing) and copyTexture draws with a shader of its own.

    Included by juce_opengl_wclap.cpp.
*/

#include <wclap_juce/editor.h>

EM_JS_DEPS (juce_webclap_gl, "$GL");

EM_JS (int, juce_webclap_gl_create, (int id, int antialias, int depth), {
    const canvas = new OffscreenCanvas (1, 1);
    const attributes = {alpha: true, antialias: !!antialias, depth: !!depth, stencil: true, premultipliedAlpha: true,
        preserveDrawingBuffer: true, majorVersion: 2, minorVersion: 0, enableExtensionsByDefault: 1};
    const context = canvas.getContext ("webgl2", attributes);
    if (!context) return 0;
    canvas.addEventListener ("webglcontextlost", event => event.preventDefault());
    const host = Module["webclapHost"];
    if (host && host.addGlSurface) host.addGlSurface (id, canvas);
    return GL.registerContext (context, attributes);
});

EM_JS (void, juce_webclap_gl_destroy, (int id, int handle), {
    const host = Module["webclapHost"];
    if (host && host.removeGlSurface) host.removeGlSurface (id);
    const context = GL.getContext (handle);
    const lose = context && context.GLctx.getExtension ("WEBGL_lose_context");
    GL.deleteContext (handle);
    if (lose) lose.loseContext(); // browsers keep only a few contexts alive: free it now, not at the next collection
});

EM_JS (int, juce_webclap_gl_make_current, (int handle), { return GL.makeContextCurrent (handle) ? 1 : 0; });
EM_JS (int, juce_webclap_gl_is_lost, (int handle), { return GL.getContext (handle).GLctx.isContextLost() ? 1 : 0; });

EM_JS (void, juce_webclap_gl_resize, (int handle, int width, int height), {
    const canvas = GL.getContext (handle).GLctx.canvas;
    if (canvas.width !== width) canvas.width = width;
    if (canvas.height !== height) canvas.height = height;
});

EM_JS (void, juce_webclap_gl_present, (int id, int x, int y), {
    const host = Module["webclapHost"];
    if (host && host.presentGlSurface) host.presentGlSurface (id, x, y);
});

namespace juce
{

//==============================================================================
class OpenGLContext::NativeContext
{
public:
    /** Without a renderer a context only speeds up JUCE's own drawing, which here the windows do: nothing for the GPU. */
    NativeContext (const OpenGLPixelFormat& format, bool multisampling, bool componentsOnly)
        : isComponentsOnly (componentsOnly), id (++lastId),
          handle (componentsOnly ? 0 : juce_webclap_gl_create (id, multisampling || format.multisamplingLevel > 0, format.depthBufferBits > 0))
    {
    }

    ~NativeContext()
    {
        if (handle != 0)
        {
            defaultTextures.erase (handle);
            juce_webclap_gl_destroy (id, handle);
        }
    }

    const bool isComponentsOnly;

    bool createdOk() const            { return handle != 0 || isComponentsOnly; }
    bool isLost() const               { return juce_webclap_gl_is_lost (handle) != 0; }
    bool makeActive() const           { active = handle != 0 && juce_webclap_gl_make_current (handle) != 0 ? this : nullptr; return isActive(); }
    bool isActive() const             { return active == this; }
    static void deactivateCurrentContext() { juce_webclap_gl_make_current (0); active = nullptr; }
    void resize (Rectangle<int> area) { juce_webclap_gl_resize (handle, area.getWidth(), area.getHeight()); }
    void present (Rectangle<int> area) { juce_webclap_gl_present (id, area.getX(), area.getY()); }
    void* getRawContext() const       { return reinterpret_cast<void*> ((pointer_sized_int) handle); }

    void addListener (NativeContextListener& l)    { listeners.add (&l); }
    void removeListener (NativeContextListener& l) { listeners.remove (&l); }

private:
    static inline int lastId = 0;
    static inline const NativeContext* active = nullptr;

    const int id, handle;
    ListenerList<NativeContextListener> listeners; // Android's: a paused app loses its framebuffers, a page doesn't
};

void OpenGLContext::NativeContextListener::addListener (OpenGLContext& c, NativeContextListener& l)    { c.nativeContext->addListener (l); }
void OpenGLContext::NativeContextListener::removeListener (OpenGLContext& c, NativeContextListener& l) { c.nativeContext->removeListener (l); }

//==============================================================================
/** The attached component's cached image: paints into its window as if there were none, on a transparent area. */
class OpenGLContext::CachedImage final : public CachedComponentImage,
                                         private webclap::GlSurface
{
public:
    CachedImage (OpenGLContext& c, Component& target) : context (c), component (target)
    {
        native = std::make_unique<NativeContext> (c.openGLPixelFormat, c.useMultisampling, c.renderer == nullptr && c.renderComponents);

        if (native->createdOk())
            context.nativeContext = native.get();
        else
            native = nullptr;

        webclap::addGlSurface (*this);
    }

    ~CachedImage() override
    {
        stop();
        webclap::removeGlSurface (*this);
    }

    void stop()
    {
        if (std::exchange (initialised, false))
            close();

        if (native != nullptr)
        {
            context.nativeContext = nullptr;
            native = nullptr;
        }
    }

    OpenGLContext& getContext() const { return context; }
    static CachedImage* get (Component& c) { return dynamic_cast<CachedImage*> (c.getCachedComponentImage()); }

    //==============================================================================
    void paint (Graphics& g) override
    {
        if (native != nullptr && native->isComponentsOnly)
            return component.paintEntireComponent (g, false);

        auto& target = g.getInternalContext();
        target.saveState();
        target.setFill (FillType (native != nullptr ? Colours::transparentBlack : Colours::black));
        target.fillRect (component.getLocalBounds(), true); // replaces what is there
        target.restoreState();

        if (native == nullptr)
        {
            g.setColour (Colours::white);
            g.setFont (15.0f);
            g.drawFittedText ("This editor needs WebGL 2, which this browser doesn't offer.", component.getLocalBounds().reduced (20),
                              Justification::centred, 4);
        }
        else if (context.renderComponents)
        {
            component.paintEntireComponent (g, false);
        }
    }

    // false: the window repaints the area itself
    bool invalidateAll() override                     { return allowed(); }
    bool invalidate (const Rectangle<int>&) override  { return allowed(); }
    void releaseResources() override                  {}

    //==============================================================================
    bool needsRender = true;
    std::vector<AsyncWorker::Ptr> work;
    std::map<std::string, ReferenceCountedObjectPtr<ReferenceCountedObject>> associatedObjects;

    void runNow (AsyncWorker::Ptr worker)
    {
        if (initialised && context.makeActive())
        {
            (*worker) (context);
            deactivateCurrentContext();
        }
        else
        {
            work.push_back (std::move (worker));
        }
    }

private:
    bool allowed()
    {
        needsRender = true;
        return native == nullptr || context.renderComponents; // nothing painted: the window's area stays transparent
    }

    Rectangle<int> getArea() const override
    {
        if (native == nullptr || native->isComponentsOnly || ! component.isShowing())
            return {};

        auto* peer = component.getPeer();

        if (peer == nullptr)
            return {};

        const auto scale = peer->getPlatformScaleFactor();
        return (peer->localToGlobal (peer->getComponent().getLocalArea (&component, component.getLocalBounds())).toDouble() * scale).toNearestInt();
    }

    void close()
    {
        if (native == nullptr || ! context.makeActive())
            return;

        if (context.renderer != nullptr)
            context.renderer->openGLContextClosing();

        associatedObjects.clear();
        deactivateCurrentContext();
    }

    void render() override
    {
        const auto area = getArea();

        if (area.isEmpty())
            return;

        if (native->isLost())
        {
            wasLost = true;
            return;
        }

        if (std::exchange (wasLost, false) && std::exchange (initialised, false))
            close(); // the browser gave the context back empty: let the renderer make its objects again

        if (area != lastArea)
        {
            native->resize (area);
            lastArea = area;
            needsRender = true;
        }

        if (! needsRender && ! context.continuousRepaint && work.empty())
            return;

        if (! context.makeActive())
            return;

        glViewport (0, 0, area.getWidth(), area.getHeight());
        context.currentRenderScale = area.getWidth() / jmax (1.0, (double) component.getWidth());

        if (! std::exchange (initialised, true))
        {
            glBindTexture (GL_TEXTURE_2D, 0); // see opengl_compat.cpp
            if (context.renderer != nullptr)
                context.renderer->newOpenGLContextCreated();
        }

        for (const auto& worker : std::exchange (work, {}))
            (*worker) (context);

        needsRender = false;

        if (context.renderer != nullptr)
        {
            glBindFramebuffer (GL_FRAMEBUFFER, 0);
            glViewport (0, 0, area.getWidth(), area.getHeight());
            context.renderer->renderOpenGL();
        }

        deactivateCurrentContext();
        native->present (area);
    }

    OpenGLContext& context;
    Component& component;
    std::unique_ptr<NativeContext> native;
    Rectangle<int> lastArea;
    bool initialised = false, wasLost = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CachedImage)
};

//==============================================================================
/** Attaches while the component is on screen, as on the desktop: an editor may count on openGLContextClosing. */
class OpenGLContext::Attachment final : public ComponentMovementWatcher
{
public:
    Attachment (OpenGLContext& c, Component& target) : ComponentMovementWatcher (&target), context (c) { update(); }
    ~Attachment() override { remove(); }

    void componentMovedOrResized (bool, bool) override { update(); }
    void componentPeerChanged() override               { remove(); update(); }
    void componentVisibilityChanged() override         { update(); }

    using ComponentMovementWatcher::componentMovedOrResized;
    using ComponentMovementWatcher::componentVisibilityChanged;

private:
    void update()
    {
        auto& target = *getComponent();
        const auto wanted = ! context.overrideCanAttach && target.getWidth() > 0 && target.getHeight() > 0 && target.isShowing();

        if (wanted == (CachedImage::get (target) != nullptr))
            return;

        if (wanted)
        {
            target.setCachedComponentImage (new CachedImage (context, target));
            target.repaint();
        }
        else
        {
            remove();
        }
    }

    void remove()
    {
        if (auto* target = getComponent())
            if (auto* image = CachedImage::get (*target))
            {
                image->stop();
                target->setCachedComponentImage (nullptr);
            }

        context.nativeContext = nullptr;
    }

    OpenGLContext& context;
};

//==============================================================================
static OpenGLContext* activeContext = nullptr;

bool OpenGLHelpers::isContextActive() { return activeContext != nullptr; }

OpenGLContext::OpenGLContext() {}
OpenGLContext::~OpenGLContext() { detach(); }

void OpenGLContext::setRenderer (OpenGLRenderer* r) noexcept                        { renderer = r; }
void OpenGLContext::setComponentPaintingEnabled (bool b) noexcept                   { renderComponents = b; }
void OpenGLContext::setContinuousRepainting (bool b) noexcept                       { continuousRepaint = b; triggerRepaint(); }
void OpenGLContext::setPixelFormat (const OpenGLPixelFormat& f) noexcept            { openGLPixelFormat = f; }
void OpenGLContext::setTextureMagnificationFilter (TextureMagnificationFilter f) noexcept { texMagFilter = f; }
void OpenGLContext::setNativeSharedContext (void*) noexcept                         {}
void OpenGLContext::setMultisamplingEnabled (bool b) noexcept                       { useMultisampling = b; }
void OpenGLContext::setOpenGLVersionRequired (OpenGLVersion v) noexcept             { versionRequired = v; }
void OpenGLContext::setImageCacheSize (size_t s) noexcept                           { imageCacheMaxSize = s; }
size_t OpenGLContext::getImageCacheSize() const noexcept                            { return imageCacheMaxSize; }

void OpenGLContext::attachTo (Component& component)
{
    if (getTargetComponent() == &component)
        return;

    detach();
    attachment = std::make_unique<Attachment> (*this, component);
}

void OpenGLContext::detach()                                     { attachment = nullptr; nativeContext = nullptr; }
bool OpenGLContext::isAttached() const noexcept                  { return nativeContext != nullptr; }
Component* OpenGLContext::getTargetComponent() const noexcept    { return attachment != nullptr ? attachment->getComponent() : nullptr; }
OpenGLContext* OpenGLContext::getCurrentContext()                { return activeContext; }
bool OpenGLContext::isActive() const noexcept                    { return nativeContext != nullptr && nativeContext->isActive(); }
bool OpenGLContext::isCoreProfile() const                        { return isAttached(); }
bool OpenGLContext::areShadersAvailable() const                  { return isAttached(); }
bool OpenGLContext::isTextureNpotSupported() const               { return isAttached(); }
unsigned int OpenGLContext::getFrameBufferID() const noexcept    { return 0; }
void OpenGLContext::swapBuffers()                                {} // the page shows a frame when the render returns
bool OpenGLContext::setSwapInterval (int)                        { return false; }
int OpenGLContext::getSwapInterval() const                       { return 1; }
void* OpenGLContext::getRawContext() const noexcept              { return nativeContext != nullptr ? nativeContext->getRawContext() : nullptr; }

OpenGLContext* OpenGLContext::getContextAttachedTo (Component& c) noexcept
{
    auto* image = dynamic_cast<CachedImage*> (c.getCachedComponentImage());
    return image != nullptr ? &image->getContext() : nullptr;
}

bool OpenGLContext::makeActive() const noexcept
{
    activeContext = nativeContext != nullptr && nativeContext->makeActive() ? const_cast<OpenGLContext*> (this) : nullptr;
    return activeContext != nullptr;
}

void OpenGLContext::deactivateCurrentContext()
{
    NativeContext::deactivateCurrentContext();
    activeContext = nullptr;
}

OpenGLContext::CachedImage* OpenGLContext::getCachedImage() const noexcept
{
    auto* target = getTargetComponent();
    return target != nullptr ? CachedImage::get (*target) : nullptr;
}

void OpenGLContext::triggerRepaint()
{
    if (auto* image = getCachedImage())
        image->needsRender = true;
}

void OpenGLContext::execute (AsyncWorker::Ptr worker, bool)
{
    if (auto* image = getCachedImage())
        image->runNow (std::move (worker));
}

ReferenceCountedObject* OpenGLContext::getAssociatedObject (const char* name) const
{
    auto* image = getCachedImage();

    if (image == nullptr)
        return nullptr;

    const auto it = image->associatedObjects.find (name);
    return it != image->associatedObjects.end() ? it->second.get() : nullptr;
}

void OpenGLContext::setAssociatedObject (const char* name, ReferenceCountedObject* object)
{
    if (auto* image = getCachedImage())
    {
        if (object != nullptr)
            image->associatedObjects[name] = object;
        else
            image->associatedObjects.erase (name);
    }
}

//==============================================================================
void OpenGLContext::copyTexture (const Rectangle<int>& clip, const Rectangle<int>& anchor, int width, int height, bool flipped, bool blend)
{
    struct CopyProgram final : public ReferenceCountedObject
    {
        explicit CopyProgram (OpenGLContext& c) : program (c)
        {
            program.addVertexShader ("attribute highp vec2 corner; uniform highp vec4 clip, anchor; varying highp vec2 at;"
                                     "void main() { highp vec2 p = clip.xy + corner * clip.zw; at = (p - anchor.xy) / anchor.zw;"
                                     "gl_Position = vec4 (p, 0.0, 1.0); }");
            program.addFragmentShader ("uniform sampler2D source; varying highp vec2 at; void main() { gl_FragColor = texture2D (source, at); }");
            program.link();
        }

        OpenGLShaderProgram program;
    };

    if (width <= 0 || height <= 0)
        return;

    static constexpr char name[] = "webclapCopyTexture";
    auto* copy = static_cast<CopyProgram*> (getAssociatedObject (name));

    if (copy == nullptr)
        setAssociatedObject (name, copy = new CopyProgram (*this));

    if (blend)
    {
        glEnable (GL_BLEND);
        glBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    else
    {
        glDisable (GL_BLEND);
    }

    // The target in clip space (y up), the texture's own rows bottom up unless flipped
    const auto sx = 2.0f / (float) width, sy = -2.0f / (float) height;
    const auto top = flipped ? anchor.getY() : anchor.getBottom();
    const auto rows = flipped ? anchor.getHeight() : -anchor.getHeight();

    GLint previousProgram = 0, previousBuffer = 0;
    const auto depthTest = glIsEnabled (GL_DEPTH_TEST);
    glDisable (GL_DEPTH_TEST);
    glGetIntegerv (GL_CURRENT_PROGRAM, &previousProgram);
    glGetIntegerv (GL_ARRAY_BUFFER_BINDING, &previousBuffer);

    copy->program.use();
    copy->program.setUniform ("source", 0);
    copy->program.setUniform ("clip", (float) clip.getX() * sx - 1.0f, (float) clip.getY() * sy + 1.0f, (float) clip.getWidth() * sx, (float) clip.getHeight() * sy);
    copy->program.setUniform ("anchor", (float) anchor.getX() * sx - 1.0f, (float) top * sy + 1.0f, (float) anchor.getWidth() * sx, (float) rows * sy);

    static constexpr GLfloat corners[] { 0, 0, 1, 0, 0, 1, 1, 1 };
    const auto corner = (GLuint) glGetAttribLocation (copy->program.getProgramID(), "corner");
    GLuint buffer = 0;
    glGenBuffers (1, &buffer);
    glBindBuffer (GL_ARRAY_BUFFER, buffer);
    glBufferData (GL_ARRAY_BUFFER, sizeof (corners), corners, GL_STATIC_DRAW);
    glVertexAttribPointer (corner, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray (corner);
    glDrawArrays (GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray (corner);
    glBindBuffer (GL_ARRAY_BUFFER, (GLuint) previousBuffer);
    glDeleteBuffers (1, &buffer);
    glUseProgram ((GLuint) previousProgram);

    if (depthTest)
        glEnable (GL_DEPTH_TEST);
}

} // namespace juce
