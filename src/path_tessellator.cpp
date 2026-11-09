#include "path_tessellator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace plainroot::graphics::detail {
namespace {

struct Point {
  double x = 0.0;
  double y = 0.0;
};

struct Contour {
  std::vector<Point> points;
  bool closed = false;
};

struct Edge {
  Point a;
  Point b;
  int winding = 0;
};

struct Crossing {
  double x_middle = 0.0;
  std::size_t edge = 0;
  int winding = 0;
};

constexpr std::size_t kMaximumFlattenedPoints = 2048;
constexpr std::size_t kMaximumRawScanEvents = 65536;
constexpr std::size_t kMaximumUniqueScanEvents = 4096;
constexpr std::size_t kMaximumScanWork = 4'000'000;
constexpr std::size_t kMaximumTriangles = 32768;
constexpr double kCurveTolerance = 0.2;
constexpr double kPi = 3.1415926535897932384626433832795;

double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }

Point subtract(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }

Point add(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }

Point multiply(Point a, double scale) { return {a.x * scale, a.y * scale}; }

double length(Point point) { return std::hypot(point.x, point.y); }

Point normalized(Point point) {
  const double magnitude = length(point);
  return magnitude > 0.0 ? multiply(point, 1.0 / magnitude) : Point{};
}

Point left_normal(Point direction) { return {-direction.y, direction.x}; }

double distance_to_line(Point point, Point a, Point b) {
  const Point chord = subtract(b, a);
  const double chord_length = length(chord);
  if (chord_length <= 1.0e-12) return length(subtract(point, a));
  return std::abs(cross(chord, subtract(point, a))) / chord_length;
}

bool append_point(Contour* contour, Point point, std::size_t* total,
                  std::string* error) {
  if (contour == nullptr || total == nullptr) return false;
  if (!contour->points.empty()) {
    const Point delta = subtract(point, contour->points.back());
    if (delta.x * delta.x + delta.y * delta.y <= 1.0e-18) return true;
  }
  if (*total >= kMaximumFlattenedPoints) {
    if (error != nullptr) *error = "flattened path exceeds the point limit";
    return false;
  }
  contour->points.push_back(point);
  ++*total;
  return true;
}

bool flatten_quadratic(Point start, Point control, Point end, unsigned depth,
                       Contour* contour, std::size_t* total,
                       std::string* error) {
  if (depth >= 10 ||
      distance_to_line(control, start, end) <= kCurveTolerance)
    return append_point(contour, end, total, error);
  const Point a = multiply(add(start, control), 0.5);
  const Point b = multiply(add(control, end), 0.5);
  const Point middle = multiply(add(a, b), 0.5);
  return flatten_quadratic(start, a, middle, depth + 1, contour, total, error) &&
         flatten_quadratic(middle, b, end, depth + 1, contour, total, error);
}

bool flatten_cubic(Point start, Point control1, Point control2, Point end,
                   unsigned depth, Contour* contour, std::size_t* total,
                   std::string* error) {
  const double flatness = std::max(distance_to_line(control1, start, end),
                                   distance_to_line(control2, start, end));
  if (depth >= 10 || flatness <= kCurveTolerance)
    return append_point(contour, end, total, error);
  const Point a = multiply(add(start, control1), 0.5);
  const Point b = multiply(add(control1, control2), 0.5);
  const Point c = multiply(add(control2, end), 0.5);
  const Point d = multiply(add(a, b), 0.5);
  const Point e = multiply(add(b, c), 0.5);
  const Point middle = multiply(add(d, e), 0.5);
  return flatten_cubic(start, a, d, middle, depth + 1, contour, total, error) &&
         flatten_cubic(middle, e, c, end, depth + 1, contour, total, error);
}

void finish_contour(std::vector<Contour>* contours, Contour* contour) {
  if (contours == nullptr || contour == nullptr || contour->points.empty()) return;
  contours->push_back(std::move(*contour));
  *contour = {};
}

