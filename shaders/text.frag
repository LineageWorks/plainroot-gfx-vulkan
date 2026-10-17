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
  if (text.sample_rgb > 1.5) {
    // Offscreen layers are stored premultiplied by the ordinary source-over
    // blending used while drawing their contents. The text pipeline also uses
    // source-alpha blending, so restore straight RGB here and apply group
    // opacity once to the layer alpha.
    vec3 straight_rgb = sample_color.a > 0.00001
                            ? sample_color.rgb / sample_color.a
                            : vec3(0.0);
    color = vec4(straight_rgb, text.color.a * sample_color.a);
  } else {
    color = vec4(text.color.rgb *
                     (text.sample_rgb > 0.0 ? sample_color.rgb : vec3(1.0)),
                 text.color.a * sample_color.a);
  }
}
