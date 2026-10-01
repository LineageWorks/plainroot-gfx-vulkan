#version 450

layout(set = 0, binding = 0) uniform sampler2D wallpaper_texture;
layout(push_constant) uniform Scene {
  vec4 parameters;
} scene;
layout(location = 0) in vec2 texture_coordinate;
layout(location = 0) out vec4 color;

void main() {
  vec2 coordinate = vec2(0.5) + (texture_coordinate - vec2(0.5)) * scene.parameters.xy;
  vec4 sampled = texture(wallpaper_texture, coordinate);
  color = vec4(sampled.rgb * scene.parameters.z, sampled.a);
}
