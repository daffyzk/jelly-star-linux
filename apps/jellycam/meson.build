project('jellycam', 'c',
  version : '0.1',
  license : 'MIT',
  default_options : ['c_std=gnu11', 'warning_level=2', 'buildtype=release'])

cc = meson.get_compiler('c')

deps = [
  dependency('gtk4', version : '>= 4.12'),
  dependency('gio-unix-2.0'),
  dependency('epoxy'),
  dependency('libjpeg'),
  dependency('libdrm'),	# drm_fourcc.h only
  dependency('libavcodec'),
  dependency('libavformat'),
  dependency('libavutil'),
  dependency('libpulse-simple'),
  cc.find_library('m'),
]

executable('jellycam',
  'main.c', 'cam.c', 'render.c', 'ctrl.c', 'af.c', 'save.c', 'settings.c', 'rec.c',
  dependencies : deps,
  install : true)

install_data('org.jellystar.Jellycam.desktop',
  install_dir : get_option('datadir') / 'applications')
