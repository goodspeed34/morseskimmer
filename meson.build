project('Morse Skimmer', 'c', 'cpp', version: '0.6.0', license: 'GPL-3.0-or-later',
        meson_version: '>=0.63', default_options: ['cpp_std=c++17', 'warning_level=3'])

python = import('python').find_installation()
catalog = custom_target('morseskimmer-zh_CN-catalog',
              input: 'po/zh_CN.po',
              output: 'morseskimmer.mo',
              command: [python, files('tools/compile_po.py'), '@INPUT@', '@OUTPUT@'],
              build_by_default: true,
              install: true,
              install_dir: join_paths(get_option('datadir'), 'locale', 'zh_CN', 'LC_MESSAGES'))

# The AppImage bundles no SVG decoder, so its message dialogs ask for no icon
# rather than let GTK draw a broken-image placeholder. src/message_box.h holds
# the choice; every other platform keeps the stock icon.
if get_option('appimage')
  add_project_arguments('-DMS_APPIMAGE', language: ['c', 'cpp'])
endif

cpp = meson.get_compiler('cpp')
windows = host_machine.system() == 'windows'
msvc = windows and cpp.get_id() == 'msvc'
mingw = windows and cpp.get_id() == 'gcc'
msvc_static = msvc and get_option('prefer_static')
if windows and not (msvc or mingw)
  error('Windows builds require MSVC or MSYS2 MINGW64 GCC.')
endif
decoder = subproject('libmorsedec',
                     default_options: ['tools=disabled', 'parallel=disabled', 'default_library=static'])
morsedec_dep = decoder.get_variable('morsedec_dep')
# Meson builds from a libmorsedec already sitting in subprojects/ and never
# refreshes it, so an offline copy made before a wrap revision bump outlives
# `git pull` and then fails in the middle of the compile with an undeclared
# identifier. Check for the symbol the current pin added, while the failure can
# still name its own fix.
morsedec_include = meson.current_source_dir() / 'subprojects' / 'libmorsedec' / 'include'
if not cpp.has_header_symbol('morsedec.h', 'md_retune_iq', args: ['-I' + morsedec_include])
  error('The libmorsedec in subprojects/ does not declare md_retune_iq(), so it is\n' +
        'older than the revision pinned in subprojects/libmorsedec.wrap. Delete\n' +
        'subprojects/libmorsedec and configure again so Meson fetches that revision.')
endif
vail_dep = subproject('vail-decoder').get_variable('vail_dep')
vail_include = meson.current_source_dir() / 'subprojects' / 'vail-decoder' / 'src'
if not cpp.has_header_symbol('vail.h', 'API_Exclude', args: ['-I' + vail_include])
  error('The cached Vail decoder lacks API_Exclude(). Move subprojects/vail-decoder aside and configure again to fetch the pinned revision.')
endif
version = configuration_data()
version.set('PROJECT_VERSION', meson.project_version())
parts = meson.project_version().split('-')[0].split('.')
version.set('PROJECT_VERSION_MAJOR', parts[0])
version.set('PROJECT_VERSION_MINOR', parts[1])
version.set('PROJECT_VERSION_PATCH', parts[2])
configure_file(input: 'src/version.h.in', output: 'version.h', configuration: version)
cairo = dependency('cairo', static: mingw or msvc_static)
if mingw
  cairo = declare_dependency(dependencies: [cairo, cpp.find_library('iconv', static: true)])
endif
audio = dependency('portaudio-2.0', static: mingw or msvc_static)
sources = files('src/wx_main.cpp', 'src/cairo_display.cpp', 'src/gl_waterfall.cpp', 'src/stats.cpp', 'src/stats_ui.cpp',
                'src/profiles.cpp', 'src/profile_ui.cpp', 'src/settings.cpp', 'src/settings_ui.cpp',
                'src/network.cpp', 'src/sdr_console.cpp')
receiver_sources = files('src/receiver.cpp', 'src/morsedec_decoder.cpp', 'src/vail_decoder.cpp',
                         'src/bandmap_labels.cpp', 'src/desktop_audio.cpp', 'src/tci.cpp')
