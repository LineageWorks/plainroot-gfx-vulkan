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
  if (solid.modes.x > 2.5 && solid.modes.x < 3.5) {
    color = solid.stop_colors[0];
    return;
  }

  if (solid.modes.x > 3.5 && solid.modes.x < 4.5) {
    const float kTau = 6.28318530718;
    float aspect = solid.radius.y;
    float stroke_radius = solid.radius.x;
    float path_start = -aspect + stroke_radius;
    float path_end = aspect - stroke_radius;
    float path_span = path_end - path_start;
    if (aspect <= 0.0 || stroke_radius <= 0.0 || path_span <= 0.0)
      discard;

    vec2 point = (local_coordinate - vec2(0.5)) * vec2(2.0 * aspect, 2.0);
    float start_fraction = solid.points.w;
    float end_fraction = min(1.0, start_fraction + solid.modes.y);
    float start_x = mix(path_start, path_end, start_fraction);
    float end_x = mix(path_start, path_end, end_fraction);
    float amplitude = solid.points.x;
    float cycles = solid.points.y;
    float phase_turns = solid.points.z;
    float start_path_position = (start_x - path_start) / path_span;
    float end_path_position = (end_x - path_start) / path_span;
    float wave_start = amplitude *
        sin(kTau * (start_path_position * cycles + phase_turns));
    float wave_end = amplitude *
        sin(kTau * (end_path_position * cycles + phase_turns));
    float start_distance = length(point - vec2(start_x, wave_start));
    float end_distance = length(point - vec2(end_x, wave_end));
    float distance_to_cap = min(start_distance, end_distance) - stroke_radius;

    float distance_to_stroke = distance_to_cap;
    if (point.x >= start_x && point.x <= end_x) {
      float path_position = (point.x - path_start) / path_span;
      float angle = kTau * (path_position * cycles + phase_turns);
      float wave_y = amplitude * sin(angle);
      float slope = amplitude * kTau * cycles / path_span * cos(angle);
      float body_distance = abs(point.y - wave_y) /
                            sqrt(1.0 + slope * slope) - stroke_radius;
      distance_to_stroke = min(distance_to_cap, body_distance);
    }
    float aa = max(fwidth(distance_to_stroke), 0.001);
    float coverage = 1.0 - smoothstep(-aa, aa, distance_to_stroke);
    color = solid.stop_colors[0];
    color.a *= coverage;
    return;
  }

  if (solid.modes.x > 1.5 && solid.modes.x < 2.5) {
    const float kTau = 6.28318530718;
    vec2 centered = (local_coordinate - vec2(0.5)) * 2.0;
    float half_stroke = solid.radius.x;
    if (half_stroke <= 0.0) discard;
    float amplitude = solid.points.z;
    float cycles = solid.modes.y;
    float phase_turns = solid.points.w;
    float angle_turn = fract(atan(centered.y, centered.x) / kTau);
    float center_radius = 1.0 - half_stroke - amplitude;
    float radial_center = center_radius + amplitude *
        sin(kTau * (angle_turn * cycles + phase_turns));
    float radial_error = abs(length(centered) - radial_center) - half_stroke;
    float aa = max(fwidth(radial_error), 0.001);
    float coverage = 1.0 - smoothstep(-aa, aa, radial_error);

    float start_turn = solid.points.x;
    float sweep_turn = solid.points.y;
    if (sweep_turn <= 0.0) discard;
    if (sweep_turn < 1.0) {
      float relative_turn = fract(angle_turn - start_turn);
      if (relative_turn > sweep_turn) {
        float end_turn = start_turn + sweep_turn;
        float start_radius = center_radius + amplitude *
            sin(kTau * (start_turn * cycles + phase_turns));
        float end_radius = center_radius + amplitude *
            sin(kTau * (end_turn * cycles + phase_turns));
        vec2 start_cap = start_radius *
                         vec2(cos(start_turn * kTau), sin(start_turn * kTau));
        vec2 end_cap = end_radius *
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