bool flatten_path(const plainroot_render_command_v2& command,
                  std::vector<Contour>* contours, std::string* error) {
  if (contours == nullptr) return false;
  contours->clear();
  contours->reserve(command.base.bar_count);
  Contour current_contour;
  Point current{};
  Point subpath_start{};
  bool has_current = false;
  std::size_t total_points = 0;
  for (std::uint32_t index = 0; index < command.base.bar_count; ++index) {
    const auto offset = static_cast<std::size_t>(index) * 7;
    const auto verb = static_cast<std::uint32_t>(command.base.spectrum[offset]);
    const double* values = command.base.spectrum + offset + 1;
    if (verb == PLAINROOT_RENDER_PATH_MOVE_TO) {
      finish_contour(contours, &current_contour);
      current = subpath_start = {values[0], values[1]};
      has_current = true;
      if (!append_point(&current_contour, current, &total_points, error))
        return false;
    } else if (verb == PLAINROOT_RENDER_PATH_LINE_TO) {
      current = {values[0], values[1]};
      if (!append_point(&current_contour, current, &total_points, error))
        return false;
    } else if (verb == PLAINROOT_RENDER_PATH_QUADRATIC_TO) {
      const Point control{values[0], values[1]};
      const Point end{values[2], values[3]};
      if (!flatten_quadratic(current, control, end, 0, &current_contour,
                             &total_points, error))
        return false;
      current = end;
    } else if (verb == PLAINROOT_RENDER_PATH_CUBIC_TO) {
      const Point control1{values[0], values[1]};
      const Point control2{values[2], values[3]};
      const Point end{values[4], values[5]};
      if (!flatten_cubic(current, control1, control2, end, 0,
                         &current_contour, &total_points, error))
        return false;
      current = end;
    } else if (verb == PLAINROOT_RENDER_PATH_CLOSE) {
      current_contour.closed = true;
      current = subpath_start;
      finish_contour(contours, &current_contour);
      has_current = false;
    }
  }
  finish_contour(contours, &current_contour);
  if (!has_current && contours->empty()) {
    if (error != nullptr) *error = "path has no drawable contour";
    return false;
  }
  return true;
}

void append_edge(std::vector<Edge>* edges, Point a, Point b) {
  if (std::hypot(b.x - a.x, b.y - a.y) <= 1.0e-9) return;
  edges->push_back({a, b, b.y > a.y ? 1 : -1});
}

double edge_x(const Edge& edge, double y) {
  const double t = (y - edge.a.y) / (edge.b.y - edge.a.y);
  return edge.a.x + t * (edge.b.x - edge.a.x);
}

bool append_triangle(Point a, Point b, Point c, Point origin,
                     std::vector<PathVertex>* triangles,
                     std::string* error) {
  const double area = cross(subtract(b, a), subtract(c, a));
  if (!std::isfinite(area)) {
    if (error != nullptr) *error = "path tessellation produced non-finite geometry";
    return false;
  }
  if (std::abs(area) <= 1.0e-10) return true;
  if (triangles->size() / 3 >= kMaximumTriangles) {
    if (error != nullptr) *error = "path tessellation exceeds the triangle limit";
    return false;
  }
  const std::array<Point, 3> points{add(a, origin), add(b, origin), add(c, origin)};
  for (const auto point : points) {
    const float x = static_cast<float>(point.x);
    const float y = static_cast<float>(point.y);
    if (!std::isfinite(x) || !std::isfinite(y)) {
      if (error != nullptr) *error = "path tessellation exceeds coordinate limits";
      return false;
    }
    triangles->push_back({x, y});
  }
  return true;
}

