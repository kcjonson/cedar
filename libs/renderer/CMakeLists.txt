find_package(OpenGL REQUIRED)
find_package(GLEW REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(NanoSVG CONFIG REQUIRED)
find_package(Stb REQUIRED)

add_library(cedar_renderer STATIC
    cedar/primitives/Primitives.cpp
    cedar/primitives/BatchRenderer.cpp
    cedar/primitives/MaskImage.cpp
    cedar/primitives/BoundaryLoops.cpp
    cedar/primitives/Stroke.cpp
    cedar/font/FontRenderer.cpp
    cedar/stb_image.cpp
    cedar/PngEncoder.cpp
    cedar/metrics/MetricsCollector.cpp
    cedar/metrics/PerformanceMetrics.cpp
    cedar/metrics/GPUTimer.cpp
    cedar/metrics/GPUFrameTimer.cpp
    cedar/vector/Tessellator.cpp
    cedar/vector/Bezier.cpp
    cedar/vector/SVGLoader.cpp
    cedar/vector/MeshBounds.cpp
    cedar/vector/tess/Predicates.cpp
    cedar/vector/tess/Mesh.cpp
    cedar/vector/tess/PriorityQueue.cpp
    cedar/vector/tess/Dict.cpp
    cedar/vector/tess/Sweep.cpp
    cedar/vector/tess/Triangulate.cpp
    cedar/backend/NullBackend.cpp
    cedar/backend/gl/GLBackend.cpp
    cedar/backend/gl/Shader.cpp
    cedar/backend/gl/ShaderLoader.cpp
    cedar/backend/gl/ShaderPreprocessor.cpp
    cedar/resources/RenderTarget.cpp
    cedar/resources/TileTextureAtlas.cpp
    cedar/resources/TilePatternBaker.cpp
    cedar/resources/TileAtlasBuilder.cpp
    cedar/CoordinateSystem/CoordinateSystem.cpp
)
add_library(cedar::renderer ALIAS cedar_renderer)

target_compile_features(cedar_renderer PUBLIC cxx_std_20)
cedar_strict_floating_point(cedar_renderer)

target_include_directories(cedar_renderer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${Stb_INCLUDE_DIR}
)

# GL and GLEW stay private: no public header names them (cedar_check_layering).
target_link_libraries(cedar_renderer
    PUBLIC
        cedar::core
        glm::glm
    PRIVATE
        OpenGL::GL
        GLEW::GLEW
        NanoSVG::nanosvg             # SVGLoader.cpp and TilePatternBaker.cpp only
        nlohmann_json::nlohmann_json # FontRenderer.cpp parses the atlas JSON
)
set_target_properties(cedar_renderer PROPERTIES FOLDER cedar)

# The base shader's assembler, the build-time tool behind cedar_base_shader()
# (docs/shader-hooks.md). No GL and no renderer: it reads GLSL and writes GLSL and C++.
add_library(cedar_shader_assembly STATIC cedar/assembler/BaseShaderAssembler.cpp)
target_compile_features(cedar_shader_assembly PUBLIC cxx_std_20)
target_include_directories(cedar_shader_assembly PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
add_executable(cedar_shader_assembler cedar/assembler/Main.cpp)
target_link_libraries(cedar_shader_assembler PRIVATE cedar_shader_assembly)
set_target_properties(cedar_shader_assembly cedar_shader_assembler PROPERTIES FOLDER cedar)

# The SVG markup scanner and the art step behind cedar_art(), also GL-free.
add_library(cedar_svg_build STATIC cedar/vector/SvgMarkup.cpp cedar/vector/ArtBuild.cpp)
add_library(cedar::svg_build ALIAS cedar_svg_build)
target_compile_features(cedar_svg_build PUBLIC cxx_std_20)
target_include_directories(cedar_svg_build PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
add_executable(cedar_art_tool cedar/tools/ArtMain.cpp)
target_link_libraries(cedar_art_tool PRIVATE cedar_svg_build)
set_target_properties(cedar_svg_build cedar_art_tool PROPERTIES FOLDER cedar)

cedar_add_tests(renderer)
if(TARGET cedar_renderer_tests)
    # The GL tests open a hidden GLFW window for their context.
    find_package(glfw3 CONFIG REQUIRED)
    target_link_libraries(cedar_renderer_tests PRIVATE OpenGL::GL GLEW::GLEW glfw cedar_shader_assembly cedar_svg_build)
    target_include_directories(cedar_renderer_tests PRIVATE ${Stb_INCLUDE_DIR})
    cedar_base_shader(cedar_renderer_tests)
    cedar_base_shader(cedar_renderer_tests HOOKS tests/hooks NAMESPACE offset_hook_shader HEADER generated/OffsetHookShader.h)
    cedar_base_shader(cedar_renderer_tests HOOKS tests/stretch_hooks NAMESPACE stretch_hook_shader HEADER generated/StretchHookShader.h)
    cedar_base_shader(cedar_renderer_tests HOOKS tests/fill_hooks NAMESPACE stripes_shader HEADER generated/StripesShader.h)
    cedar_art(cedar_renderer_tests tests/art NAMESPACE test_art HEADER generated/TestArt.h)
    add_test(
        NAME cedar_art_refuses_a_filter_naming_its_file_line_and_element
        COMMAND cedar_art_tool ${CMAKE_CURRENT_SOURCE_DIR}/tests/art_refused refused Refused.h
                ${CMAKE_CURRENT_BINARY_DIR}/cedar_art/refused/Refused.h ${CMAKE_CURRENT_BINARY_DIR}/cedar_art/refused/Refused.cpp
    )
    set_tests_properties(
        cedar_art_refuses_a_filter_naming_its_file_line_and_element PROPERTIES PASS_REGULAR_EXPRESSION "glow\\.svg:4: <filter> "
    )
endif()
