#version 460 core

// Test shader: the debug block is removed in release archives
out vec4 color;

// @debug_begin
uniform float debug_value;
// @debug_end

void main()
{
    color = vec4(1.0, 0.5, 0.25, 1.0);

    // @debug_begin
    color.r = debug_value;
    // @debug_end
}
