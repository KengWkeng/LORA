# Additional clean files
cmake_minimum_required(VERSION 3.16)

if("${CONFIG}" STREQUAL "" OR "${CONFIG}" STREQUAL "Release")
  file(REMOVE_RECURSE
  "CMakeFiles\\loraECU_autogen.dir\\AutogenUsed.txt"
  "CMakeFiles\\loraECU_autogen.dir\\ParseCache.txt"
  "loraECU_autogen"
  )
endif()