bool add_trapezoid(const Edge& left, const Edge& right, double y0, double y1,
                   Point origin, std::vector<PathVertex>* triangles,
                   std::string* error) {
  const Point l0{edge_x(left, y0), y0};
  const Point r0{edge_x(right, y0), y0};
  const Point l1{edge_x(left, y1), y1};
  const Point r1{edge_x(right, y1), y1};
  return append_triangle(l0, r0, r1, origin, triangles, error) &&
         append_triangle(l0, r1, l1, origin, triangles, error);
}

bool bounds_are_separated(const Edge& first, const Edge& second) {
  const double first_min_x = std::min(first.a.x, first.b.x);
  const double first_max_x = std::max(first.a.x, first.b.x);
  const double first_min_y = std::min(first.a.y, first.b.y);
  const double first_max_y = std::max(first.a.y, first.b.y);
  const double second_min_x = std::min(second.a.x, second.b.x);
  const double second_max_x = std::max(second.a.x, second.b.x);
  const double second_min_y = std::min(second.a.y, second.b.y);
  const double second_max_y = std::max(second.a.y, second.b.y);
  return first_max_x < second_min_x || second_max_x < first_min_x ||
         first_max_y < second_min_y || second_max_y < first_min_y;
}

bool line_intersection_y(const Edge& first, const Edge& second, double* y) {
  // Most edges in a stroked polyline do not intersect. Reject disjoint bounds
  // before doing the hypot and cross-product work used for exact intersection
  // checks; this especially helps paths containing many independent subpaths.
  if (bounds_are_separated(first, second)) return false;
  const Point r = subtract(first.b, first.a);
  const Point s = subtract(second.b, second.a);
  const double denominator = cross(r, s);
  const double scale = std::max(1.0, length(r) * length(s));
  if (std::abs(denominator) <= scale * 1.0e-12) return false;
  const Point delta = subtract(second.a, first.a);
  const double t = cross(delta, s) / denominator;
  const double u = cross(delta, r) / denominator;
  constexpr double endpoint_epsilon = 1.0e-10;
  if (t <= endpoint_epsilon || t >= 1.0 - endpoint_epsilon ||
      u <= endpoint_epsilon || u >= 1.0 - endpoint_epsilon)
    return false;
  *y = first.a.y + t * r.y;
  return std::isfinite(*y);
}

