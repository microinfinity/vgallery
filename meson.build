project('gallery', ['cpp'],
  version: '0.1.0',
  meson_version: '>= 0.62.0',
  default_options: [
    'warning_level=2',
    'werror=false',
    'cpp_std=c++20',
  ],
)

cpp = meson.get_compiler('cpp')

enki_dep    = dependency('enki', required: true)
threads_dep = dependency('threads', required: true)
dbus_dep    = dependency('dbus-1', required: false)
m_dep       = cpp.find_library('m', required: false)

vgal_deps = [
  enki_dep,
  threads_dep,
]
vgal_args = ['-Wno-missing-field-initializers']

if dbus_dep.found()
  vgal_deps += dbus_dep
  vgal_args += ['-DVGAL_HAS_DBUS=1']
endif

if m_dep.found()
  vgal_deps += m_dep
endif

vgal_src = files(
  'src/main.cpp',
  'src/services/storage_service.cpp',
  'src/services/native_file_dialog.cpp',
  'src/state/gallery_cubit.cpp',
  'src/core/global_menu_exporter.cpp',
  'src/ui/gallery_app.cpp',
)

vgal_inc = [
  include_directories('src', 'src/models', 'src/services', 'src/state', 'src/core', 'src/ui'),
]

executable('gallery',
  vgal_src,
  include_directories: vgal_inc,
  dependencies: vgal_deps,
  cpp_args: vgal_args,
  install: true,
)

install_data('gallery.desktop',
  install_dir: get_option('datadir') / 'applications'
)

