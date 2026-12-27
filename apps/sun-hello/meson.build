project('sun-hello', 'cpp', 'c',  # C only for wayland-scanner's generated glue
  version: '0.1.0', default_options: ['cpp_std=c++17', 'warning_level=2'])
wl_client = dependency('wayland-client')
protocols = dependency('wayland-protocols').get_variable('pkgdatadir')
scanner = find_program(dependency('wayland-scanner', native: true).get_variable('wayland_scanner'))
xml = protocols / 'stable/xdg-shell/xdg-shell.xml'
xdg_h = custom_target('xdg-shell-h', input: xml, output: 'xdg-shell-client-protocol.h',
  command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
xdg_c = custom_target('xdg-shell-c', input: xml, output: 'xdg-shell-protocol.c',
  command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
extra = host_machine.system() == 'sunos' ? ['-D__EXTENSIONS__'] : []
executable('sun-hello', 'sun-hello.cc', xdg_h, xdg_c,
  dependencies: wl_client, cpp_args: extra, install: true)
