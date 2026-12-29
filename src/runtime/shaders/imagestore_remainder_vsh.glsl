#version 460

void main()
{
    uint vertex = uint(gl_VertexID);
    uint high, low;
    umulExtended(vertex, 0xaaaaaaabu, high, low);
    // Keep the signed product explicit to exercise multiply lowering.
    int corner = int(vertex) + int(high >> 1u) * -3;
    vec2 p = vec2(float(corner & 2), float((corner << 1) & 2));
    gl_Position = vec4(fma(p, vec2(2.0, -2.0), vec2(-1.0, 1.0)), 0.0, 1.0);
}
