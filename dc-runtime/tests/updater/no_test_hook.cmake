# ctest updater_no_test_hook: the game and the runtime are built without the
# updater's test hook (STILLBLEED_UPDATER_TEST), so no environment variable
# can point an installed game's updater at another origin or plain HTTP.
#   cmake -DFILES=<file>;<file> -P no_test_hook.cmake
# Positive control: the hook's strings must be in test_updater (checked by
# the build: test_update_flow uses them).
foreach(f IN LISTS FILES)
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "missing: ${f}")
  endif()
  foreach(s STILLBLEED_UPDATE_TEST_API STILLBLEED_UPDATE_TEST_STATE STILLBLEED_UPDATE_TEST_REPO updater_test_fetch)
    file(STRINGS "${f}" hits REGEX "${s}" LIMIT_COUNT 1)
    if(hits)
      message(FATAL_ERROR "${f} contains the updater's test hook (${s}): build it without STILLBLEED_UPDATER_TEST")
    endif()
  endforeach()
  message(STATUS "no test hook in ${f}")
endforeach()
