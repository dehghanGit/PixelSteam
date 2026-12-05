project('pixelsteam-studio', 'c',
  version: '1.0.0',
  license: 'GPL-3.0-or-later',
  default_options: [
    'c_std=c11',
    'warning_level=2',
    'optimization=2',
  ]
)

cc = meson.get_compiler('c')

gtk4_dep = dependency('gtk4', version: '>= 4.10')
adw_dep = dependency('libadwaita-1', version: '>= 1.4')
png_dep = dependency('libpng16')
gdk_pixbuf_dep = dependency('gdk-pixbuf-2.0')
cairo_dep = dependency('cairo')
glib_dep = dependency('glib-2.0')
gio_dep = dependency('gio-2.0')
threads_dep = dependency('threads')
m_dep = cc.find_library('m', required: true)

# Build vendored libimagequant 2.18.0 as a static library
liq_c_args = ['-std=c99', '-O3', '-D_POSIX_C_SOURCE=200809L', '-Wno-unused-parameter', '-Wno-sign-compare']
if host_machine.cpu_family() == 'x86_64' or host_machine.cpu_family() == 'x86'
  liq_c_args += ['-DUSE_SSE=1', '-msse']
endif

liq_sources = files(
  'third_party/libimagequant/libimagequant.c',
  'third_party/libimagequant/pam.c',
  'third_party/libimagequant/mediancut.c',
  'third_party/libimagequant/blur.c',
  'third_party/libimagequant/remap.c',
  'third_party/libimagequant/mempool.c',
  'third_party/libimagequant/kmeans.c',
  'third_party/libimagequant/nearest.c',
)

libimagequant_lib = static_library('imagequant',
  liq_sources,
  c_args: liq_c_args,
  dependencies: [m_dep],
  include_directories: include_directories('third_party/libimagequant'),
)

libimagequant_dep = declare_dependency(
  link_with: libimagequant_lib,
  include_directories: include_directories('third_party/libimagequant'),
)

gnome = import('gnome')

app_resources = gnome.compile_resources(
  'app_resources',
  'resources/app.gresource.xml',
  source_dir: 'resources',
)

core_sources = files(
  'src/config.c',
  'src/quant_engine.c',
)

gui_sources = files(
  'src/main.c',
  'src/window.c',
  'src/split_viewer.c',
  'src/config_panel.c',
  'src/batch_queue.c',
)

executable('pixelsteam-studio',
  [core_sources, gui_sources, app_resources],
  dependencies: [
    gtk4_dep,
    adw_dep,
    png_dep,
    gdk_pixbuf_dep,
    cairo_dep,
    glib_dep,
    gio_dep,
    threads_dep,
    m_dep,
    libimagequant_dep,
  ],
  c_args: ['-D_POSIX_C_SOURCE=200809L', '-Wno-unused-parameter'],
  install: true,
)

test_engine_exe = executable('test_engine',
  ['tests/test_engine.c', core_sources],
  dependencies: [
    png_dep,
    gdk_pixbuf_dep,
    glib_dep,
    gio_dep,
    threads_dep,
    m_dep,
    libimagequant_dep,
  ],
  c_args: ['-D_POSIX_C_SOURCE=200809L', '-Wno-unused-parameter'],
)

test('engine_tests', test_engine_exe)
