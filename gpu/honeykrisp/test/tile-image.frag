// SPDX-License-Identifier: GPL-2.0-only
#version 450
#extension GL_EXT_shader_tile_image : require
precision highp float;
layout(location = 0) tileImageEXT attachmentEXT c;
layout(location = 0) out vec4 o;
#ifdef SAMPLES
void main() { o = colorAttachmentReadEXT(c, gl_SampleID) * 0.5 + vec4(0.125); }
#else
void main() { o = colorAttachmentReadEXT(c) * 0.5 + vec4(0.125); }
#endif
