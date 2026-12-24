// juce_opengl on WebGL 2. Compile this instead of juce_opengl/juce_opengl.cpp: JUCE's sources for shaders, textures and
// framebuffers, with native/opengl.cpp in place of the platform's context and render thread.

#define JUCE_CORE_INCLUDE_NATIVE_HEADERS 1
#define JUCE_GRAPHICS_INCLUDE_RENDERING_HELPERS 1
#include <juce_opengl/juce_opengl.h>

#include <emscripten.h>
#include <emscripten/html5_webgl.h>

#include <chrono>
#include <map>

#define JUCE_STATIC_LINK_GL_ES_VERSION_2_0 1
#define JUCE_STATIC_LINK_GL_ES_VERSION_3_0 1
#include <juce_opengl/opengl/juce_gles2.cpp>
#include "native/opengl_compat.cpp"

namespace juce
{
using namespace ::juce::gl;

void OpenGLExtensionFunctions::initialise() {}

#define X(name) decltype (::juce::gl::name)& OpenGLExtensionFunctions::name = ::juce::gl::name;
JUCE_GL_BASE_FUNCTIONS
JUCE_GL_EXTENSION_FUNCTIONS
JUCE_GL_VERTEXBUFFER_FUNCTIONS
#undef X

#define JUCE_CHECK_OPENGL_ERROR ;

static void clearGLError() noexcept {}

struct OpenGLTargetSaver
{
    OpenGLTargetSaver() noexcept : framebuffer (OpenGLFrameBuffer::getCurrentFrameBufferTarget()) { glGetIntegerv (GL_VIEWPORT, viewport); }

    ~OpenGLTargetSaver() noexcept
    {
        glBindFramebuffer (GL_FRAMEBUFFER, framebuffer);
        glViewport (viewport[0], viewport[1], viewport[2], viewport[3]);
    }

    JUCE_DECLARE_NON_COPYABLE (OpenGLTargetSaver)
    JUCE_DECLARE_NON_MOVEABLE (OpenGLTargetSaver)

private:
    GLuint framebuffer;
    GLint viewport[4];
};

// For JUCE's textures: ES 3.0 can't tell a texture's size
namespace webgl
{
static GLint allocatedWidth = 0, allocatedHeight = 0;

static void texImage2D (GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum f, GLenum type, const void* pixels)
{
    // JUCE takes any error found after this call as "no texture of that size" and uses the next power of two,
    // also one that an earlier call of the plugin left behind
    while (glGetError() != GL_NO_ERROR) {}

    allocatedWidth = w;
    allocatedHeight = h;
    glTexImage2D (target, level, internal, w, h, border, f, type, pixels);
}

static void getTexLevelParameteriv (GLenum, GLint, GLenum name, GLint* value)
{
    *value = name == GL_TEXTURE_WIDTH ? allocatedWidth : allocatedHeight; // asked right after texImage2D
}
} // namespace webgl
} // namespace juce

#define glTexImage2D             webgl::texImage2D
#define glGetTexLevelParameteriv webgl::getTexLevelParameteriv
#include <juce_opengl/opengl/juce_OpenGLFrameBuffer.cpp>
#include <juce_opengl/opengl/juce_OpenGLGraphicsContext.cpp>
#define dlopen(...) nullptr // everything WebGL has is linked statically
#define dlsym(...)  nullptr
#include <juce_opengl/opengl/juce_OpenGLHelpers.cpp>
#undef dlopen
#undef dlsym
#include <juce_opengl/opengl/juce_OpenGLImage.cpp>
#include <juce_opengl/opengl/juce_OpenGLPixelFormat.cpp>
#include <juce_opengl/opengl/juce_OpenGLShaderProgram.cpp>
#include <juce_opengl/opengl/juce_OpenGLTexture.cpp>
#undef glTexImage2D
#undef glGetTexLevelParameteriv

#include "native/opengl.cpp"

#include <juce_opengl/utils/juce_OpenGLAppComponent.cpp>
