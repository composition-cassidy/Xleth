#version 440
layout(location = 0) out vec2 uv;
layout(std140, binding = 0) uniform Block { mat4 clip; };
void main()
{
    // One triangle that covers the whole target. uv (0,0) is the first row in shared memory, the top of the picture.
    uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = clip * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}
