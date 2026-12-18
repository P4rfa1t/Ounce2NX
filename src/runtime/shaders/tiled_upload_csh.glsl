#version 460

// Each invocation exchanges one 32-bit word in the middle two sectors of
// a 128-byte group. A workgroup handles one group. The bound range contains
// whole groups and the two sectors are disjoint from every other invocation.
layout(local_size_x = 8) in;
layout(std430, binding = 0) buffer Storage {
    uint words[];
};

void main()
{
    uint i = 32u * gl_WorkGroupID.x + gl_LocalInvocationID.x;
    uint a = words[i + 8u];
    words[i + 8u] = words[i + 16u];
    words[i + 16u] = a;
}
