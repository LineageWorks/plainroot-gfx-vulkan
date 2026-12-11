project(
  'plainroot-gfx-vulkan',
  'cpp',
  version: '0.5.1',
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
threads_dep = dependency('threads')
render_dep = dependency('plainroot-render', version: '>= 0.8.0')
core_dep = dependency('plainroot-core', version: '>= 0.3.0')
freetype_dep = dependency('freetype2', version: '>= 2.10')
harfbuzz_dep = dependency('harfbuzz', version: '>= 2.6')
wayland_client_dep = dependency('wayland-client', version: '>= 1.22', required: false)
wayland_protocols_dep = dependency('wayland-protocols', version: '>= 1.31', required: false)
wayland_scanner = find_program('wayland-scanner', required: false)
glslc = find_program('glslc')
dl_dep = meson.get_compiler('cpp').find_library('dl', required: false)

shader_install_dir = join_paths(
  get_option('prefix'), get_option('datadir'), 'plainroot-gfx-vulkan', 'shaders')
subdir('shaders')

gfx_library = library(
  'plainroot-gfx-vulkan',
  [
    'src/renderer.cpp',
    'src/path_tessellator.cpp',
    'src/text_atlas_gpu.cpp',
    'src/vulkan_context.cpp',
    'src/text_atlas.cpp',
    'src/api.cpp',
    shader_targets,
  ],
  include_directories: include_directories('include'),
  cpp_args: [
    '-DPLAINROOT_GFX_VULKAN_BUILD',
    '-DPLAINROOT_GFX_VULKAN_SHADER_DIR="' + shader_install_dir + '"',
    '-fvisibility-inlines-hidden',
  ],
  dependencies: [vulkan_dep, threads_dep, render_dep, core_dep, freetype_dep,
                 harfbuzz_dep, dl_dep],
  version: meson.project_version(),
  soversion: '0',
  gnu_symbol_visibility: 'hidden',
  install: true,
)

install_headers('include/plainroot/gfx/vulkan.h', subdir: 'plainroot/gfx')

pkg = import('pkgconfig')
pkg.generate(
  gfx_library,
  name: 'plainroot-gfx-vulkan',
  description: 'Vulkan rendering backend for PlainrootDE',
  version: meson.project_version(),
  subdirs: '.',
  requires: ['plainroot-render >= 0.8.0', 'plainroot-core >= 0.3.0', 'vulkan'],
)

text_tests = executable(
  'plainroot-gfx-vulkan-text-tests',
  ['tests/text_test.cpp', 'src/text_atlas.cpp'],
  include_directories: include_directories('src'),
  dependencies: [freetype_dep, harfbuzz_dep, render_dep, core_dep],
  build_by_default: get_option('build_tests'),
)
test('Vulkan text atlas allocation', text_tests, args: files('tests/assets/coverage.bdf'))
path_tessellation_tests = executable(
  'plainroot-gfx-vulkan-path-tessellation-tests',
  ['tests/path_tessellator_test.cpp', 'src/path_tessellator.cpp'],
  include_directories: include_directories('src', 'include'),
  dependencies: render_dep,
  build_by_default: get_option('build_tests'),
)
test('Vulkan path tessellation geometry', path_tessellation_tests)
context_tests = executable(
  'plainroot-gfx-vulkan-context-tests',
  ['tests/vulkan_context_test.cpp', 'src/vulkan_context.cpp'],
  include_directories: include_directories('src'),
  dependencies: [vulkan_dep, threads_dep],
  override_options: ['b_ndebug=false'],
  build_by_default: get_option('build_tests'),
)
test('Vulkan instance lifetime and optional extension dependencies', context_tests)
renderer_regression_tests = executable(
  'plainroot-gfx-vulkan-renderer-regression-tests',
  ['tests/renderer_regression_test.cpp', 'src/renderer.cpp',
   'src/path_tessellator.cpp', 'src/text_atlas_gpu.cpp',
   'src/vulkan_context.cpp', 'src/text_atlas.cpp'],
  include_directories: include_directories('src', 'include'),
  cpp_args: ['-DPLAINROOT_GFX_VULKAN_SHADER_DIR="unused-test-shaders"'],
  dependencies: [vulkan_dep, threads_dep, render_dep, core_dep, freetype_dep,
                 harfbuzz_dep, dl_dep],
  override_options: ['b_ndebug=false'],
  build_by_default: get_option('build_tests'),
)
api_options_tests = executable(
  'plainroot-gfx-vulkan-api-options-tests',
  'tests/api_options_test.cpp',
  include_directories: include_directories('include'),
  link_with: gfx_library,
  dependencies: [vulkan_dep, render_dep],
  build_by_default: get_option('build_tests'),
)
test('Vulkan renderer creation options', api_options_tests)
foreach scenario : ['uploads', 'idle-image', 'present-modes', 'draws', 'legacy-redraw', 'extended-redraw',
                    'legacy-scale', 'extended-scale', 'stroke-damage',
                    'stroke-batches', 'stroke-clip', 'stroke-capacity',
                    'stroke-allocation-failure', 'provider-snapshot',
                    'submit-failure', 'device-loss', 'surface-loss']
  test('Vulkan renderer regression - ' + scenario, renderer_regression_tests,
       args: [scenario])
endforeach
graph_dep = dependency('plainroot-graph', required: false)
renderer_pixel_cpp_args = [
  '-DPLAINROOT_GFX_VULKAN_SHADER_DIR="' + meson.current_build_dir() / 'shaders' + '"',
  '-DPLAINROOT_TEST_FONT_PATH="' + meson.current_source_dir() / 'tests/assets/coverage.bdf' + '"',
]
renderer_pixel_dependencies = [vulkan_dep, threads_dep, render_dep, core_dep, freetype_dep,
                               harfbuzz_dep, dl_dep]
if graph_dep.found()
  renderer_pixel_cpp_args += ['-DPLAINROOT_GRAPH_PIXEL_TESTS']
  renderer_pixel_dependencies += [graph_dep]
endif
renderer_pixel_tests = executable(
  'plainroot-gfx-vulkan-renderer-pixel-tests',
  ['tests/renderer_pixel_test.cpp', 'src/renderer.cpp',
   'src/path_tessellator.cpp', 'src/text_atlas_gpu.cpp',
   'src/vulkan_context.cpp', 'src/text_atlas.cpp',
   shader_targets],
  include_directories: include_directories('src', 'include'),
  cpp_args: renderer_pixel_cpp_args,
  dependencies: renderer_pixel_dependencies,
  build_by_default: get_option('build_tests'),
)
foreach scenario : ['strokes', 'blending', 'glyphs', 'arcs', 'waves', 'layers',
                    'layer-opacity-damage', 'paths', 'transforms', 'host-text',
                    'solid-audio']
  test('Vulkan pixels - ' + scenario, renderer_pixel_tests, args: [scenario],
       suite: 'pixels', timeout: 30,
       env: ['PLAINROOT_GFX_VULKAN_SHADER_DIR=' +
             meson.current_build_dir() / 'shaders'])
endforeach

if graph_dep.found()
  test('Vulkan pixels - graph scene', renderer_pixel_tests,
       args: ['graph-scene'], suite: 'pixels', timeout: 30,
       env: ['PLAINROOT_GFX_VULKAN_SHADER_DIR=' +
             meson.current_build_dir() / 'shaders'])
endif

# Opt-in software-driver matrix; do not change the normal driver selection.
fs = import('fs')
lavapipe_icd = '/usr/share/vulkan/icd.d/lvp_icd.' + host_machine.cpu_family() + '.json'
if fs.is_file(lavapipe_icd)
  add_test_setup('lavapipe', env: ['VK_DRIVER_FILES=' + lavapipe_icd])
endif

polygon_mesh_tests = executable(
  'plainroot-gfx-vulkan-polygon-mesh-tests',
  'tests/polygon_mesh_test.cpp',
  include_directories: include_directories('src'),
  build_by_default: get_option('build_tests'),
)
test('Vulkan convex polygon triangulation', polygon_mesh_tests)
solid_shape_tests = executable(
  'plainroot-gfx-vulkan-solid-shape-tests',
  'tests/solid_shape_test.cpp',
  include_directories: include_directories('src'),
  dependencies: render_dep,
  build_by_default: get_option('build_tests'),
)
test('Vulkan solid shape push constants', solid_shape_tests)
shape_frame_tests = executable(
  'plainroot-gfx-vulkan-shape-frame-tests',
  'tests/shape_frame_test.cpp',
  include_directories: include_directories('src', 'include'),
  dependencies: [render_dep, vulkan_dep],
  build_by_default: get_option('build_tests'),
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

if add_languages('c', native: false, required: false) and wayland_client_dep.found() and \
   wayland_protocols_dep.found() and wayland_scanner.found()
  xdg_shell_xml = files(
    wayland_protocols_dep.get_variable('pkgdatadir') /
    'stable/xdg-shell/xdg-shell.xml',
  )
  xdg_shell_header = custom_target(
    'shape-test-xdg-shell-header',
    input: xdg_shell_xml,
    output: 'xdg-shell-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  xdg_shell_code = custom_target(
    'shape-test-xdg-shell-code',
    input: xdg_shell_xml,
    output: 'xdg-shell-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
  shape_render_tests = executable(
    'plainroot-gfx-vulkan-shape-render-tests',
    ['tests/render_shape_frames_test.cpp', xdg_shell_header, xdg_shell_code],
    include_directories: include_directories('include'),
    dependencies: [render_dep, vulkan_dep, wayland_client_dep],
    link_with: gfx_library,
    build_by_default: get_option('build_tests'),
  )
  test(
    'Vulkan shape frame rendering',
    shape_render_tests,
    suite: 'wayland',
    is_parallel: false,
    env: ['PLAINROOT_GFX_VULKAN_SHADER_DIR=' +
          join_paths(meson.current_build_dir(), 'shaders')],
    timeout: 60,
  )
  test(
    'Vulkan Wayland target lifecycle', shape_render_tests,
    args: ['lifecycle'],
    env: ['PLAINROOT_GFX_VULKAN_SHADER_DIR=' +
          join_paths(meson.current_build_dir(), 'shaders')],
    suite: 'wayland', timeout: 60,
    is_parallel: false,
  )

endif
