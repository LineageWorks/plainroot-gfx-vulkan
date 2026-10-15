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
  if (solid.modes.x > 2.5) {
    color = solid.stop_colors[0];
    return;
  }

  if (solid.modes.x > 1.5 && solid.modes.x < 2.5) {
    const float kTau = 6.28318530718;
    vec2 centered = (local_coordinate - vec2(0.5)) * 2.0;
    float half_stroke = solid.radius.x;
    if (half_stroke <= 0.0) discard;
    float center_radius = 1.0 - half_stroke;
    float radial_error = abs(length(centered) - center_radius) - half_stroke;
    float aa = max(fwidth(radial_error), 0.001);
    float coverage = 1.0 - smoothstep(-aa, aa, radial_error);

    float start_turn = solid.points.x;
    float sweep_turn = solid.points.y;
    if (sweep_turn <= 0.0) discard;
    if (sweep_turn < 1.0) {
      float angle_turn = atan(centered.y, centered.x) / kTau;
      float relative_turn = fract(angle_turn - start_turn);
      if (relative_turn > sweep_turn) {
        float end_turn = start_turn + sweep_turn;
        vec2 start_cap = center_radius *
                         vec2(cos(start_turn * kTau), sin(start_turn * kTau));
        vec2 end_cap = center_radius *
                       vec2(cos(end_turn * kTau), sin(end_turn * kTau));
        float cap_error = min(length(centered - start_cap),
                              length(centered - end_cap)) - half_stroke;
        coverage = 1.0 - smoothstep(-aa, aa, cap_error);
      }
    }
    color = solid.stop_colors[0];
    color.a *= coverage;
    return;
  }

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