bool tessellate_fill(const std::vector<Contour>& contours,
                     plainroot_render_path_fill_rule_v2 rule, Point origin,
                     std::vector<PathVertex>* triangles,
                     std::string* error) {
  std::vector<Edge> edges;
  std::vector<double> scan_events;
  for (const auto& contour : contours) {
    if (contour.points.size() < 2) continue;
    for (std::size_t index = 1; index < contour.points.size(); ++index)
      append_edge(&edges, contour.points[index - 1], contour.points[index]);
    // Fill closes every subpath, even if CLOSE was not explicitly supplied.
    append_edge(&edges, contour.points.back(), contour.points.front());
  }
  if (edges.size() < 3) return true;
  scan_events.reserve(edges.size() * 2);
  for (const auto& edge : edges) {
    scan_events.push_back(edge.a.y);
    scan_events.push_back(edge.b.y);
  }
  for (std::size_t first = 0; first < edges.size(); ++first) {
    for (std::size_t second = first + 1; second < edges.size(); ++second) {
      double intersection = 0.0;
      if (!line_intersection_y(edges[first], edges[second], &intersection))
        continue;
      if (scan_events.size() >= kMaximumRawScanEvents) {
        if (error != nullptr) *error = "path intersections exceed the scan limit";
        return false;
      }
      scan_events.push_back(intersection);
    }
  }
  std::sort(scan_events.begin(), scan_events.end());
  std::vector<double> events;
  events.reserve(scan_events.size());
  for (const double value : scan_events) {
    const double epsilon = std::max(1.0e-9, std::abs(value) * 1.0e-12);
    if (events.empty() || std::abs(events.back() - value) > epsilon)
      events.push_back(value);
  }
  if (events.size() > kMaximumUniqueScanEvents ||
      events.size() * edges.size() > kMaximumScanWork) {
    if (error != nullptr) *error = "path tessellation exceeds the scan work limit";
    return false;
  }

  std::vector<Crossing> crossings;
  crossings.reserve(edges.size());
  for (std::size_t slab = 1; slab < events.size(); ++slab) {
    const double y0 = events[slab - 1];
    const double y1 = events[slab];
    if (y1 - y0 <= 1.0e-10) continue;
    const double middle = (y0 + y1) * 0.5;
    crossings.clear();
    for (std::size_t edge_index = 0; edge_index < edges.size(); ++edge_index) {
      const auto& edge = edges[edge_index];
      if (middle <= std::min(edge.a.y, edge.b.y) ||
          middle >= std::max(edge.a.y, edge.b.y))
        continue;
      crossings.push_back({edge_x(edge, middle), edge_index, edge.winding});
    }
    std::sort(crossings.begin(), crossings.end(),
              [](const Crossing& left, const Crossing& right) {
                if (left.x_middle != right.x_middle)
                  return left.x_middle < right.x_middle;
                return left.edge < right.edge;
              });
    int winding = 0;
    bool inside = false;
    const Edge* left_edge = nullptr;
    for (const auto& crossing : crossings) {
      const bool was_inside = inside;
      if (rule == PLAINROOT_RENDER_PATH_FILL_EVEN_ODD) {
        inside = !inside;
      } else {
        winding += crossing.winding;
        inside = winding != 0;
      }
      if (!was_inside && inside) {
        left_edge = &edges[crossing.edge];
      } else if (was_inside && !inside && left_edge != nullptr) {
        if (!add_trapezoid(*left_edge, edges[crossing.edge], y0, y1, origin,
                           triangles, error))
          return false;
        left_edge = nullptr;
      }
    }
  }
  return true;
}

bool append_boundary_point(std::vector<Point>* points, Point point) {
  if (points == nullptr) return false;
  if (!points->empty() &&
      length(subtract(points->back(), point)) <= 1.0e-9)
    return true;
  points->push_back(point);
  return true;
}

bool line_offset_intersection(Point vertex, Point direction0,
                              Point direction1, Point normal0, Point normal1,
                              double side, double half_width, Point* result) {
  const Point first = add(vertex, multiply(normal0, side * half_width));
  const Point second = add(vertex, multiply(normal1, side * half_width));
  const double denominator = cross(direction0, direction1);
  if (std::abs(denominator) <= 1.0e-10) return false;
  const double distance = cross(subtract(second, first), direction1) /
                          denominator;
  *result = add(first, multiply(direction0, distance));
  return std::isfinite(result->x) && std::isfinite(result->y);
}

