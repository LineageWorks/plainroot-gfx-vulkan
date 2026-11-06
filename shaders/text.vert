#version 450

layout(push_constant) uniform Text {
  vec4 rectangle;
  vec4 uv;
  vec4 color;
  float sample_rgb;
  vec4 transform_x;
  vec2 transform_y;
} text;

layout(location = 0) out vec2 texture_coordinate;

void main() {
  const vec2 positions[6] = vec2[](
      vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
      vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
  const vec2 coordinates[6] = vec2[](
      vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
      vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
  vec2 position = text.rectangle.xy + positions[gl_VertexIndex] *
                  text.rectangle.zw;
  position = vec2(
      dot(position, text.transform_x.xy) + text.transform_x.z,
      dot(position, vec2(text.transform_x.w, text.transform_y.x)) +
          text.transform_y.y);
  texture_coordinate = text.uv.xy + coordinates[gl_VertexIndex] *
                       (text.uv.zw - text.uv.xy);
  gl_Position = vec4(position, 0.0, 1.0);
}
