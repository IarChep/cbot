# One include for any project built on cbot (the library itself or a bot using it):
# options + tags, cbot_add()/cbot_test()/cbot_find(), language level, flags and the std module.
# A bot includes this before add_subdirectory(<lib>) so its own targets get the same settings;
# the library then inherits them instead of configuring twice.
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/CbotConfig.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/CbotTargets.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/CbotToolchain.cmake)
