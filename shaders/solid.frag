#version 450

layout(push_constant) uniform Solid {
  vec4 rectangle;
  vec2 radius;
  vec2 modes;
  vec4 points;
  vec4 stop_positions;
  vec4 stop_colors[4];
} solid;

layout(location = 0) in vec2 local_coordinate;

layout(location = 0) out vec4 color;

void main() {
  vec2 radius = solid.radius.xy;
  if (solid.modes.x > 0.5 && solid.modes.x < 1.5) {
    vec2 centered = (local_coordinate - vec2(0.5)) * 2.0;
    if (dot(centered, centered) > 1.0) discard;
  } else if (radius.x > 0.0 && radius.y > 0.0) {
    vec2 corner_offset =
        abs(local_coordinate - vec2(0.5)) - (vec2(0.5) - radius);
    if (corner_offset.x > 0.0 && corner_offset.y > 0.0) {
      vec2 normalized_offset = corner_offset / radius;
      if (dot(normalized_offset, normalized_offset) > 1.0) discard;
    }
  }
  if (solid.modes.y < 0.5) {
    color = solid.stop_colors[0];
    return;
  }
  float position = 0.0;
  if (solid.modes.y < 1.5) {
    vec2 start = solid.points.xy;
    vec2 direction = solid.points.zw - start;
    position = dot(local_coordinate - start, direction) /
               max(dot(direction, direction), 0.000001);
  } else {
    vec2 center = solid.points.xy;
    float radius = length(solid.points.zw - center);
    position = length(local_coordinate - center) / max(radius, 0.000001);
  }
  if (position <= solid.stop_positions.x) {
    color = solid.stop_colors[0];
    return;
  }
  for (int index = 1; index < 4; ++index) {
    float stop = solid.stop_positions[index];
    if (position <= stop) {
      float previous_stop = solid.stop_positions[index - 1];
      float amount = (position - previous_stop) /
                     max(stop - previous_stop, 0.000001);
      color = mix(solid.stop_colors[index - 1], solid.stop_colors[index],
                  clamp(amount, 0.0, 1.0));
      return;
    }
  }
  color = solid.stop_colors[3];
}