receiver_sources += files('src/spy_server.cpp', 'src/soapy_sdr.cpp')
boost = dependency('boost', version: '>=1.74')
deps = [morsedec_dep, vail_dep, cairo, audio, dependency('threads'), boost]
args = []
link_args = []
subsystem = 'console'

if windows
  wx_prefix = get_option('wx_prefix')
  if wx_prefix == ''
    error('Set -Dwx_prefix to the prefix containing wxWidgets for the selected Windows compiler.')
  endif
  wx_libdir = wx_prefix / 'lib'
  if msvc
    wx_inc = ['-I' + (wx_prefix / 'include')]
    wx_major = cpp.get_define('wxMAJOR_VERSION', prefix: '#include <wx/version.h>', args: wx_inc)
    wx_minor = cpp.get_define('wxMINOR_VERSION', prefix: '#include <wx/version.h>', args: wx_inc)
    wx_version = wx_major + wx_minor
    wx_names = ['wxmsw' + wx_version + 'u_gl', 'wxmsw' + wx_version + 'u_core',
                'wxbase' + wx_version + 'u_net', 'wxbase' + wx_version + 'u_xml',
                'wxbase' + wx_version + 'u']
    if msvc_static
      wx_names += ['libexpatMT', 'libzs', 'lzma', 'jpeg', 'libpng16', 'tiff',
                   'libwebp', 'libwebpdemux', 'libwebpdecoder', 'libwebpmux', 'libsharpyuv',
                   'nanosvg', 'nanosvgrast', 'pcre2-16']
      deps += declare_dependency(link_args: ['glu32.lib'])
    else
      wx_inc += ['-DWXUSINGDLL']
    endif
  else
    wx_inc = ['-isystem', wx_prefix / 'include' / 'wx-3.2',
              '-isystem', wx_libdir / 'wx' / 'include' / 'msw-unicode-static-3.2']
    wx_names = ['wx_mswu_gl-3.2', 'wx_mswu_core-3.2', 'wx_baseu_net-3.2', 'wx_baseu_xml-3.2', 'wx_baseu-3.2',
                'wxregexu-3.2', 'wxexpat-3.2', 'wxjpeg-3.2', 'wxpng-3.2', 'wxtiff-3.2', 'wxzlib-3.2']
  endif
  wx_libraries = []
  foreach library : wx_names
    wx_libraries += cpp.find_library(library, dirs: wx_libdir, static: mingw or msvc_static)
  endforeach
  deps += declare_dependency(dependencies: wx_libraries, compile_args: wx_inc + ['-D__WXMSW__'])
  foreach library : ['ws2_32', 'winhttp', 'winmm', 'ole32', 'oleaut32', 'uuid',
                     'gdi32', 'gdiplus', 'msimg32', 'comctl32', 'comdlg32', 'shell32',
                     'shlwapi', 'version', 'uxtheme', 'oleacc', 'imm32', 'advapi32',
                     'rpcrt4', 'secur32', 'setupapi', 'ksuser', 'strmiids', 'dsound',
                     'winspool', 'wininet', 'opengl32', 'dwmapi', 'psapi']
    if msvc_static
      deps += declare_dependency(link_args: [library + '.lib'])
    else
      deps += cpp.find_library(library)
    endif
  endforeach
  rc_args = []
  rc_deps = []
  if msvc_static
    rc_args += '/dMS_EMBED_CATALOG'
    rc_deps += catalog
  endif
  rc = import('windows').compile_resources('src/resources.rc', args: rc_args, depends: rc_deps,
      include_directories: include_directories('.', 'src'),
      depend_files: files('src/morseskimmer.manifest', 'src/icons/app.ico'))
  sources += files('src/radio.cpp')
  sources += rc
  args = ['-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
          '-DWINVER=0x0601', '-D_WIN32_WINNT=0x0601']
  if msvc
    args += ['/bigobj', '/utf-8']
    if msvc_static
      args += '-DMS_EMBED_CATALOG'
    endif
  else
    args += ['-Wa,-mbig-obj', '-DCAIRO_WIN32_STATIC_BUILD']
    deps += cpp.find_library('lzma')
    link_args = ['-static', '-static-libgcc', '-static-libstdc++']
  endif
  subsystem = 'windows,6.01'
