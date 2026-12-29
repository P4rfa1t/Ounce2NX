#version 460

void main()
{
    uint corner = uint(gl_VertexID) % 3u;
    vec2 p = vec2(float(corner & 2u), float((corner << 1u) & 2u));
    gl_Position = vec4(fma(p, vec2(2.0, -2.0), vec2(-1.0, 1.0)), 0.0, 1.0);
}
