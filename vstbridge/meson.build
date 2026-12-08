project(
  'vstbridge',
  'cpp',
  version : '5.1.1',
  meson_version : '>=0.56',
  default_options : [
    'warning_level=3',
    'cpp_std=c++2a',
    # Even though Meson will complain that this option does not exist, without
    # this Meson will not apply the above option to native targets
    'build.cpp_std=c++2a',
  ],
)

#
# Build options
#

# In theory vstbridge should compile fine on a 32-bit system, but you will always
# need to pass `-Dbitbridge=true`. We just make sure that we won't build
# any 64-bit binaries in that situation.
is_64bit_system = build_machine.cpu_family() not in ['x86', 'arm']
with_32bit_libraries = (not is_64bit_system) or get_option('build.cpp_args').contains('-m32')
with_bitbridge = get_option('bitbridge')
with_clap = get_option('clap')
with_system_asio = get_option('system-asio')
with_winedbg = get_option('winedbg')
with_vst3 = get_option('vst3')
with_wine_host = get_option('wine-host') == 'winelib'
# The Winelib hosts can only be built on x86 and x86_64. On aarch64 the
# plugin host is an ARM64EC PE executable instead, as Wine does not support
# Winelib ELF executables there. It uses a native unixlib for the Linux APIs.
with_pe_host = get_option('wine-host') == 'pe'
with_64bit_host = with_wine_host and is_64bit_system

if with_wine_host and build_machine.cpu_family() not in ['x86', 'x86_64']
  error('Winelib plugin hosts can only be built on x86 and x86_64. Use \'-Dwine-host=none\' to only build the native plugin libraries.')
endif
if with_bitbridge and not with_wine_host
  error('The \'bitbridge\' option requires \'-Dwine-host=winelib\'.')
endif
if with_bitbridge and get_option('pe-bitbridge')
  error('The \'bitbridge\' and \'pe-bitbridge\' options are mutually exclusive.')
endif
# A PE host built for x86 is the 32-bit bitbridge host, see the `pe-bitbridge`
# option
with_32bit_pe_host = with_pe_host and host_machine.cpu_family() == 'x86'
# A PE host built for plain aarch64 instead of ARM64EC is the native ARM64 host,
# see cross-mingw-aarch64.conf
with_arm64_pe_host = with_pe_host and host_machine.cpu_family() == 'aarch64' and host_machine.cpu() != 'arm64ec'

# Cookies can't be stored correctly when the native host is 32-bit and the
# bridged plugin is 64-bit
if with_clap and with_32bit_libraries and is_64bit_system
  error('CLAP support will not work correctly when using 32-bit vstbridge libraries together with 64-bit host binaries.')
endif

#
# Compiler flags
#

# Depending on the `bitbridge` flag we'll enable building secondary 32-bit
# host applications that can act as a bit bridge for using 32-bit Windows
# plugins in 64-bit Linux VST hosts. The plugin will determine which host
# application to use based on the `.dll` file it's trying to load. This setup is
# necessary until Meson provides a way to have multiple cross-builds for a
# single build directory: https://github.com/mesonbuild/meson/issues/5125

# These variables are used to generate a `config.h` file. The library names will
# be prefixed with `lib` and suffixed with `.so`, and the host names will be
# suffixed with `.exe`.
clap_plugin_name = 'vstbridge-clap'
vst2_plugin_name = 'vstbridge-vst2'
vst3_plugin_name = 'vstbridge-vst3'
host_name_64bit = 'vstbridge-host'
host_name_32bit = 'vstbridge-host-32'
host_name_arm64 = 'vstbridge-host-arm64'

compiler_options = [
  '-fvisibility=hidden',
  '-fvisibility-inlines-hidden',
  # FIXME: Bitsery relies on the definitions from `<cstdint>`, which is no
  #        longer included transitively with GCC 13. This should be removed once
  #        bitsery is updated to support GCC 13.
  '-include',
  'cstdint',
]

