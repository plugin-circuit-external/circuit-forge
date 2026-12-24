// What UIs written for DGL's OpenGL 2 variant call themselves and GLES lacks. Included before every source of an editor.
#pragma once

// The color of the next Rectangle::draw(context), as in OpenGL 2. New code uses Color::setFor(context)
extern "C" void glColor4f(float red, float green, float blue, float alpha);
