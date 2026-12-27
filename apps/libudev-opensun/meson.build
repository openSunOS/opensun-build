project('libudev-opensun', 'cpp', version: '0.3.0',
  default_options: ['cpp_std=c++17', 'warning_level=2'])
# The udev ABI level reported to consumers' pkg-config version checks.
udev_version = '254'
sources = files(
  'src/libudev.cc',      # public libudev API
  'src/registry.cc',     # provider list + helpers
  'src/providers/drm.cc',
  'src/providers/input.cc',
  'src/providers/sound.cc',
  'src/providers/block.cc',
  'src/providers/net.cc',
  'src/providers/dmi.cc',
)
lib = shared_library('udev', sources,
  version: '1.7.7', soversion: '1',
  cpp_args: ['-D__EXTENSIONS__', '-fvisibility=hidden'],
  dependencies: meson.get_compiler('cpp').find_library('smbios'),
  install: true)
install_headers('libudev.h')
import('pkgconfig').generate(lib, name: 'libudev', filebase: 'libudev', version: udev_version,
  description: 'libudev API for illumos (libudev-opensun)')
udev_list = executable('udev-list', 'udev-list.cc', link_with: lib, install: true)
test('udev-list', udev_list)