# We use an intrinsic to force flush-to-zero. SSE2 is always enabled in x86_64
# CPUs, but when we're compiling the 32-bit bitbridge we need to manually add
# this flag. On ARM the FPCR register is used instead.
if build_machine.cpu_family() in ['x86', 'x86_64']
  compiler_options += '-msse2'
endif

chainloader_compiler_options = [
  # We use our process library for sending notifications from the chainloaders,
  # but we don't need the Asio pipe support there
  '-DWITHOUT_ASIO',
]

# HACK: Some stuff from `windows.h` that we don't need results in conflicting
#       definitions, so we'll try to exclude those bits
wine_compiler_options = [
  '-DNOMINMAX',
  # Since Wine 5.12 any use of attributes (like visibility specifiers, or
  # calling conventions) in templated member or variable types causes a warning
  '-Wno-attributes',
  '-Wno-ignored-attributes',
  # Winsock conflicts with the Posix sockets API. Before Wine 6.8 there was a
  # `WINE_NOWINSOCK` that would exclude just `winsock.h` from `windows.h`, but
  # they got rid of that so we now need to explicitly define the ifdef guards
  '-D__WINE_WINSOCKAPI_STDLIB_H',
  '-D_WINSOCKAPI_',
  # This is only relevant for Wine 6.2, but commit
  # `0c19e2e487d36a89531daf4897c0b6390d82a843`, broke compilation of
  # `shobjidl.h` under C++.
  #
  # https://bugs.winehq.org/show_bug.cgi?id=50670
  '-D__IFileOperation_INTERFACE_DEFINED__',
  # This Wine 6.20 commit `dfdf56fbe47f8ff50ebe533e6d73f2de6546f008` added a
  # bunch of new SAL includes to `windows.h`, which include things like `__in`
  # and `__out`. This breaks libstdc++ compilation since they often use those
  # names for function parameters.
  #
  # https://bugs.winehq.org/show_bug.cgi?id=51919
  '-D__WINE_SAL_H__',
]

# NOTE: GCC doesn't 8-byte align doubles in structs on x86 for ABI-compatibilty
#       reasons, but MSVC++ does. We need to force this same alignment to be
#       ABI-compatible with 32-bit binaries created with MSVC++ on Windows.
wine_32bit_compiler_options = wine_compiler_options + ['-m32', '-malign-double']
wine_64bit_compiler_options = wine_compiler_options + [
  '-m64',
  # The 64-bit Winelib host is a Linux program that calls the Windows plugin's
  # ARA functions and hands it ARA host functions, so those need the Windows x64
  # calling convention. ARA plugins are 64-bit only, so the 32-bit hosts don't
  # use ARA. See `subprojects/packagefiles/ara_api-call.patch`.
  '-DARA_CALL=__attribute__((ms_abi))',
]


# Enable addition assertions on the STL containers during debug builds. Meson
# has a `cpp_debugstl` option, but it's nicer having this automatically tied to
# debug builds.
if get_option('buildtype') == 'debug'
  compiler_options += ['-D_GLIBCXX_DEBUG']
endif

if with_bitbridge
  compiler_options += '-DWITH_BITBRIDGE'
endif

if with_clap
  compiler_options += '-DWITH_CLAP'
endif

# This provides an easy way to start the Wine plugin host using winedbg since it
# can be quite a pain to set up
if with_winedbg
  compiler_options += '-DWITH_WINEDBG'
endif

if with_vst3
  compiler_options += '-DWITH_VST3'
endif