bool append_join(std::vector<Point>* side_points, Point vertex,
                 Point direction0, Point direction1, double side,
                 double half_width, std::uint32_t join, double miter_limit) {
  const Point normal0 = left_normal(direction0);
  const Point normal1 = left_normal(direction1);
  const double turn_cross = cross(direction0, direction1);
  const double turn_dot = direction0.x * direction1.x +
                          direction0.y * direction1.y;
  const Point offset0 = add(vertex, multiply(normal0, side * half_width));
  const Point offset1 = add(vertex, multiply(normal1, side * half_width));
  if (std::abs(turn_cross) <= 1.0e-8) {
    if (turn_dot > 0.0) return append_boundary_point(side_points, offset1);
    return append_boundary_point(side_points, offset0) &&
           append_boundary_point(side_points, offset1);
  }
  const double turn_angle = std::atan2(turn_cross, turn_dot);
  const double outer_side = turn_cross > 0.0 ? -1.0 : 1.0;
  if (side != outer_side) {
    Point intersection{};
    if (line_offset_intersection(vertex, direction0, direction1, normal0,
                                 normal1, side, half_width, &intersection) &&
        length(subtract(intersection, vertex)) <= half_width * miter_limit)
      return append_boundary_point(side_points, intersection);
    return append_boundary_point(side_points, offset0) &&
           append_boundary_point(side_points, offset1);
  }
  if (join == PLAINROOT_RENDER_PATH_JOIN_BEVEL)
    return append_boundary_point(side_points, offset0) &&
           append_boundary_point(side_points, offset1);
  if (join == PLAINROOT_RENDER_PATH_JOIN_MITER) {
    Point intersection{};
    if (line_offset_intersection(vertex, direction0, direction1, normal0,
                                 normal1, side, half_width, &intersection) &&
        length(subtract(intersection, vertex)) <= half_width * miter_limit)
      return append_boundary_point(side_points, intersection);
    return append_boundary_point(side_points, offset0) &&
           append_boundary_point(side_points, offset1);
  }
  const double start = std::atan2(offset0.y - vertex.y,
                                  offset0.x - vertex.x);
  const std::size_t steps = std::max<std::size_t>(
      1, static_cast<std::size_t>(std::ceil(std::abs(turn_angle) /
                                            (kPi / 12.0))));
  for (std::size_t step = 0; step <= steps; ++step) {
    const double angle = start + turn_angle *
        static_cast<double>(step) / static_cast<double>(steps);
    if (!append_boundary_point(side_points,
            {vertex.x + std::cos(angle) * half_width,
             vertex.y + std::sin(angle) * half_width}))
      return false;
  }
  return true;
}

bool append_round_cap(std::vector<Point>* points, Point center, Point direction,
                      double side, double half_width) {
  const Point normal = left_normal(direction);
  const Point start_point = add(center, multiply(normal, side * half_width));
  const double start = std::atan2(start_point.y - center.y,
                                  start_point.x - center.x);
  constexpr std::size_t kCapSteps = 12;
  for (std::size_t step = 0; step <= kCapSteps; ++step) {
    const double angle = start - kPi * static_cast<double>(step) /
                                  static_cast<double>(kCapSteps);
    if (!append_boundary_point(points,
            {center.x + std::cos(angle) * half_width,
             center.y + std::sin(angle) * half_width}))
      return false;
  }
  return true;
}

