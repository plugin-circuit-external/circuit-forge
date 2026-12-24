/*
    juce_webclap: what plugins expect of OpenGL and WebGL 2 does differently. These replace Emscripten's functions of the
    same name in the whole editor, whether they are called through JUCE, its extension functions or directly.

    Included by juce_opengl_wclap.cpp.
*/

#include "glsl.h"

extern "C"
{
void emscripten_glShaderSource (GLuint, GLsizei, const GLchar* const*, const GLint*);
void emscripten_glCompileShader (GLuint);
void emscripten_glLinkProgram (GLuint);
void emscripten_glEnable (GLenum);
void emscripten_glDisable (GLenum);
void emscripten_glHint (GLenum, GLenum);
void emscripten_glBindTexture (GLenum, GLuint);
void emscripten_glTexImage2D (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
void emscripten_glTexSubImage2D (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
void emscripten_glReadPixels (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
void glGetBufferSubData (GLenum target, GLintptr offset, GLsizeiptr size, void* data); // Emscripten, WebGL 2
}

//==============================================================================
// Shaders: translated, and errors go to the console, also those a release build of the plugin would not report

extern "C" void glShaderSource (GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths)
{
    std::string source;

    for (GLsizei i = 0; i < count; ++i)
    {
        if (lengths != nullptr && lengths[i] >= 0)
            source.append (strings[i], (size_t) lengths[i]);
        else
            source += strings[i];
    }

    GLint type = 0;
    ::glGetShaderiv (shader, juce::gl::GL_SHADER_TYPE, &type);

    const auto translated = juce_webclap_gl::toGlslEs3 (source, (GLenum) type == juce::gl::GL_FRAGMENT_SHADER);
    const auto* text = translated.c_str();
    emscripten_glShaderSource (shader, 1, &text, nullptr);
}

extern "C" void glCompileShader (GLuint shader)
{
    emscripten_glCompileShader (shader);
    GLint ok = 0;
    ::glGetShaderiv (shader, juce::gl::GL_COMPILE_STATUS, &ok);

    if (ok == 0)
    {
        std::vector<GLchar> log (4096);
        ::glGetShaderInfoLog (shader, (GLsizei) log.size(), nullptr, log.data());
        std::cerr << "[webclap-ui] a shader did not compile: " << log.data() << std::endl;
    }
}

extern "C" void glLinkProgram (GLuint program)
{
    emscripten_glLinkProgram (program);
    GLint ok = 0;
    ::glGetProgramiv (program, juce::gl::GL_LINK_STATUS, &ok);

    if (ok == 0)
    {
        std::vector<GLchar> log (4096);
        ::glGetProgramInfoLog (program, (GLsizei) log.size(), nullptr, log.data());
        std::cerr << "[webclap-ui] a shader program did not link: " << log.data() << std::endl;
    }
}

//==============================================================================
// Desktop capabilities (GL_LINE_SMOOTH, GL_MULTISAMPLE, GL_TEXTURE_2D, ...) are unknown to WebGL: no error, no effect

static bool isWebGLCapability (GLenum capability)
{
    using namespace juce::gl;

    switch (capability)
    {
        case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_DITHER: case GL_POLYGON_OFFSET_FILL:
        case GL_SAMPLE_ALPHA_TO_COVERAGE: case GL_SAMPLE_COVERAGE: case GL_SCISSOR_TEST: case GL_STENCIL_TEST:
        case GL_RASTERIZER_DISCARD:
            return true;
        default:
            return false;
    }
}

extern "C" void glEnable (GLenum capability)  { if (isWebGLCapability (capability)) emscripten_glEnable (capability); }
extern "C" void glDisable (GLenum capability) { if (isWebGLCapability (capability)) emscripten_glDisable (capability); }

extern "C" void glHint (GLenum target, GLenum mode)
{
    if (target == juce::gl::GL_GENERATE_MIPMAP_HINT || target == juce::gl::GL_FRAGMENT_SHADER_DERIVATIVE_HINT)
        emscripten_glHint (target, mode);
}

//==============================================================================
// On the desktop texture 0 is a texture (without a picture): setting its parameters or drawing with it is no error. In
// WebGL it is none, so every context gets a real one to stand in for it.

static std::map<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE, GLuint> defaultTextures;

extern "C" void glBindTexture (GLenum target, GLuint texture)
{
    if (texture == 0 && target == juce::gl::GL_TEXTURE_2D)
    {
        auto& standIn = defaultTextures[emscripten_webgl_get_current_context()];

        if (standIn == 0)
            ::glGenTextures (1, &standIn);

        texture = standIn;
    }

    emscripten_glBindTexture (target, texture);
}

//==============================================================================
// Pixels: JUCE's are BGRA in memory, WebGL takes only RGBA

static void swapRedAndBlue (const void* source, void* destination, size_t numPixels)
{
    const auto* s = static_cast<const unsigned char*> (source);
    auto* d = static_cast<unsigned char*> (destination);

    for (size_t i = 0; i < numPixels; ++i, s += 4, d += 4)
    {
        const auto first = s[0];
        d[0] = s[2]; d[1] = s[1]; d[2] = first; d[3] = s[3];
    }
}

static std::vector<unsigned char> toRGBA (const void* pixels, GLsizei w, GLsizei h)
{
    std::vector<unsigned char> rgba ((size_t) w * (size_t) h * 4);
    swapRedAndBlue (pixels, rgba.data(), (size_t) w * (size_t) h);
    return rgba;
}

extern "C" void glTexImage2D (GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void* pixels)
{
    if (format != juce::gl::GL_BGRA_EXT)
        return emscripten_glTexImage2D (target, level, internal, w, h, border, format, type, pixels);

    const auto rgba = pixels != nullptr ? toRGBA (pixels, w, h) : std::vector<unsigned char>();
    emscripten_glTexImage2D (target, level, juce::gl::GL_RGBA, w, h, border, juce::gl::GL_RGBA, type, pixels != nullptr ? rgba.data() : nullptr);
}

extern "C" void glTexSubImage2D (GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* pixels)
{
    if (format != juce::gl::GL_BGRA_EXT)
        return emscripten_glTexSubImage2D (target, level, x, y, w, h, format, type, pixels);

    emscripten_glTexSubImage2D (target, level, x, y, w, h, juce::gl::GL_RGBA, type, toRGBA (pixels, w, h).data());
}

extern "C" void glReadPixels (GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* pixels)
{
    const auto isBGRA = format == juce::gl::GL_BGRA_EXT;
    emscripten_glReadPixels (x, y, w, h, isBGRA ? juce::gl::GL_RGBA : format, type, pixels);

    if (isBGRA)
        swapRedAndBlue (pixels, pixels, (size_t) w * (size_t) h);
}

//==============================================================================
// WebGL can't map a buffer. Reading (transform feedback results) and writing work through a copy; writes land on unmap.
namespace
{
struct MappedBuffer
{
    std::vector<unsigned char> bytes;
    GLintptr offset = 0;
    GLbitfield access = 0;
};

std::map<GLenum, MappedBuffer> mappedBuffers;
}

extern "C" void* glMapBufferRange (GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    auto& mapped = mappedBuffers[target];
    mapped.bytes.resize ((size_t) length);
    mapped.offset = offset;
    mapped.access = access;

    if ((access & juce::gl::GL_MAP_READ_BIT) != 0)
        glGetBufferSubData (target, offset, length, mapped.bytes.data());

    return mapped.bytes.data();
}

extern "C" GLboolean glUnmapBuffer (GLenum target)
{
    const auto& mapped = mappedBuffers[target];

    if ((mapped.access & juce::gl::GL_MAP_WRITE_BIT) != 0)
        ::glBufferSubData (target, mapped.offset, (GLsizeiptr) mapped.bytes.size(), mapped.bytes.data());

    return juce::gl::GL_TRUE;
}