# The PE plugin host is compiled by a MinGW cross compiler, so it gets the
# regular Windows headers and Asio's Windows backend. `-msse2` is left out since
# that's for x86 build machines, and the host may be ARM64EC.
pe_host_compiler_options = [
  '-DVSTBRIDGE_PE_HOST',
  '-DNOMINMAX',
  '-D_WIN32_WINNT=0x0A00',
  # For `localtime_r()` in mingw-w64's `<time.h>`
  '-D_POSIX_THREAD_SAFE_FUNCTIONS',
  # The unixlib argument structs are partially initialized on purpose, the
  # rest is zeroed
  '-Wno-missing-designated-field-initializers',
  # libc++ no longer includes <exception> transitively, which Asio 1.28 and the
  # VST3 SDK rely on
  '-include',
  'exception',
]
foreach option : compiler_options
  if option != '-msse2'
    pe_host_compiler_options += option
  endif
endforeach
# The 32-bit PE host does need it, for the flush-to-zero intrinsics.
#
# It also uses emulated TLS. Some of the `thread_local` serialization buffers
# are 16-byte aligned, and the compiler initializes them with aligned SSE
# stores, but Wine (like Windows) allocates a 32-bit module's TLS block from
# the heap with only 8-byte alignment, ignoring the TLS directory's alignment.
# emutls allocates every variable with its own alignment instead.
if with_32bit_pe_host
  pe_host_compiler_options += ['-msse2', '-femulated-tls']
endif

#
# Wine checks
#

# Meson does not let us set a default cross compiler, which makes sense, but it
# also means that it's easy to forget. This will cause the setup process to
# abort if no cross compiler has been set up.
winelib_check = '''#ifndef __WINE__
#error 1
#endif'''
if with_wine_host and not meson.get_compiler('cpp').compiles(winelib_check)
  error('You need to set up a cross compiler, check the README for compilation instructions.')
endif

pe_check = '''#if !defined(_WIN32) || defined(__WINE__)
#error 1
#endif'''
if with_pe_host and not meson.get_compiler('cpp', native : false).compiles(pe_check)
  error('The PE plugin host needs a MinGW cross compiler, for instance with \'--cross-file cross-arm64ec.conf\'.')
endif

# Wine versions after Wine 5.6 and before 6.0 require a `__cdecl` calling
# convention to be specified on the `main()` functions or else `argc` and `argv`
# will point to the wrong memory. Similarly, with other versions of Wine this
# should _not_ be specified for the same reason. We'll try to figure out the
# current Wine version and add this calling convention based on that. Also,
# printing the configure-time Wine version might be useful in diagnosing build
# issues so we'll do just that.
#
# https://bugs.winehq.org/show_bug.cgi?id=49138
wine_version = run_command(
  'sh', '-c', '''wine --version | grep --only-matching -E '[0-9]+\.[0-9]+(-?rc[0-9]+)?' | head -n1''',
  check : false
)
if not with_wine_host
  message('Not building the Wine plugin host, skipping the Wine version checks')
elif wine_version.returncode() == 0
  wine_version = wine_version.stdout()
  message('Targetting Wine @0@'.format(wine_version))

  # Wine versions below 5.7 will segfault in `CoCreateGuid` which gets called
  # during static initialization. I'm not exactly sure why this is happening,
  # but to prevent this from causing more headaches and confusion in the future
  # we should just immediately error out when building vstbridge's VST3 support
  # with these older Wine versions.
  if wine_version.version_compare('<5.7') and with_vst3
    error('Because of a bug in Wine < 5.7\n' +
          'you cannot build vstbridge with VST3 support using these older Wine versions.\n' +
          'Use the \'-Dvst3=false\' build option to disable VST3 support.\n\n' +
          'https://github.com/robbert-vdh/yabridge/issues/63#issuecomment-757369645')
  endif
  # This version of vstbridge will not work when built against Wine 7.21, 7.22,
  # or 8.0-rc1 because of https://bugs.winehq.org/show_bug.cgi?id=53912. We'll
  # outright prevent building vstbridge with these versions to avoid broken
  # builds. If anyone's reading this because you ran into the error
  # below, either build with Wine 8.0-rc2+, or stick with yabridge 5.0.2 if
  # you're stuck with Wine 7.22.
  # NOTE: Meson considers 8.0 to be below 8.0rc2, so this third check is also
  #       needed
  if wine_version.version_compare('>=7.21') and \
     wine_version.version_compare('<8.0rc2') and \
     wine_version.version_compare('!=8.0')
    error('Building this version of vstbridge against Wine ' + wine_version +
          'would result in nonfunctional binaries. Either build with Wine 8.0-rc2+, ' +
          'or stick with Wine 7.22 using yabridge 5.0.2 if you need compatibility.\n\n' +
          'https://bugs.winehq.org/show_bug.cgi?id=53912')
  endif

  if wine_version.version_compare('>=5.7') and \
     wine_version.version_compare('<6.0')
    message('- Using the cdecl calling convention')
    compiler_options += '-DWINE_USE_CDECL'
  endif
  if wine_version.version_compare('<6.23') and with_winedbg
    message('- Using legacy winedbg argument quoting')
    compiler_options += '-DWINEDBG_LEGACY_ARGUMENT_QUOTING'
  endif
