# Tag queries over CBOT_TAGS (filled by CbotConfig.cmake).
include_guard(GLOBAL)

# cbot_has(<out-var> <tag>...): TRUE when every tag holds ("!tag" = must not hold); no tags = TRUE.
function(cbot_has out)
  set(ok TRUE)
  foreach(tag IN LISTS ARGN)
    if(tag MATCHES "^!(.+)$")
      if(CMAKE_MATCH_1 IN_LIST CBOT_TAGS)
        set(ok FALSE)
      endif()
    elseif(NOT tag IN_LIST CBOT_TAGS)
      set(ok FALSE)
    endif()
  endforeach()
  set(${out} ${ok} PARENT_SCOPE)
endfunction()
