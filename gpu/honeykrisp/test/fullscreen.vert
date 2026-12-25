// SPDX-License-Identifier: GPL-2.0-only
#version 450
void main() { gl_Position = vec4(float(gl_VertexIndex & 1) * 4.0 - 1.0, float(gl_VertexIndex >> 1) * 4.0 - 1.0, 0, 1); }
