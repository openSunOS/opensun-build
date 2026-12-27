project('libudev-opensun', 'cpp', version: '0.1.0',
  default_options: ['cpp_std=c++17', 'warning_level=2'])
# Report a recent udev ABI version so consumers' version checks pass.
udev_version = '254'
lib = shared_library('udev', 'libudev.cc',
  version: '1.7.7', soversion: '1',
  cpp_args: ['-D__EXTENSIONS__', '-fvisibility=hidden'],
  install: true)
install_headers('libudev.h')
pkg = import('pkgconfig')
pkg.generate(lib, name: 'libudev', filebase: 'libudev', version: udev_version,
  description: 'libudev API for OpenSun (illumos), from libudev-opensun')
test_bin = executable('udev-list', 'udev-list.cc', link_with: lib, install: true)
test('udev-list', test_bin)
