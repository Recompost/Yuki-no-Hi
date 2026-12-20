# The game's ARM7 sound driver (docs/DEVELOPING.md, "Configuring a game").
#
# <game config>/arm7_driver.txt names it, relative to extracted/files/
# (Illbleed: AMAZON/MANATEE.DRV, D2: DOLPHIN.DRV).  arm7_driver_want() reads
# that name; arm7_driver_check() fails the configure when ARM7_DRIVER is a
# file of another name (a D2 build once took Illbleed's MANATEE.DRV, the old
# default, and nothing said so: its sound driver was then only interpreted).
#
# Script mode, for the ctest arm7_driver_check_*:
#   cmake -DGAME_CONFIG_DIR=<dir> -DARM7_DRIVER=<file> -P cmake/arm7_driver.cmake

function(arm7_driver_want config_dir out_var)
  if(NOT EXISTS "${config_dir}/arm7_driver.txt")
    message(FATAL_ERROR "${config_dir}/arm7_driver.txt is missing: name the game's ARM7 driver there "
                        "(relative to extracted/files/)")
  endif()
  file(STRINGS "${config_dir}/arm7_driver.txt" _lines REGEX "^[^#]")
  list(GET _lines 0 _want)
  string(STRIP "${_want}" _want)
  set(${out_var} "${_want}" PARENT_SCOPE)
endfunction()

function(arm7_driver_check config_dir driver game)
  arm7_driver_want("${config_dir}" _want)
  get_filename_component(_have_name "${driver}" NAME)
  get_filename_component(_want_name "${_want}" NAME)
  string(TOUPPER "${_have_name}" _have_up)
  string(TOUPPER "${_want_name}" _want_up)
  if(NOT _have_up STREQUAL _want_up)
    message(FATAL_ERROR "ARM7_DRIVER=${driver} is not this game's driver: GAME='${game}' needs ${_want_name} "
                        "(${config_dir}/arm7_driver.txt). Pass -DARM7_DRIVER=<extracted>/files/${_want}, or "
                        "delete ARM7_DRIVER from CMakeCache.txt.")
  endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  arm7_driver_check("${GAME_CONFIG_DIR}" "${ARM7_DRIVER}" "${GAME}")
  message(STATUS "ARM7_DRIVER ${ARM7_DRIVER}: the game's driver")
endif()
