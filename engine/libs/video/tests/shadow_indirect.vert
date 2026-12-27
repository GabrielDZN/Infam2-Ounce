#version 450
layout(set = 0, binding = 0, std140) uniform VP { vec4 c[512]; vec4 scale; vec4 offset; } vp;
layout(location = 0) in vec4 vertex;
layout(location = 0) flat out vec4 mark;
void main()
{
    vec2 p = (vertex.xy * vp.c[19].xy + vp.c[256].xy) * vp.scale.xy + vp.offset.xy;
    gl_Position = vec4(p, vp.c[259].x + vertex.w, 1);
    mark = vec4(vp.c[257].xy, vp.c[258].x + vertex.z, 1);
}
