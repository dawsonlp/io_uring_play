project('io-uring-execution-experiment', 'cpp',
  version : '0.1.0',
  default_options : ['cpp_std=c++26', 'warning_level=3'])

stdexec_dep = subproject('stdexec').get_variable('stdexec_dep')
threads = dependency('threads')

execution_smoke = executable('execution_smoke', 'execution_smoke.cpp',
  dependencies : [stdexec_dep, threads])
test('execution lifecycle', execution_smoke)

liburing = dependency('liburing')
read_smoke = executable('read_smoke', 'read_smoke.cpp',
  dependencies : [stdexec_dep, liburing])
test('single-shot file read', read_smoke)

read_lifecycle = executable('read_lifecycle', 'read_lifecycle.cpp',
  dependencies : [stdexec_dep, liburing, threads],
  link_args : ['-Wl,--wrap=io_uring_submit'])
test('read lifecycle', read_lifecycle)
test('kernel read lifecycle', read_lifecycle, args : ['--kernel'])

allocation_probe = ['-Wl,--wrap=_Znwm']
composition_cpp26 = executable('composition_cpp26', 'composition_cpp26.cpp', 'composition_allocations.cpp',
  dependencies : [stdexec_dep, liburing, threads], link_args : allocation_probe)
test('C++26 read composition', composition_cpp26)

baseline = '../04a_coroutine_io_cpp23'
composition_cpp23 = executable('composition_cpp23', 'composition_cpp23.cpp', 'composition_allocations.cpp',
  baseline / 'src/runtime/awaitable.cpp', baseline / 'src/runtime/executor.cpp',
  include_directories : include_directories(baseline / 'include'),
  dependencies : [liburing, threads], link_args : allocation_probe,
  cpp_args : ['-DIO_URING_ASYNC_TESTING'],  # Match the executor translation unit's header declarations.
  override_options : ['cpp_std=c++23'])
test('C++23 read composition', composition_cpp23)

network_demo = executable('network_demo', 'network_demo.cpp', dependencies : [stdexec_dep, liburing, threads])
network_cpp23 = executable('network_cpp23', 'network_cpp23.cpp',
  baseline / 'src/runtime/awaitable.cpp', baseline / 'src/runtime/executor.cpp',
  include_directories : include_directories(baseline / 'include'),
  dependencies : [liburing, threads], cpp_args : ['-DIO_URING_ASYNC_TESTING'],
  override_options : ['cpp_std=c++23'])
test('bounded TCP echo and streaming', find_program('python3'),
  args : [files('network_integration.py'), network_demo, network_cpp23])

network_progress = executable('network_progress', 'network_progress.cpp',
  dependencies : [stdexec_dep, liburing, threads])
test('partial network and file transfers', network_progress)

kernel_features = executable('kernel_features', 'kernel_features.cpp', dependencies : liburing)
foreach feature : ['multishot-accept', 'provided-buffers', 'multishot-receive',
                   'registered-file', 'registered-buffer', 'batching', 'send-zc']
  test(feature, kernel_features, args : [feature], suite : 'phase6')
endforeach

evaluation_counters = ['composition_allocations.cpp', 'evaluation_submits.cpp']
evaluation_links = allocation_probe + ['-Wl,--wrap=io_uring_submit']
evaluation_cpp26 = executable('evaluation_cpp26', 'evaluation_cpp26.cpp', evaluation_counters,
  dependencies : [stdexec_dep, liburing, threads], link_args : evaluation_links)
evaluation_cpp23 = executable('evaluation_cpp23', 'evaluation_cpp23.cpp', evaluation_counters,
  baseline / 'src/runtime/awaitable.cpp', baseline / 'src/runtime/executor.cpp',
  include_directories : include_directories(baseline / 'include'),
  dependencies : [liburing, threads], cpp_args : ['-DIO_URING_ASYNC_TESTING'],
  link_args : evaluation_links, override_options : ['cpp_std=c++23'])
foreach profile : ['paired', 'uneven']
  foreach engine : ['direct', 'cpp23', 'sender', 'batched']
    test(engine + ' ' + profile, engine == 'cpp23' ? evaluation_cpp23 : evaluation_cpp26,
      args : [engine, profile, '24'], suite : 'phase7')
  endforeach
endforeach
