#version 440

layout( location = 0 ) in vec4 tint;
layout( location = 1 ) noperspective in vec2 dash;
layout( location = 0 ) out vec4 pixel;

void main()
{
    if ( dash.x >= 0.0 && fract( dash.x ) >= dash.y )
        discard;

    pixel = tint;
}
