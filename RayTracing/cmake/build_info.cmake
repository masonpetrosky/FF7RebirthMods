# Writes build_info.h (OUT) with the commit the add-on is built from, "+" after it when src/ differs from that commit,
# so that the add-on's log names its build. The file is rewritten only when that changes (no rebuild otherwise).
# Run by the build_info target: cmake -DSOURCE_DIR=<repository> -DOUT=<header> -P build_info.cmake
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${SOURCE_DIR} OUTPUT_VARIABLE commit
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git diff --quiet HEAD -- src WORKING_DIRECTORY ${SOURCE_DIR} RESULT_VARIABLE changed ERROR_QUIET)
if(NOT commit)
  set(commit "unknown")
elseif(changed)
  set(commit "${commit}+")
endif()
set(text "// Written by cmake/build_info.cmake.\n#pragma once\n#define FF7RT_COMMIT \"${commit}\"\n")
set(old "")
if(EXISTS ${OUT})
  file(READ ${OUT} old)
endif()
if(NOT old STREQUAL text)
  file(WRITE ${OUT} "${text}")
endif()
