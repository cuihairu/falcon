cmake_minimum_required(VERSION 3.15)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(libfalcon-download VERSION 0.1.0 LANGUAGES CXX)
    find_package(FalconCore CONFIG REQUIRED)
    find_package(FalconProtocols CONFIG REQUIRED)
    set(FALCON_DOWNLOAD_EXPORT_SET FalconDownloadTargets)
else()
    set(FALCON_DOWNLOAD_EXPORT_SET FalconTargets)
endif()

add_library(falcon_download src/download.cpp src/sdk_abi.cpp)
add_library(Falcon::download ALIAS falcon_download)
set_target_properties(falcon_download PROPERTIES EXPORT_NAME download)
target_include_directories(falcon_download
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(falcon_download PUBLIC cxx_std_17)
target_link_libraries(falcon_download PUBLIC Falcon::core Falcon::protocols)

# MOB-006: shared builds export the C ABI symbols explicitly; static builds
# keep FALCON_SDK_API empty so no dllimport is required by C consumers.
if(BUILD_SHARED_LIBS)
    target_compile_definitions(falcon_download PUBLIC FALCON_SDK_SHARED PRIVATE FALCON_SDK_BUILDING)
endif()

include(GNUInstallDirs)
install(TARGETS falcon_download
    EXPORT ${FALCON_DOWNLOAD_EXPORT_SET}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/falcon DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")

if(FALCON_DOWNLOAD_EXPORT_SET STREQUAL "FalconDownloadTargets")
    include(CMakePackageConfigHelpers)
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconDownloadConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/FalconDownloadConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconDownload
    )
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/FalconDownloadConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(EXPORT FalconDownloadTargets
        FILE FalconDownloadTargets.cmake
        NAMESPACE Falcon::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconDownload
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/FalconDownloadConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/FalconDownloadConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconDownload
    )
endif()
