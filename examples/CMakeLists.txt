# Falcon Examples

# Simple download example
add_executable(simple_download simple_download.cpp)

# HTTP download test
add_executable(test_http_download test_http_download.cpp)

# aria2 风格下载示例
add_executable(aria2_style_download aria2_style_download.cpp)

# Link against Falcon library
target_link_libraries(simple_download PRIVATE Falcon::protocols Falcon::core)
target_link_libraries(test_http_download PRIVATE Falcon::protocols Falcon::core)
target_link_libraries(aria2_style_download PRIVATE Falcon::protocols Falcon::core)

# Set C++ standard
target_compile_features(simple_download PRIVATE cxx_std_17)
target_compile_features(test_http_download PRIVATE cxx_std_17)
target_compile_features(aria2_style_download PRIVATE cxx_std_17)

# Compiler options
if(MSVC)
    target_compile_options(simple_download PRIVATE /W4)
    target_compile_options(test_http_download PRIVATE /W4)
    target_compile_options(aria2_style_download PRIVATE /W4)
else()
    target_compile_options(simple_download PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_http_download PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(aria2_style_download PRIVATE -Wall -Wextra -Wpedantic)
endif()

# MOB-006: pure C11 ABI consumer (no C++ compiler required on the caller side).
add_executable(sdk_c_abi_example sdk_c_abi/main.c)
set_target_properties(sdk_c_abi_example PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
target_link_libraries(sdk_c_abi_example PRIVATE Falcon::download)
if(MSVC)
    target_compile_options(sdk_c_abi_example PRIVATE /W4)
else()
    target_compile_options(sdk_c_abi_example PRIVATE -Wall -Wextra -Wpedantic -pedantic-errors)
endif()

# SDK-022: in-tree mirrors of the three standalone language/mobile consumers.
# Each links ONLY Falcon::download and writes sdk_link_closure.txt for auditing.
function(falcon_write_sdk_link_closure target)
    set(_queue Falcon::download)
    set(_seen "")
    while(_queue)
        list(POP_FRONT _queue _item)
        if(_item IN_LIST _seen OR NOT TARGET "${_item}")
            continue()
        endif()
        list(APPEND _seen "${_item}")
        get_target_property(_deps "${_item}" INTERFACE_LINK_LIBRARIES)
        if(_deps)
            foreach(_dep IN LISTS _deps)
                if(_dep MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                    list(APPEND _queue "${CMAKE_MATCH_1}")
                elseif(NOT _dep MATCHES "^\\$<")
                    list(APPEND _queue "${_dep}")
                endif()
            endforeach()
        endif()
    endwhile()
    string(REPLACE ";" "\n" _closure_text "${_seen}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${target}_link_closure.txt" "${_closure_text}\n")
endfunction()
falcon_write_sdk_link_closure(sdk_c_abi_example)

add_executable(sdk_minimal_http sdk_minimal_http/main.cpp)
target_link_libraries(sdk_minimal_http PRIVATE Falcon::download)
target_compile_features(sdk_minimal_http PRIVATE cxx_std_17)
falcon_write_sdk_link_closure(sdk_minimal_http)

add_executable(sdk_mobile_capabilities sdk_mobile_capabilities/main.cpp)
target_link_libraries(sdk_mobile_capabilities PRIVATE Falcon::download)
target_compile_features(sdk_mobile_capabilities PRIVATE cxx_std_17)
falcon_write_sdk_link_closure(sdk_mobile_capabilities)

# MED-024: independent video/music integration example comparing direct,
# cached and collaborative (app-scoped Swarm) delivery modes.
if(TARGET Falcon::media)
    add_executable(media_modes_demo media_playback_modes/media_modes_demo.cpp)
    target_link_libraries(media_modes_demo PRIVATE Falcon::media)
    target_compile_features(media_modes_demo PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(media_modes_demo PRIVATE /W4)
    else()
        target_compile_options(media_modes_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    install(TARGETS media_modes_demo
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT examples
    )
endif()

# PLUGCAT-007: independent C11 dynamic protocol provider and host verifier.
# No Falcon C++ library is linked into either binary; the host loads the
# provider at runtime and validates the pure C11 ABI contract.
add_library(protocol_provider_minimal MODULE
    protocol_provider_minimal/minimal_provider.c)
set_target_properties(protocol_provider_minimal PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins")
target_include_directories(protocol_provider_minimal PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/core/include")
target_compile_definitions(protocol_provider_minimal PRIVATE
    FALCON_PP_SHARED FALCON_PP_BUILDING)
if(MSVC)
    target_compile_options(protocol_provider_minimal PRIVATE /W4)
else()
    target_compile_options(protocol_provider_minimal PRIVATE
        -Wall -Wextra -Wpedantic -pedantic-errors)
endif()

add_executable(protocol_provider_host_verify
    protocol_provider_minimal/host_verify.c)
set_target_properties(protocol_provider_host_verify PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
target_include_directories(protocol_provider_host_verify PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/core/include")
if(NOT WIN32)
    target_link_libraries(protocol_provider_host_verify PRIVATE ${CMAKE_DL_LIBS})
endif()
add_dependencies(protocol_provider_host_verify protocol_provider_minimal)
if(MSVC)
    target_compile_options(protocol_provider_host_verify PRIVATE /W4)
else()
    target_compile_options(protocol_provider_host_verify PRIVATE
        -Wall -Wextra -Wpedantic -pedantic-errors)
endif()

# PLUGCAT-008: independent C11 dynamic storage/resource-browser provider.
add_library(resource_browser_provider_minimal MODULE
    resource_browser_provider_minimal/minimal_provider.c)
set_target_properties(resource_browser_provider_minimal PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins")
target_include_directories(resource_browser_provider_minimal PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/core/include")
target_compile_definitions(resource_browser_provider_minimal PRIVATE
    FALCON_RB_SHARED FALCON_RB_BUILDING)
if(MSVC)
    target_compile_options(resource_browser_provider_minimal PRIVATE /W4)
else()
    target_compile_options(resource_browser_provider_minimal PRIVATE
        -Wall -Wextra -Wpedantic -pedantic-errors)
endif()

add_executable(resource_browser_provider_host_verify
    resource_browser_provider_minimal/host_verify.c)
set_target_properties(resource_browser_provider_host_verify PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
target_include_directories(resource_browser_provider_host_verify PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/core/include")
if(NOT WIN32)
    target_link_libraries(resource_browser_provider_host_verify
        PRIVATE ${CMAKE_DL_LIBS})
endif()
add_dependencies(resource_browser_provider_host_verify
    resource_browser_provider_minimal)
if(MSVC)
    target_compile_options(resource_browser_provider_host_verify PRIVATE /W4)
else()
    target_compile_options(resource_browser_provider_host_verify PRIVATE
        -Wall -Wextra -Wpedantic -pedantic-errors)
endif()

# Install examples
install(TARGETS simple_download test_http_download aria2_style_download
        sdk_c_abi_example sdk_minimal_http sdk_mobile_capabilities
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT examples
)
