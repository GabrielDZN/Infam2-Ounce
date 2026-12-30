#version 450
layout(set = 0, binding = 1, std140) uniform FP { vec4 adjustment; } fp;
layout(location = 0) flat in vec4 mark;
layout(location = 0) out vec4 result;
void main() { result = mark + fp.adjustment; }
