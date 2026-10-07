#version 450

layout(push_constant) uniform Solid {
  vec4 rectangle;
  vec2 radius;
  vec2 modes;
  vec4 points;
  vec4 stop_positions;
  vec4 stop_colors[4];
} solid;

layout(location = 0) out vec2 local_coordinate;

void main() {
  const vec2 positions[6] = vec2[](
      vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
      vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
  vec2 position = solid.rectangle.xy + positions[gl_VertexIndex] *
                  solid.rectangle.zw;
  local_coordinate = positions[gl_VertexIndex];
  gl_Position = vec4(position, 0.0, 1.0);
}
