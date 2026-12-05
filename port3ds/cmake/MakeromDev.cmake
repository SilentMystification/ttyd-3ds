# Runs makerom for a DEV CIA with a title version taken from the build number at BUILD time.
#
# Why: the HOME Menu keeps a cache of each title's SMDH (icon, banner text) and, as far as is known (3dbrew does not
# document it; inferred from the observed behaviour), refreshes it only when the title version changes. A dev CIA
# with a fixed version installed over the old one kept the old icon.
#
# makerom 0.19 (checked with ctrtool on test CIAs) keeps only the major (bits 10-15) and micro (bits 0-3) of the
# version it is given, by -ver or by -major/-minor/-micro alike: the minor field always comes out 0. So the build
# number n (the "#n" of PORT3DS_BUILD_STRING, git rev-list --count) goes in the 10 bits that survive:
#     major = (n >> 4) & 63,  micro = n & 15      i.e. the low 10 bits of n: n % 1024, raw version = major<<10 | micro
# (VERSION_MAJOR is not used). The version wraps every 1024
# builds (it then goes down from 63.0.15 to 0.0.0). Same build number = same version (a repeat
# install of one build); AM refuses that write with "already installed", which devupdate handles. Whether AM accepts
# a lower version at the wrap is not proven; see docs/PORT_3DS_TESTING.md.
#
# Inputs: -DMAKEROM=<path> -DBUILD_HEADER=<port3ds_build.h> -DVERSION_MAJOR=<n>, then "-P this.cmake -- <makerom args>".

file(READ "${BUILD_HEADER}" _hdr)
if(NOT _hdr MATCHES "PORT3DS_BUILD_STRING \"#([0-9]+) ")
    message(FATAL_ERROR "MakeromDev: no build number in ${BUILD_HEADER}")
endif()
set(_n ${CMAKE_MATCH_1})
math(EXPR _low "${_n} & 1023")
math(EXPR _major "${_low} >> 4")
math(EXPR _micro "${_low} & 15")
math(EXPR _ver "(${_major} << 10) | ${_micro}")
message(STATUS "MakeromDev: build #${_n} -> CIA title version ${_major}.0.${_micro} (-ver ${_ver})")

set(_args)
set(_on FALSE)
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_i RANGE 0 ${_last})
    if(_on)
        list(APPEND _args "${CMAKE_ARGV${_i}}")
    elseif(CMAKE_ARGV${_i} STREQUAL "--")
        set(_on TRUE)
    endif()
endforeach()
execute_process(COMMAND "${MAKEROM}" ${_args} -ver ${_ver}
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "makerom failed (${_rc})")
endif()
