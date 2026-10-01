shader_targets = []
foreach shader : ['wallpaper.vert', 'wallpaper.frag', 'solid.vert', 'solid.frag',
                  'text.vert', 'text.frag']
  shader_targets += custom_target(
    shader.underscorify() + '-spirv',
    input: shader,
    output: shader + '.spv',
    command: [glslc, '-o', '@OUTPUT@', '@INPUT@'],
    install: true,
    install_dir: shader_install_dir,
  )
endforeach
