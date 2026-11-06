#version 450

// Full-screen triangle indexed by gl_VertexIndex, no vertex buffer needed.
// The triangle overshoots the [-1, 1] clip square and gets clipped to it.

const vec2 positions[3] = vec2[](
    vec2(-1.0, -1.0),
    vec2( 3.0, -1.0),
    vec2(-1.0,  3.0)
);

void main()
{
    gl_Position = vec4(positions[gl_VertexIndex], 0.0, 1.0);
}
