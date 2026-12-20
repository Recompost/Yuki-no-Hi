# ctest setup_no_test_hook: the shipped setups (stillbleed-setup.exe, a
# game's own, D2: yuki-no-hi-setup.exe) and stubs (STILLBLEED.exe, YukiNoHi.exe) are
# built without the test hooks (SETUP_TEST_HOOKS: setup's
# STILLBLEED_TEST_FREE_BYTES, STILLBLEED_TEST_DATA_FAIL; the stub's
# STILLBLEED_TEST_UNINSTALL_KEY, STILLBLEED_TEST_SHORTCUTS), so no environment
# variable can fake the free space, fail a disc's game data, or move the
# Installed apps entry or the shortcuts in a player's install (code review
# D2-2b point 4).
#   cmake -DFILES=<file>;<file> -DHOOKED=<file>;<file> [-DHOOKS=<name>;<name>] -P no_test_hook.cmake
# HOOKED: the test copies built with the hooks (the positive control: the
# strings must be found there, so the check itself is known to work).
# HOOKS: the names to look for (default: setup's two).  Each is looked for
# as narrow text and as UTF-16LE (the stub reads them with _wgetenv(L"...")).
if(NOT HOOKS)
  set(HOOKS STILLBLEED_TEST_FREE_BYTES STILLBLEED_TEST_DATA_FAIL)
endif()

# hit: 1 when file f holds s as bytes or as UTF-16LE (a hex search: a hit
# off a byte boundary is possible in principle and only ever fails safe in
# FILES)
function(file_has f s hit)
  file(READ "${f}" data HEX)
  string(HEX "${s}" h8)
  string(TOLOWER "${h8}" h8)
  string(REGEX REPLACE "(..)" "\\100" h16 "${h8}")
  string(FIND "${data}" "${h8}" p8)
  string(FIND "${data}" "${h16}" p16)
  if(p8 GREATER -1 OR p16 GREATER -1)
    set(${hit} 1 PARENT_SCOPE)
  else()
    set(${hit} 0 PARENT_SCOPE)
  endif()
endfunction()

foreach(f IN LISTS HOOKED)
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "missing: ${f}")
  endif()
  foreach(s IN LISTS HOOKS)
    file_has("${f}" "${s}" hit)
    if(NOT hit)
      message(FATAL_ERROR "${f} is the test copy but does not contain ${s}: the check cannot see the hook")
    endif()
  endforeach()
  message(STATUS "test hooks found in the test copy ${f}")
endforeach()
foreach(f IN LISTS FILES)
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "missing: ${f}")
  endif()
  foreach(s IN LISTS HOOKS)
    file_has("${f}" "${s}" hit)
    if(hit)
      message(FATAL_ERROR "${f} contains a test hook (${s}): build it without SETUP_TEST_HOOKS")
    endif()
  endforeach()
  message(STATUS "no test hook in ${f}")
endforeach()
