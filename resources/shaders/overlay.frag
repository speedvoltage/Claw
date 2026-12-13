#version 440

layout( location = 0 ) in vec3 tint;
layout( location = 1 ) noperspective in vec2 dash;
layout( location = 0 ) out vec4 pixel;

void main()
{
    if ( dash.x >= 0.0 && fract( dash.x ) >= dash.y )
        discard;

    pixel = vec4( tint, 1.0 );
}
