#version 460
layout(location=0) out vec3 tint;
// Procedural blocks recede into the distance. Back rows are drawn first.
void main() {
    int index = gl_VertexID % 18435;
    int phase = gl_VertexID / 18435;
    int corner = index % 6;
    float u = (corner == 1 || corner == 2 || corner == 4) ? 1.0 : 0.0;
    float v = (corner == 2 || corner == 4 || corner == 5) ? 1.0 : 0.0;
    int block = index / 18;
    int face = (index / 6) % 3;
    float z = 36.0 - float(block / 32) + float(phase % 64) / 64.0;
    float h = 0.4 + float((block * 13 + block / 7) % 19) * 0.12;
    vec3 p = vec3(float(block % 32) - 16.0, -3.0, z);
    p += face == 0 ? vec3(u * 0.78, v * h, 0.0) :
         face == 1 ? vec3(u * 0.78, h, v * 0.78) : vec3(0.78, v * h, u * 0.78);
    gl_Position = vec4(1.6 * p.x, 1.6 * p.y + 0.48 * p.z, p.z - 1.0, p.z);
    tint = vec3(0.18 + h * 0.15, 0.4 + 0.2 * float(face), 0.95) * (1.0 - z / 64.0);
    // The final triangle covers the centre pixel with a known colour.
    if (index >= 18432) {
        gl_Position = vec4((u * 2.0 - 1.0) * 0.18 - v * 0.18, (v * 2.0 - 1.0) * 0.18, 0.5, 1.0);
        tint = vec3(0.0, 1.0, 0.0);
    }
}
