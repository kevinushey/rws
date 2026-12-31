# Existing paths in an R discovery snapshot, including Windows short
# names, describe the file or directory they resolve to.
function(rws_normalize_r_paths result entries)
  set(normalized "")
  foreach(entry IN LISTS entries)
    if(entry MATCHES "^(R_(EXECUTABLE|HOME|INCLUDE_DIR|LIBRARY):[^=]+=)(.*)$")
      set(prefix "${CMAKE_MATCH_1}")
      set(path "${CMAKE_MATCH_3}")
      # An explicit override can name a file that does not exist. Keep
      # that request, and keep the non-path fields of the snapshot.
      if(EXISTS "${path}")
        get_filename_component(path "${path}" REALPATH)
        set(entry "${prefix}${path}")
      endif()
    endif()
    list(APPEND normalized "${entry}")
  endforeach()
  set("${result}" "${normalized}" PARENT_SCOPE)
endfunction()
