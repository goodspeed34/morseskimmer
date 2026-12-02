project('Morse Skimmer', 'c', 'cpp', version: '0.1.0', license: 'GPL-3.0-or-later',
        meson_version: '>=0.63', default_options: ['cpp_std=c++17', 'warning_level=3'])

if host_machine.system() != 'windows'
  error('Morse Skimmer requires Windows.')
endif

cpp = meson.get_compiler('cpp')
windows = import('windows')
decoder = subproject('libmorsedec',
                     default_options: ['tools=disabled', 'parallel=disabled', 'default_library=static'])
version = configuration_data()
version.set('PROJECT_VERSION', meson.project_version())
parts = meson.project_version().split('.')
version.set('PROJECT_VERSION_MAJOR', parts[0])
version.set('PROJECT_VERSION_MINOR', parts[1])
version.set('PROJECT_VERSION_PATCH', parts[2])
configure_file(input: 'src/version.h.in', output: 'version.h', configuration: version)
resources = windows.compile_resources('src/resources.rc', include_directories: include_directories('.'))
winlibs = []
foreach name : ['comctl32', 'winmm', 'ws2_32', 'winhttp', 'shell32', 'gdi32', 'ole32', 'oleaut32', 'uuid']
  winlibs += cpp.find_library(name)
endforeach

executable('MorseSkimmer', 'src/main.cpp', 'src/radio.cpp', 'src/receiver.cpp', resources,
           include_directories: include_directories('.'),
           cpp_args: ['-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
                      '-DWINVER=0x0601', '-D_WIN32_WINNT=0x0601'],
           link_args: ['-municode'] + (cpp.get_id() == 'gcc' ? ['-static-libgcc', '-static-libstdc++'] : []),
           dependencies: winlibs + [decoder.get_variable('morsedec_dep')],
           win_subsystem: 'windows,6.01', install: true)
