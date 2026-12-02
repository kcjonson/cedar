find_package(glm CONFIG REQUIRED)

add_library(cedar_core STATIC
    cedar/metrics/SystemResources.cpp
    cedar/utils/Log.cpp
    cedar/utils/LogFile.cpp
    cedar/utils/ResourcePath.cpp
    cedar/utils/Utf8.cpp
)
add_library(cedar::core ALIAS cedar_core)

target_compile_features(cedar_core PUBLIC cxx_std_20)
cedar_strict_floating_point(cedar_core)

# Headers are included as <cedar/...>, so they can't collide with a consumer's own
# math/ or utils/ folders.
target_include_directories(cedar_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)

# utils/Log.h compiles LOG_DEBUG to nothing without it.
target_compile_definitions(cedar_core PUBLIC $<$<CONFIG:Debug,RelWithDebInfo>:DEVELOPMENT_BUILD>)

target_link_libraries(cedar_core PUBLIC glm::glm)
set_target_properties(cedar_core PROPERTIES FOLDER cedar)

cedar_add_tests(core)
