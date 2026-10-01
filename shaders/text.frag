#version 450

layout(set = 0, binding = 0) uniform sampler2D text_atlas;
layout(push_constant) uniform Text {
  vec4 rectangle;
  vec4 uv;
  vec4 color;
} text;
layout(location = 0) in vec2 texture_coordinate;
layout(location = 0) out vec4 color;

void main() {
  color = vec4(text.color.rgb,
               text.color.a * texture(text_atlas, texture_coordinate).a);
}
