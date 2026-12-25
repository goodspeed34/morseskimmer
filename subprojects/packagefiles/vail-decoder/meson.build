project('vail-decoder', 'c', version: '0.2.0', license: 'GPL-3.0-or-later',
        meson_version: '>=0.63', default_options: ['c_std=c99', 'warning_level=2'])
cc = meson.get_compiler('c')
sources = files('src/fe.c', 'src/iq.c', 'src/filt.c', 'src/sigext.c', 'src/seg.c', 'src/sta.c', 'src/spd.c',
                'src/cvd.c', 'src/chr.c', 'src/wrd.c', 'src/msg.c', 'src/sig.c', 'src/bcm.c', 'src/api.c',
                'src/jbm.c', 'src/jch.c', 'src/jsd.c', 'src/lng.c')
lib = static_library('vail', sources, dependencies: cc.find_library('m', required: false),
                     c_args: ['-D_DEFAULT_SOURCE'] + cc.get_supported_arguments('-Wno-unused-parameter'))
vail_dep = declare_dependency(link_with: lib, include_directories: include_directories('src'),
                              dependencies: cc.find_library('m', required: false))
