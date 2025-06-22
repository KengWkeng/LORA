# Additional clean files
cmake_minimum_required(VERSION 3.16)

if("${CONFIG}" STREQUAL "" OR "${CONFIG}" STREQUAL "Release")
  file(REMOVE_RECURSE
  "CMakeFiles\\loraGC_autogen.dir\\AutogenUsed.txt"
  "CMakeFiles\\loraGC_autogen.dir\\ParseCache.txt"
  "loraGC_autogen"
  )
endif()