else
  warning('Unable to determine the current Wine version')
endif

#
# Dependencies
#

include_dir = include_directories('src/include', is_system : true)

# These dependencies require separate linking flags for the 32-bit and 64-bit
# versions

# I honestly have no idea what the correct way is to have `dependency()` or
# `compiler.find_dependency()` search for 32-bit versions of libraries when
# cross-compiling. Meson also doesn't seem to respect the default linker
# search path set by the system in `find_library()`. If anyone does know how
# to properly do this, please let me know!
winegcc = meson.get_compiler('cpp', native : false)

if with_64bit_host
  xcb_64bit_dep = dependency('xcb')
endif
if with_32bit_libraries or with_bitbridge
  xcb_32bit_dep = winegcc.find_library('xcb')
endif
if with_pe_host
  # The unixlib links to libxcb. The PE host compiles against the same headers
  # for its xcb thunks, but the system include directory can't be added to a
  # MinGW compiler's search path as a whole, so it gets a directory containing
  # just a link to the xcb headers.
  xcb_native_dep = dependency('xcb', native : true)
  pe_xcb_include_dir = meson.current_build_dir() / 'pe-include'
  run_command(
    'sh', '-c', 'mkdir -p "$1" && ln -sfn "$2" "$1/xcb"', 'sh',
    pe_xcb_include_dir,
    xcb_native_dep.get_variable(pkgconfig : 'includedir') / 'xcb',
    check : true,
  )
endif

# These are all headers-only libraries, and thus won't require separate 32-bit
# and 64-bit versions

# NOTE: The standalone asio library does not come with a pkgconfig or CMake
#       build definition, and Meson thus also won't be able to detect it this
#       way. As a workaround for distro packaging, configuring the project with
#       `-Dsystem-asio=true` will use `<asio.h>` from the standard include
#       directories instead.
if with_system_asio
  if not meson.get_compiler('cpp', native : true).check_header('asio.hpp')
    error('The \'system-asio\' build option was set, but <asio.hpp> was not found')
  endif

  asio_version = meson.get_compiler('cpp', native : true).get_define('ASIO_VERSION', prefix : '#include <asio.hpp>')
  if asio_version.to_int() < 102800
    error('Expected version 1.28.0 of the asio library or higher, found @0@ (MMmmrr)'.format(asio_version))
  endif

  # This is a dummy dependency, since the library is only accessible implicitly through the system include path
  asio_dep = declare_dependency()
else
  asio_dep = dependency('asio', version : '>=1.28.0')
endif
# A system copy of Asio lives in the system include directory, which a MinGW
# cross compiler can't use, so the PE plugin host always uses the subproject
if with_pe_host
  asio_pe_dep = subproject('asio').get_variable('asio_dep')
endif

if meson.version().version_compare('>=0.60')
  # Bitsery's CMake build definition is capitalized for some reason
  bitsery_dep = dependency('bitsery', 'Bitsery', version : '>=5.2.0')