else
  deps += [dependency('wxwidgets', version: '>=3.2', modules: ['gl', 'core', 'net', 'base']), dependency('libcurl')]
  if host_machine.system() == 'darwin'
    deps += [dependency('appleframeworks', modules: ['OpenGL']), cpp.find_library('objc')]
  else
    deps += dependency('gl')
  endif
  sources += files('src/radio_posix.cpp')
  if host_machine.system() == 'linux'
    deps += dependency('libpulse')
    receiver_sources += files('src/desktop_audio_pulse.cpp')
  endif
endif

soapysdr = dependency('SoapySDR', version: '>=0.8', required: get_option('soapysdr'))
if soapysdr.found()
  deps += soapysdr
  args += '-DMS_SOAPYSDR'
endif

receiver_lib = static_library('receiver', receiver_sources, cpp_args: args, dependencies: deps)
executable('MorseSkimmer', sources, link_with: receiver_lib, include_directories: include_directories('.'),
           cpp_args: args, link_args: link_args + (msvc ? ['/MANIFEST:NO'] : []), dependencies: deps,
           override_options: get_option('appimage') ? ['optimization=s'] : [],
           win_subsystem: subsystem, install: true)

bandmap_args = windows ? ['-DNOMINMAX'] : []
if mingw
  bandmap_args += '-DCAIRO_WIN32_STATIC_BUILD'
elif msvc
  bandmap_args += '/utf-8'
endif
bandmap_test = executable('test-bandmap', 'tests/bandmap.cpp', 'src/cairo_display.cpp', 'src/bandmap_labels.cpp',
                          dependencies: [cairo, audio, morsedec_dep],
                          cpp_args: bandmap_args,
                          link_args: mingw ? ['-static'] : [])
test('bandmap', bandmap_test)

spots_test = executable('test-spots', 'tests/spots.cpp', link_args: link_args)
test('spots', spots_test)

stats_test = executable('test-stats', 'tests/stats.cpp', 'src/stats.cpp',
                        dependencies: deps, cpp_args: args, link_args: link_args)
test('stats', stats_test)

profiles_test = executable('test-profiles', 'tests/profiles.cpp', 'src/profiles.cpp', 'src/settings.cpp',
                           dependencies: deps, cpp_args: args, link_args: link_args)
test('profiles', profiles_test)

tci_test = executable('test-tci', 'tests/tci.cpp', link_with: receiver_lib,
                      dependencies: deps, cpp_args: args, link_args: link_args)
test('tci', tci_test, timeout: 20)

spy_server_test = executable('test-spy-server', 'tests/spy_server.cpp', link_with: receiver_lib,
                             dependencies: deps, cpp_args: args, link_args: link_args)
test('spy-server', spy_server_test, timeout: 15)

# An empty plugin path keeps attached radios out of the test.
soapy_sdr_test = executable('test-soapy-sdr', 'tests/soapy_sdr.cpp', link_with: receiver_lib,
                            dependencies: deps, cpp_args: args, link_args: link_args)
test('soapy-sdr', soapy_sdr_test, timeout: 30,
     env: {'SOAPY_SDR_ROOT': meson.current_build_dir() / 'no-soapysdr-modules', 'SOAPY_SDR_PLUGIN_PATH': ''})

waterfall_test = executable('test-waterfall', 'tests/waterfall.cpp', link_with: receiver_lib,
                            dependencies: deps, cpp_args: args, link_args: link_args)
test('waterfall', waterfall_test)

decoder_test = executable('test-decoder', 'tests/decoder.cpp', link_with: receiver_lib,
                          dependencies: deps, cpp_args: args, link_args: link_args)
test('decoder', decoder_test, timeout: 240)

if windows
  n1mm_test = executable('test-n1mm', 'tests/n1mm.cpp', 'src/radio.cpp',
                         dependencies: deps, cpp_args: args, link_args: link_args)
  test('n1mm', n1mm_test)
endif
