#version 440

layout( location = 0 ) in vec3 position;
layout( location = 1 ) in vec2 coordinates;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
    vec4 grid;
};

layout( location = 0 ) out vec2 localPosition;

void main()
{
    localPosition = coordinates;
    gl_Position = projectionView * vec4( position, 1.0 );
}
