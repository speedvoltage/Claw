#version 440

invariant gl_Position;

layout( location = 0 ) in vec3 position;
layout( location = 1 ) in vec2 coordinates;
layout( location = 2 ) in vec4 color;
layout( location = 3 ) in float alphaTest;
layout( location = 4 ) in float selected;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
};

layout( location = 0 ) out vec2 uv;
layout( location = 1 ) out vec4 tint;
layout( location = 2 ) flat out float cutout;
layout( location = 3 ) flat out float selection;

void main()
{
    gl_Position = projectionView * vec4( position, 1.0 );
    uv = coordinates;
    tint = color;
    cutout = alphaTest;
    selection = selected;
}