bool make_stroke_contours(const std::vector<Contour>& contours,
                          double width, std::uint32_t join,
                          std::uint32_t cap, double miter_limit,
                          std::vector<Contour>* outlines,
                          std::string* error) {
  const double half_width = width * 0.5;
  std::size_t total_outline_points = 0;
  for (const auto& source : contours) {
    std::vector<Point> points = source.points;
    if (points.size() > 1 && length(subtract(points.front(), points.back())) <= 1e-9)
      points.pop_back();
    if (points.size() < 2) continue;
    const std::size_t segment_count = source.closed ? points.size()
                                                     : points.size() - 1;
    if (segment_count == 0) continue;
    std::vector<Point> directions(segment_count);
    std::vector<Point> normals(segment_count);
    bool valid = true;
    for (std::size_t segment = 0; segment < segment_count; ++segment) {
      const Point delta = subtract(points[(segment + 1) % points.size()],
                                   points[segment]);
      directions[segment] = normalized(delta);
      if (length(directions[segment]) == 0.0) {
        valid = false;
        break;
      }
      normals[segment] = left_normal(directions[segment]);
    }
    if (!valid) continue;

    if (source.closed) {
      for (const double side : {1.0, -1.0}) {
        std::vector<Point> boundary;
        boundary.reserve(points.size() * 3);
        for (std::size_t vertex = 0; vertex < points.size(); ++vertex) {
          const std::size_t previous = (vertex + segment_count - 1) % segment_count;
          if (!append_join(&boundary, points[vertex], directions[previous],
                           directions[vertex], side, half_width, join,
                           miter_limit))
            return false;
        }
        if (boundary.size() < 3) continue;
        if (side < 0.0) std::reverse(boundary.begin(), boundary.end());
        if (total_outline_points + boundary.size() > kMaximumFlattenedPoints) {
          if (error != nullptr) *error = "stroke outline exceeds the point limit";
          return false;
        }
        total_outline_points += boundary.size();
        outlines->push_back({std::move(boundary), true});
      }
      continue;
    }

    std::vector<Point> side_a;
    std::vector<Point> side_b;
    side_a.reserve(points.size() * 3);
    side_b.reserve(points.size() * 3);
    Point start = points.front();
    Point end = points.back();
    if (cap == PLAINROOT_RENDER_PATH_CAP_SQUARE) {
      start = subtract(start, multiply(directions.front(), half_width));
      end = add(end, multiply(directions.back(), half_width));
    }
    append_boundary_point(&side_a, add(start, multiply(normals.front(), half_width)));
    append_boundary_point(&side_b, add(start, multiply(normals.front(), -half_width)));
    for (std::size_t vertex = 1; vertex + 1 < points.size(); ++vertex) {
      if (!append_join(&side_a, points[vertex], directions[vertex - 1],
                       directions[vertex], 1.0, half_width, join,
                       miter_limit) ||
          !append_join(&side_b, points[vertex], directions[vertex - 1],
                       directions[vertex], -1.0, half_width, join,
                       miter_limit))
        return false;
    }
    append_boundary_point(&side_a,
        add(end, multiply(normals.back(), half_width)));
    append_boundary_point(&side_b,
        add(end, multiply(normals.back(), -half_width)));

    std::vector<Point> outline;
    outline.reserve(side_a.size() + side_b.size() + 24);
    for (const auto point : side_a) append_boundary_point(&outline, point);
    if (cap == PLAINROOT_RENDER_PATH_CAP_ROUND &&
        !append_round_cap(&outline, points.back(), directions.back(), 1.0,
                          half_width))
      return false;
    for (auto it = side_b.rbegin(); it != side_b.rend(); ++it)
      append_boundary_point(&outline, *it);
    if (cap == PLAINROOT_RENDER_PATH_CAP_ROUND &&
        !append_round_cap(&outline, points.front(), directions.front(), -1.0,
                          half_width))
      return false;
    if (outline.size() > 1 &&
        length(subtract(outline.front(), outline.back())) <= 1.0e-9)
      outline.pop_back();
    if (outline.size() < 3) continue;
    if (total_outline_points + outline.size() > kMaximumFlattenedPoints) {
      if (error != nullptr) *error = "stroke outline exceeds the point limit";
      return false;
    }
    total_outline_points += outline.size();
    outlines->push_back({std::move(outline), true});
  }
  return true;
}

}  // namespace

bool tessellate_path(const plainroot_render_command_v2& command,
                     std::vector<PathVertex>* triangles,
                     std::string* error) {
  if (triangles == nullptr || command.base.spectrum == nullptr) {
    if (error != nullptr) *error = "path has no geometry payload";
    return false;
  }
  triangles->clear();
  std::vector<Contour> contours;
  if (!flatten_path(command, &contours, error)) return false;
  const Point origin{command.base.x, command.base.y};
  if (command.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL)
    return tessellate_fill(contours,
        static_cast<plainroot_render_path_fill_rule_v2>(command.base.bar_channel),
        origin, triangles, error);
  if (command.base.type != PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
    if (error != nullptr) *error = "unsupported render path operation";
    return false;
  }
  std::vector<Contour> outlines;
  if (!make_stroke_contours(contours, command.base.corner_radius,
          command.base.bar_channel,
          static_cast<std::uint32_t>(command.base.bar_gap), command.uv[0],
          &outlines, error))
    return false;
  return tessellate_fill(outlines, PLAINROOT_RENDER_PATH_FILL_NONZERO,
                         origin, triangles, error);
}

}  // namespace plainroot::graphics::detail
