#version 450

layout(push_constant) uniform Solid {
  vec4 rectangle;
  vec4 color;
  vec4 radius;
} solid;

layout(location = 0) in vec2 local_coordinate;

layout(location = 0) out vec4 color;

void main() {
  vec2 radius = solid.radius.xy;
  if (radius.x > 0.0 && radius.y > 0.0) {
    vec2 corner_offset =
        abs(local_coordinate - vec2(0.5)) - (vec2(0.5) - radius);
    if (corner_offset.x > 0.0 && corner_offset.y > 0.0) {
      vec2 normalized_offset = corner_offset / radius;
      if (dot(normalized_offset, normalized_offset) > 1.0) discard;
    }
  }
  color = solid.color;
}
