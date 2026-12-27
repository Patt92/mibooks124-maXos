#version 450
layout(location = 0) out vec4 color;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    color = vec4(uvec4(at & 255u, (at.x >> 8) << 4 | at.y >> 8, 255u)) / 255.0;
}
