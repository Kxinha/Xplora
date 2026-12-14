project('xplora', 'c',
  version: '1.10.0',
  license: 'GPL-3.0-or-later',
  meson_version: '>= 0.62',
  default_options: ['c_std=gnu11', 'warning_level=2', 'optimization=2', 'debug=false', 'b_ndebug=true', 'b_lto=true'])

cc = meson.get_compiler('c')
add_project_arguments(cc.get_supported_arguments([
  '-Wno-unused-parameter', '-Wno-missing-field-initializers', '-Wno-sign-compare',
  '-Wno-cast-function-type', '-ffunction-sections', '-fdata-sections', '-fvisibility=hidden',
  '-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_76',
  '-DGDK_VERSION_MIN_REQUIRED=GDK_VERSION_4_14']), language: 'c')
add_project_arguments('-DXP_VERSION="@0@"'.format(meson.project_version()), language: 'c')
libexec = get_option('prefix') / get_option('libexecdir')
add_project_arguments('-DXP_LIBEXECDIR="@0@"'.format(libexec), language: 'c')

gtk = dependency('gtk4', version: '>= 4.14')
gio_unix = dependency('gio-unix-2.0')
pixbuf = dependency('gdk-pixbuf-2.0')
fontconfig = dependency('fontconfig')
x11 = dependency('x11', required: false)
portal_deps = []
if x11.found() and cc.has_header('gdk/x11/gdkx.h', dependencies: gtk)
  portal_deps += [x11]
  add_project_arguments('-DXP_PORTAL_X11', language: 'c')
endif
# only the headers: libarchive is opened with dlopen the first time an archive is used
libarchive = dependency('libarchive', version: '>= 3.6').partial_dependency(compile_args: true, includes: true)

gnome = import('gnome')
res = gnome.compile_resources('xplora-res', 'data/xplora.gresource.xml', source_dir: 'data', c_name: 'xplora')
look_res = gnome.compile_resources('xplora-look-res', 'data/look.gresource.xml', source_dir: 'data', c_name: 'xplora_look')

srcs = files('src/main.c', 'src/window.c', 'src/tab.c', 'src/home.c', 'src/util.c', 'src/settings.c',
             'src/fileops.c', 'src/search.c', 'src/props.c', 'src/diskusage.c', 'src/prefs.c', 'src/thumbs.c', 'src/look.c',
             'src/update.c', 'src/dialog.c', 'src/archive.c', 'src/openwith.c', 'src/quicklook.c', 'src/rename.c',
             'src/foldersize.c', 'src/dupes.c', 'src/imgtools.c', 'src/locksmith.c', 'src/portal.c', 'src/wallpaper.c', 'src/mount.c',
             'src/network.c', 'src/metadata.c', 'src/columns.c', 'src/fscomp.c')

executable('xplora', srcs, res, look_res,
  dependencies: [gtk, gio_unix, pixbuf, fontconfig, libarchive] + portal_deps,
  link_args: cc.get_supported_link_arguments(['-Wl,--as-needed', '-Wl,-O1', '-Wl,--gc-sections']),
  install: true)

# btrfs compressed sizes: a tiny root helper run through pkexec, see src/fscomp-helper.c
executable('xplora-fscomp', 'src/fscomp-helper.c',
  link_args: cc.get_supported_link_arguments(['-Wl,--as-needed', '-Wl,-O1', '-Wl,-z,relro', '-Wl,-z,now']),
  c_args: cc.get_supported_arguments(['-D_FORTIFY_SOURCE=2', '-fstack-protector-strong']),
  install: true, install_dir: get_option('libexecdir'))
configure_file(
  input: 'data/io.github.kxinha.Xplora.policy.in',
  output: 'io.github.kxinha.Xplora.policy',
  configuration: {'HELPER': libexec / 'xplora-fscomp'},
  install_dir: get_option('datadir') / 'polkit-1/actions')

install_data('data/io.github.kxinha.Xplora.desktop', install_dir: get_option('datadir') / 'applications')
install_data('data/icons/io.github.kxinha.Xplora.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')
install_data('data/io.github.kxinha.Xplora.metainfo.xml', install_dir: get_option('datadir') / 'metainfo')
install_data('LICENSE', install_dir: get_option('datadir') / 'licenses' / 'xplora')
install_data('data/fonts/OFL.txt', rename: 'Selawik-OFL.txt', install_dir: get_option('datadir') / 'licenses' / 'xplora')

install_data('data/xplora.portal', install_dir: get_option('datadir') / 'xdg-desktop-portal/portals')
configure_file(
  input: 'data/org.freedesktop.impl.portal.desktop.xplora.service.in',
  output: 'org.freedesktop.impl.portal.desktop.xplora.service',
  configuration: {'XPLORA_BIN': get_option('prefix') / get_option('bindir') / 'xplora'},
  install_dir: get_option('datadir') / 'dbus-1/services')
