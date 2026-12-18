cmake_minimum_required(VERSION 3.15)
project(libfalcon-scheduler VERSION 0.1.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

add_library(falcon_scheduler src/scheduler.cpp)
add_library(Falcon::scheduler ALIAS falcon_scheduler)
set_target_properties(falcon_scheduler PROPERTIES EXPORT_NAME scheduler)
target_compile_features(falcon_scheduler PUBLIC cxx_std_17)
target_include_directories(falcon_scheduler PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(falcon_scheduler PUBLIC Threads::Threads)

include(GNUInstallDirs)
install(TARGETS falcon_scheduler EXPORT FalconSchedulerTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT FalconSchedulerTargets NAMESPACE Falcon::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconScheduler)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/FalconSchedulerConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/FalconSchedulerConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconScheduler
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/FalconSchedulerConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/FalconSchedulerConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/FalconSchedulerConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconScheduler
)
