project(
  'lattice-gfx-vulkan',
  'cpp',
  version: '0.2.0',
  license: 'LGPL-3.0-or-later',
  license_files: ['LICENSE', 'COPYING'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'cpp_std=c++23',
    'default_library=shared',
  ],
)

vulkan_dep = dependency('vulkan', version: '>= 1.2')
render_dep = dependency('lattice-render', version: '>= 0.2.0')
freetype_dep = dependency('freetype2', version: '>= 2.10')
harfbuzz_dep = dependency('harfbuzz', version: '>= 2.6')
glslc = find_program('glslc')
dl_dep = meson.get_compiler('cpp').find_library('dl', required: false)

shader_install_dir = join_paths(
  get_option('prefix'), get_option('datadir'), 'lattice-gfx-vulkan', 'shaders')
subdir('shaders')

gfx_library = library(
  'lattice-gfx-vulkan',
  [
    'src/renderer.cpp',
    'src/vulkan_context.cpp',
    'src/text_atlas.cpp',
    'src/api.cpp',
    shader_targets,
  ],
  include_directories: include_directories('include'),
  cpp_args: [
    '-DLATTICE_GFX_VULKAN_BUILD',
    '-DLATTICE_GFX_VULKAN_SHADER_DIR="' + shader_install_dir + '"',
    '-fvisibility-inlines-hidden',
  ],
  dependencies: [vulkan_dep, render_dep, freetype_dep, harfbuzz_dep, dl_dep],
  version: meson.project_version(),
  soversion: '0',
  gnu_symbol_visibility: 'hidden',
  install: true,
)

install_headers('include/lattice/gfx/vulkan.h', subdir: 'lattice/gfx')

pkg = import('pkgconfig')
pkg.generate(
  gfx_library,
  name: 'lattice-gfx-vulkan',
  description: 'Vulkan rendering backend for LatticeDesktop',
  version: meson.project_version(),
  subdirs: '.',
  requires: ['lattice-render >= 0.2.0', 'vulkan'],
)

text_tests = executable(
  'lattice-gfx-vulkan-text-tests',
  ['tests/text_test.cpp', 'src/text_atlas.cpp'],
  include_directories: include_directories('src'),
  dependencies: [freetype_dep, harfbuzz_dep, render_dep],
)
polygon_mesh_tests = executable(
  'lattice-gfx-vulkan-polygon-mesh-tests',
  'tests/polygon_mesh_test.cpp',
  include_directories: include_directories('src'),
)
test('Vulkan convex polygon triangulation', polygon_mesh_tests)
solid_shape_tests = executable(
  'lattice-gfx-vulkan-solid-shape-tests',
  'tests/solid_shape_test.cpp',
  include_directories: include_directories('src'),
  dependencies: render_dep,
)
test('Vulkan solid shape push constants', solid_shape_tests)
shape_frame_tests = executable(
  'lattice-gfx-vulkan-shape-frame-tests',
  'tests/shape_frame_test.cpp',
  include_directories: include_directories('src'),
  dependencies: [render_dep, vulkan_dep],
)
shape_variations = [
  'rectangle', 'rounded rectangle', 'ellipse',
  'linear gradient rectangle', 'radial gradient rectangle',
  'linear gradient ellipse', 'radial gradient ellipse',
  'convex triangle', 'convex hexagon', 'spectrum bars',
]
foreach index : range(shape_variations.length())
  test('Vulkan shape frame - ' + shape_variations[index], shape_frame_tests,
       args: [index.to_string()])
endforeach