else
  # Mmeson <=0.6.0 didn't support multiple names for a dependency, and since at
  # the moment this is only relevant for packing on Arch btw, it's probably
  # better to remove this conditional later than it is to bump the minimum Meson
  # version now.
  bitsery_dep = dependency('bitsery', version : '>=5.2.0')
endif

# The D-Bus headers are also only accessed through the include path. We don't
# link to libdbus-1 to make soname changes don't completely break vstbridge.
dbus_dep = dependency('dbus-1').partial_dependency(compile_args : true, includes : true)
function2_dep = dependency('function2', version : '>=4.0.0')
ghc_filesystem_dep = dependency('ghc_filesystem', modules : 'ghcFilesystem::ghc_filesystem', version : '>=1.5.0')
threads_dep = dependency('threads')
# Tomlplusplus recently added a shraed library version. We don't want to link to
# that. `compile_library` is deprecated but it (incorrectly) defaults to `true`
# so we can't omit it.
tomlplusplus_dep = dependency('tomlplusplus', version : '>=3.4.0', default_options : ['compile_library=false']).partial_dependency(compile_args : true, includes : true)

dl_dep = declare_dependency(link_args : '-ldl')
rt_dep = declare_dependency(link_args : '-lrt')

wine_ole32_dep = declare_dependency(link_args : '-lole32')
# The SDK includes a comment pragma that would link to this on MSVC
wine_shell32_dep = declare_dependency(link_args : '-lshell32')
# The built in threads dependency does not know how to handle winegcc
wine_threads_dep = declare_dependency(link_args : '-lpthread')
wine_uuid_dep = declare_dependency(link_args : '-luuid')

if with_clap
  clap_dep = dependency('clap', version : ['>=1.1.7', '<1.2'])
endif

# We need to build the VST3 SDK dependencies in tree because Meson won't let us
# build both native, 32-bit cross compiled and 64-bit cross compiled
# dependencies from a (CMake) subproject
if with_vst3
  subdir('src/common/vst3')

  # Celemony's ARA API headers, for bridging ARA2 through VST3
  ara_api_dep = dependency('ara_api', version : '>=2.3.0')
endif

#
# Binaries
#
# The application consists of a plugin (`libvstbridge-{clap,vst2,vst3}.so`) that calls
# a Winelib application (`vstbridge-host{,-32}.exe`) that can host Windows VST2
# and VST3 plugins. These plugins can in turn be loaded from small stub
# libraries dubbed chainloaders to avoid having to copy large plugin libraries
# around. More information about the way these two components work together can
# be found in `docs/architecture.md`.
#

# Generate header files for configuration variables such as the current git tag
# and the name of the host binary
subdir('src/common/config')

# These only contain the definitions for sources and dependencies. It would be
# nice to define the libraries and executables inside of these meson.build
# files, but that will also scatter the build artifacts around in the `build/`
# directory and it's much more convenient having all of the important files
# directory under `build/`.
# https://github.com/mesonbuild/meson/pull/4037
subdir('src/chainloader')
subdir('src/plugin')
subdir('src/wine-host')

shared_library(
  vst2_plugin_name,
  vst2_plugin_sources,
  native : true,
  include_directories : include_dir,
  dependencies : vst2_plugin_deps,
  # NOTE: LTO does not support Winelibs, and it seems to break
  #       `libvstbridge-vst2.so` in Bitwig for some reason. It should be left
  #       turned off for the time being except for on the chainloader
  #       libraries.
  cpp_args : compiler_options,
)
shared_library(
  'vstbridge-chainloader-vst2',
  vst2_chainloader_sources,
  native : true,
  dependencies : chainloader_deps,
  cpp_args : compiler_options + chainloader_compiler_options,
  # LTO is useful here to get rid of unused code
  override_options : ['b_lto=true'],
)

