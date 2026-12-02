# The configure-time checks behind cedar_check_layering(), written so a library built on
# cedar can run them over its own headers too.

# cedar_check_gl_private(<target> <doc>): <target> exports no GL or GLFW link. A static
# library's PRIVATE links appear in the interface as $<LINK_ONLY:...>, which carries no
# include directories or compile usage; a plain entry would.
function(cedar_check_gl_private target doc)
    get_target_property(iface ${target} INTERFACE_LINK_LIBRARIES)
    foreach(dep IN LISTS iface)
        if(dep MATCHES "^(OpenGL::|GLEW::|glfw$)")
            message(FATAL_ERROR "${target} must keep GL and GLFW private; it exports ${dep} (${doc}).")
        endif()
    endforeach()
endfunction()

# cedar_check_public_headers(<name> <dir> <skip> <doc> <roots>...): every header under
# <dir> whose path doesn't match <skip> is public. Walk each one's quoted and angle
# includes transitively through the include roots given and fail on the first path that
# reaches a GL, GLES, OpenGL, GLFW or glad header (GL/glew.h, GL/gl.h, GLFW/glfw3.h, ...),
# or cpp-httplib's. Headers proven clean once are not walked again.
function(cedar_check_public_headers lib lib_dir skip doc)
    set(lib_roots ${ARGN})
    file(GLOB_RECURSE headers RELATIVE "${lib_dir}" CONFIGURE_DEPENDS "${lib_dir}/*.h")
    set(clean "")
    foreach(header IN LISTS headers)
        if(NOT skip STREQUAL "" AND header MATCHES "${skip}")
            continue()
        endif()
        set(visited "")
        _cedar_walk_includes("${lib_dir}/${header}" "${header}" visited "${lib_roots}")
        list(APPEND clean ${visited})
        list(REMOVE_DUPLICATES clean)
    endforeach()
endfunction()

# Depth-first over one file's includes. `chain` is the include path so far, for the
# error message; `visited_var` names the caller's list of files already walked;
# `clean`, `lib` and `doc`, inherited from the caller, hold files already proven
# GL-free and name the library and the doc for the message.
function(_cedar_walk_includes file chain visited_var roots)
    set(visited ${${visited_var}})
    if(file IN_LIST visited OR file IN_LIST clean)
        return()
    endif()
    list(APPEND visited "${file}")
    get_filename_component(dir "${file}" DIRECTORY)
    file(STRINGS "${file}" lines REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
    foreach(line IN LISTS lines)
        string(REGEX MATCH "#[ \t]*include[ \t]*([<\"])([^>\"]+)[>\"]" _ "${line}")
        set(form "${CMAKE_MATCH_1}")
        set(target "${CMAKE_MATCH_2}")
        if(target MATCHES "^(GL|GLES[23]?|OpenGL|GLFW|glad)/" OR target STREQUAL "httplib.h")
            message(FATAL_ERROR "Public ${lib} header reaches <${target}>: ${chain} (${doc}).")
        endif()
        set(candidates "")
        if(form STREQUAL "\"")
            list(APPEND candidates "${dir}/${target}")
        endif()
        foreach(root IN LISTS roots)
            list(APPEND candidates "${root}/${target}")
        endforeach()
        foreach(candidate IN LISTS candidates)
            if(EXISTS "${candidate}" AND NOT IS_DIRECTORY "${candidate}")
                get_filename_component(candidate "${candidate}" ABSOLUTE)
                _cedar_walk_includes("${candidate}" "${chain} -> ${target}" visited "${roots}")
                break()
            endif()
        endforeach()
    endforeach()
    set(${visited_var} ${visited} PARENT_SCOPE)
endfunction()
