/*
    juce_webclap: GLSL as plugins write it, to GLSL ES 3.00 as WebGL 2 takes it.

    Handled: any or no #version, the GLSL 1.x names (attribute, varying, texture2D, gl_FragColor, gl_FragData, ...),
    missing default precisions, desktop extensions. Line numbers in error messages stay those of the source.
    Not handled, because it needs the types of expressions: desktop GLSL converts int to float by itself ("float x = 1;",
    "2 * x"), ES does not. Such a shader fails to compile and says where. No geometry, tessellation or compute shaders.
*/

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <string>

namespace juce_webclap_gl
{
inline std::string toGlslEs3 (const std::string& source, bool isFragment)
{
    static const std::map<std::string, std::string> functions {
        { "texture2D", "texture" }, { "texture2DProj", "textureProj" }, { "texture2DLod", "textureLod" },
        { "texture2DLodEXT", "textureLod" }, { "texture2DProjLod", "textureProjLod" }, { "texture3D", "texture" },
        { "textureCube", "texture" }, { "textureCubeLod", "textureLod" }, { "gl_FragDepthEXT", "gl_FragDepth" }
    };

    std::string body, extensions;
    int numFragData = 0;
    bool usesFragColor = false, onlySpaceInLine = true;

    const auto isWord = [] (char c) { return std::isalnum ((unsigned char) c) != 0 || c == '_'; };

    for (size_t i = 0; i < source.size();)
    {
        const char c = source[i];

        if (c == '/' && i + 1 < source.size() && (source[i + 1] == '/' || source[i + 1] == '*'))
        {
            const auto isLine = source[i + 1] == '/';
            auto end = source.find (isLine ? "\n" : "*/", i + 2);
            end = end == std::string::npos ? source.size() : end + (isLine ? 0 : 2);
            body.append (source, i, end - i);
            i = end;
            continue;
        }

        if (c == '#' && onlySpaceInLine)
        {
            const auto end = std::min (source.find ('\n', i), source.size());
            const auto line = source.substr (i, end - i);
            const auto start = line.find_first_not_of (" \t", 1);
            const auto directive = start == std::string::npos ? std::string() : line.substr (start);

            if (directive.rfind ("version", 0) == 0 || directive.rfind ("extension", 0) == 0)
            {
                // Both must come first. Of the extensions, desktop ones and those that ES 3.00 has built in would be errors.
                if (directive[0] == 'e' && line.find ("GL_ARB_") == std::string::npos
                    && line.find ("GL_OES_standard_derivatives") == std::string::npos
                    && line.find ("GL_EXT_shader_texture_lod") == std::string::npos
                    && line.find ("GL_EXT_frag_depth") == std::string::npos
                    && line.find ("GL_EXT_draw_buffers") == std::string::npos
                    && line.find ("GL_EXT_gpu_shader4") == std::string::npos)
                    extensions += line + "\n";

                i = end;
                continue;
            }
        }

        if (std::isdigit ((unsigned char) c) != 0)
        {
            // A number with its suffix, which is no word
            const auto start = i;
            while (i < source.size() && (isWord (source[i]) || source[i] == '.'))
                ++i;
            body.append (source, start, i - start);
            onlySpaceInLine = false;
            continue;
        }

        if (isWord (c))
        {
            const auto start = i;
            while (i < source.size() && isWord (source[i]))
                ++i;

            auto word = source.substr (start, i - start);
            const auto previous = body.find_last_not_of (" \t\r\n");
            const auto isMember = previous != std::string::npos && body[previous] == '.';
            const auto next = source.find_first_not_of (" \t\r\n", i);
            const auto isCall = next != std::string::npos && source[next] == '(';

            if (isMember)
                ;
            else if (word == "attribute")
                word = "in";
            else if (word == "varying")
                word = isFragment ? "in" : "out";
            else if (word == "gl_FragColor")
            {
                word = "webclap_FragColor";
                usesFragColor = true;
            }
            else if (word == "gl_FragData")
            {
                word = "webclap_FragData";
                const auto index = next != std::string::npos && source[next] == '[' ? std::atoi (source.c_str() + next + 1) : 0;
                numFragData = std::max (numFragData, index + 1);
            }
            else if (const auto f = functions.find (word); f != functions.end() && (isCall || word.rfind ("gl_", 0) == 0))
                word = f->second;

            body += word;
            onlySpaceInLine = false;
            continue;
        }

        if (c == '\n')
            onlySpaceInLine = true;
        else if (c != ' ' && c != '\t' && c != '\r')
            onlySpaceInLine = false;

        body += c;
        ++i;
    }

    // The same default as in the vertex shader, so that a uniform of both has one precision
    auto result = "#version 300 es\n" + extensions + "precision highp float;\nprecision highp int;\n";

    if (usesFragColor)
        result += "layout (location = 0) out highp vec4 webclap_FragColor;\n";
    else if (numFragData > 0)
        result += "layout (location = 0) out highp vec4 webclap_FragData[" + std::to_string (numFragData) + "];\n";

    return result + "#line 1\n" + body;
}
} // namespace juce_webclap_gl
