# MOB-010: standalone runtime capability consumer for mobile-oriented
# protocol configurations. Builds against an installed Falcon package and
# links ONLY Falcon::download; writes the resolved link closure for auditing.
cmake_minimum_required(VERSION 3.15)
project(falcon_sdk_mobile_capabilities LANGUAGES CXX)

find_package(Falcon CONFIG REQUIRED)

add_executable(sdk_mobile_capabilities main.cpp)
target_link_libraries(sdk_mobile_capabilities PRIVATE Falcon::download)
target_compile_features(sdk_mobile_capabilities PRIVATE cxx_std_17)

set(_closure_queue Falcon::download)
set(_closure_seen "")
while(_closure_queue)
    list(POP_FRONT _closure_queue _target)
    if(_target IN_LIST _closure_seen OR NOT TARGET "${_target}")
        continue()
    endif()
    list(APPEND _closure_seen "${_target}")
    get_target_property(_deps "${_target}" INTERFACE_LINK_LIBRARIES)
    if(_deps)
        foreach(_dep IN LISTS _deps)
            if(_dep MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                list(APPEND _closure_queue "${CMAKE_MATCH_1}")
            elseif(NOT _dep MATCHES "^\\$<")
                list(APPEND _closure_queue "${_dep}")
            endif()
        endforeach()
    endif()
endwhile()
string(REPLACE ";" "\n" _closure_text "${_closure_seen}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sdk_link_closure.txt" "${_closure_text}\n")
