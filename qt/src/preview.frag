#version 440
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(binding = 1) uniform sampler2D frame;
// The engine writes BGRA. Swapping here, as VideoPreview.jsx does, keeps the texture RGBA8, which every QRhi backend has.
void main() { color = vec4(texture(frame, uv).bgr, 1.0); }
