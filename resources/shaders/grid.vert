#version 440

layout( location = 0 ) in vec3 position;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
    vec4 grid;
    vec4 style;
    vec4 gridTransform;
};

void main()
{
    gl_Position = projectionView * vec4( position, 1.0 );
}
