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

# Install examples
install(TARGETS simple_download test_http_download aria2_style_download sdk_c_abi_example
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT examples
)
