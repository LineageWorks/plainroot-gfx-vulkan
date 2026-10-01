#version 450

layout(push_constant) uniform Solid {
  vec4 rectangle;
  vec4 color;
  vec4 radius;
} solid;

layout(location = 0) in vec2 local_coordinate;

layout(location = 0) out vec4 color;

void main() {
  float corner = min(solid.radius.x, solid.radius.y);
  if (corner > 0.0) {
    vec2 q = abs(local_coordinate - vec2(0.5)) - vec2(0.5 - corner);
    float distance = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - corner;
    if (distance > 0.0) discard;
  }
  color = solid.color;
}
