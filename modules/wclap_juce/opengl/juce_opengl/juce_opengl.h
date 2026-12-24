/*
    juce_opengl for the web: the module's own headers, on OpenGL ES 3 (WebGL 2). circuit_forge_opengl() puts this folder in
    front of JUCE's modules, so <juce_opengl/juce_opengl.h> finds this file and the includes below find JUCE's.
*/

#pragma once
#define JUCE_OPENGL_H_INCLUDED

#include <juce_core/system/juce_TargetPlatform.h>

#undef JUCE_OPENGL
#define JUCE_OPENGL 1
#undef JUCE_OPENGL_ES
#define JUCE_OPENGL_ES 1

#include <juce_opengl/opengl/juce_gles2.h>

// Names of desktop OpenGL that ES headers lack. The capabilities and hints have no effect (native/opengl_compat.cpp).
namespace juce::gl
{
constexpr GLenum GL_POINT_SMOOTH = 0x0B10, GL_LINE_SMOOTH = 0x0B20, GL_LINE_SMOOTH_HINT = 0x0C52, GL_POLYGON_SMOOTH = 0x0B41,
                 GL_POLYGON_SMOOTH_HINT = 0x0C53, GL_MULTISAMPLE = 0x809D, GL_PROGRAM_POINT_SIZE = 0x8642,
                 GL_FRAMEBUFFER_SRGB = 0x8DB9, GL_BGRA = 0x80E1;

inline void glClearDepth (double depth)            { glClearDepthf ((GLfloat) depth); }
inline void glDepthRange (double near_, double far_) { glDepthRangef ((GLfloat) near_, (GLfloat) far_); }
}

#include <juce_gui_extra/juce_gui_extra.h>

#define JUCE_MEDIUMP "mediump"
#define JUCE_HIGHP   "highp"
#define JUCE_LOWP    "lowp"

namespace juce
{
class OpenGLTexture;
class OpenGLFrameBuffer;
class OpenGLShaderProgram;
}

#include <juce_opengl/geometry/juce_Vector3D.h>
#include <juce_opengl/geometry/juce_Matrix3D.h>
#include <juce_opengl/geometry/juce_Quaternion.h>
#include <juce_opengl/geometry/juce_Draggable3DOrientation.h>
#include <juce_opengl/opengl/juce_OpenGLHelpers.h>
#include <juce_opengl/opengl/juce_OpenGLPixelFormat.h>
#include <juce_opengl/native/juce_OpenGLExtensions.h>
#include <juce_opengl/opengl/juce_OpenGLRenderer.h>
#include <juce_opengl/opengl/juce_OpenGLContext.h>
#include <juce_opengl/opengl/juce_OpenGLFrameBuffer.h>
#include <juce_opengl/opengl/juce_OpenGLGraphicsContext.h>
#include <juce_opengl/opengl/juce_OpenGLImage.h>
#include <juce_opengl/opengl/juce_OpenGLShaderProgram.h>
#include <juce_opengl/opengl/juce_OpenGLTexture.h>
#include <juce_opengl/utils/juce_OpenGLAppComponent.h>