if with_clap
  # This is the CLAP equivalent of `libvstbridge-vst2.so`. The Wine host
  # applications can handle VST2, VST3, and CLAP plugins.
  shared_library(
    clap_plugin_name,
    clap_plugin_sources,
    native : true,
    include_directories : include_dir,
    dependencies : clap_plugin_deps,
    cpp_args : compiler_options,
  )
  shared_library(
    'vstbridge-chainloader-clap',
    clap_chainloader_sources,
    native : true,
    dependencies : clap_chainloader_deps,
    cpp_args : compiler_options + chainloader_compiler_options,
    # See above
    override_options : ['b_lto=true'],
  )
endif

if with_vst3
  # This is the VST3 equivalent of `libvstbridge-vst2.so`. The Wine host
  # applications can handle both VST2, VST3 and CLAP plugins.
  shared_library(
    vst3_plugin_name,
    vst3_plugin_sources,
    native : true,
    include_directories : include_dir,
    dependencies : vst3_plugin_deps,
    cpp_args : compiler_options,
  )
  shared_library(
    'vstbridge-chainloader-vst3',
    vst3_chainloader_sources,
    native : true,
    dependencies : chainloader_deps,
    cpp_args : compiler_options + chainloader_compiler_options,
    # See above
    override_options : ['b_lto=true'],
  )
endif

if with_64bit_host
  executable(
    host_name_64bit,
    host_winelib_sources,
    native : false,
    include_directories : include_dir,
    dependencies : host_64bit_deps,
    cpp_args : compiler_options + wine_64bit_compiler_options,
    link_args : ['-m64', '-lstdc++'],
  )
endif

if with_pe_host
  pe_host_name = host_name_64bit
  if with_32bit_pe_host
    pe_host_name = host_name_32bit
  elif with_arm64_pe_host
    pe_host_name = host_name_arm64
  endif
  executable(
    pe_host_name,
    host_pe_sources,
    native : false,
    include_directories : [include_dir, include_directories('src/wine-host/unixlib/include')],
    dependencies : host_pe_deps,
    # `<windows.h>` would otherwise include the old `<winsock.h>`, which Asio's
    # Windows backend refuses to be combined with. This can't be used for the
    # VST3 SDK, which defines `UNICODE` before including `<windows.h>`.
    cpp_args : pe_host_compiler_options + ['-include', 'winsock2.h', '-I' + pe_xcb_include_dir],
    # Static linking so libc++ and friends don't have to be installed as DLLs
    link_args : ['-static', '-lws2_32', '-lmswsock', '-lole32', '-lshell32', '-luuid'] + (with_32bit_pe_host ? ['-femulated-tls'] : []),
  )
  # Loaded by the host through `MemoryWineLoadUnixLibByName`, see
  # `src/wine-host/unixlib/calls.h`
  shared_library(
    pe_host_name + '-unixlib',
    unixlib_sources,
    native : true,
    name_prefix : '',
    dependencies : [xcb_native_dep],
    cpp_args : compiler_options,
  )
  # The 32-bit host also needs an i386 unixlib for Wine builds that still have a
  # 32-bit Unix side, where it doesn't run in a 64-bit process. libxcb's headers
  # are the same, but it has to link to the i386 library. Wine on aarch64 is
  # always WoW64, so it only needs the unixlib above there.
  if with_32bit_pe_host and build_machine.cpu_family() == 'x86_64'
    shared_library(
      pe_host_name + '-unixlib-i386',
      unixlib_sources,
      native : true,
      name_prefix : '',
      dependencies : [xcb_native_dep.partial_dependency(compile_args : true, includes : true)],
      cpp_args : compiler_options + ['-m32'],
      link_args : ['-m32', '-lxcb'],
    )
  endif
endif

if with_bitbridge
  executable(
    host_name_32bit,
    host_winelib_sources,
    native : false,
    include_directories : include_dir,
    dependencies : host_32bit_deps,
    cpp_args : compiler_options + wine_32bit_compiler_options,
    link_args : ['-m32', '-lstdc++'],
  )
endif
