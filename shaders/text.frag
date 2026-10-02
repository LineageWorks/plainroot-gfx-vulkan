#version 450

layout(set = 0, binding = 0) uniform sampler2D text_atlas;
layout(push_constant) uniform Text {
  vec4 rectangle;
  vec4 uv;
  vec4 color;
  float sample_rgb;
} text;
layout(location = 0) in vec2 texture_coordinate;
layout(location = 0) out vec4 color;

void main() {
  vec4 sample_color = texture(text_atlas, texture_coordinate);
  color = vec4(text.color.rgb * (text.sample_rgb > 0.0 ? sample_color.rgb : vec3(1.0)),
               text.color.a * sample_color.a);
}
