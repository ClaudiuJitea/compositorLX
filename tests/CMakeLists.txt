cmake_minimum_required(VERSION 3.24)

find_package(Qt6 REQUIRED COMPONENTS Test)

add_executable(compositor_tests
    TestProjectFormat.cpp
)

target_include_directories(compositor_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(compositor_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(compositor_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)

add_test(NAME compositor_tests COMMAND compositor_tests -platform offscreen)

add_executable(camera_raw_tests
    TestCameraRaw.cpp
)
target_include_directories(camera_raw_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(camera_raw_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(camera_raw_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME camera_raw_tests COMMAND camera_raw_tests -platform offscreen)

add_executable(svg_tests
    TestSvgImport.cpp
)
target_include_directories(svg_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(svg_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(svg_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME svg_tests COMMAND svg_tests -platform offscreen)


add_executable(text_runs_tests
    TestTextRuns.cpp
)
target_include_directories(text_runs_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(text_runs_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(text_runs_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME text_runs_tests COMMAND text_runs_tests -platform offscreen)

add_executable(text_editing_tests
    TestTextEditing.cpp
)
target_include_directories(text_editing_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(text_editing_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(text_editing_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME text_editing_tests COMMAND text_editing_tests -platform offscreen)

add_executable(sync_rendering_tests
    TestSyncRendering.cpp
)
target_include_directories(sync_rendering_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(sync_rendering_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(sync_rendering_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME sync_rendering_tests COMMAND sync_rendering_tests -platform offscreen)

add_executable(dither_tests
    TestDither.cpp
)
target_include_directories(dither_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(dither_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME dither_tests COMMAND dither_tests -platform offscreen)
add_executable(paint_tools_tests
    TestPaintTools.cpp
)
target_include_directories(paint_tools_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(paint_tools_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME paint_tools_tests COMMAND paint_tools_tests -platform offscreen)

add_executable(canvas_ops_tests
    TestCanvasOps.cpp
)
target_include_directories(canvas_ops_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(canvas_ops_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME canvas_ops_tests COMMAND canvas_ops_tests -platform offscreen)
add_executable(selection_tests
    TestSelection.cpp
)
target_include_directories(selection_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(selection_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME selection_tests COMMAND selection_tests -platform offscreen)

add_executable(selection_canvas_tests
    TestSelectionCanvas.cpp
)
target_include_directories(selection_canvas_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(selection_canvas_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME selection_canvas_tests COMMAND selection_canvas_tests -platform offscreen)
add_executable(filters_tests
    TestFilters.cpp
)
target_include_directories(filters_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(filters_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(filters_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME filters_tests COMMAND filters_tests -platform offscreen)
add_executable(paint_audit_tests
    TestPaintAudit.cpp
)
target_include_directories(paint_audit_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(paint_audit_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME paint_audit_tests COMMAND paint_audit_tests -platform offscreen)
add_executable(layers_tests
    TestLayers.cpp
)
target_include_directories(layers_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(layers_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME layers_tests COMMAND layers_tests -platform offscreen)
add_executable(text_layer_tests
    TestTextLayers.cpp
)
target_include_directories(text_layer_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(text_layer_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(text_layer_tests PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
add_test(NAME text_layer_tests COMMAND text_layer_tests -platform offscreen)
add_executable(io_audit_tests
    TestIoAudit.cpp
)
target_include_directories(io_audit_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(io_audit_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(io_audit_tests PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME io_audit_tests COMMAND io_audit_tests -platform offscreen)

# Developer tool (not a test): renders the main window offscreen for UI review.
add_executable(ui_snapshot ../tools/UiSnapshot.cpp)
target_include_directories(ui_snapshot PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(ui_snapshot PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(ui_snapshot PRIVATE COMPOSITOR_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# The README's screenshots (tools/ReadmeShots.cpp).
add_executable(readme_shots ../tools/ReadmeShots.cpp)
target_include_directories(readme_shots PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(readme_shots PRIVATE compositor_ui Qt6::Test)
add_executable(ui_polish_tests
    TestUiPolish.cpp
)
target_include_directories(ui_polish_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(ui_polish_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME ui_polish_tests COMMAND ui_polish_tests -platform offscreen)

add_executable(upstream15_tests TestUpstream15.cpp)
target_link_libraries(upstream15_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(upstream15_tests PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME upstream15_tests COMMAND upstream15_tests -platform offscreen -nocrashhandler)

add_executable(upstream155_tests TestUpstream155.cpp)
target_link_libraries(upstream155_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME upstream155_tests COMMAND upstream155_tests -platform offscreen -nocrashhandler)

add_executable(upstream156_tests TestUpstream156.cpp)
target_link_libraries(upstream156_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME upstream156_tests COMMAND upstream156_tests -platform offscreen -nocrashhandler)

add_executable(upstream158_tests TestUpstream158.cpp)
target_link_libraries(upstream158_tests PRIVATE compositor_ui Qt6::Test ${GIF_LIBRARY})
target_include_directories(upstream158_tests PRIVATE ${GIF_INCLUDE_DIR})
add_test(NAME upstream158_tests COMMAND upstream158_tests -platform offscreen -nocrashhandler)

add_executable(upstream170_tests TestUpstream170.cpp)
target_link_libraries(upstream170_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME upstream170_tests COMMAND upstream170_tests -platform offscreen -nocrashhandler)

add_executable(upstream176_tests TestUpstream176.cpp)
target_link_libraries(upstream176_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(upstream176_tests PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME upstream176_tests COMMAND upstream176_tests -platform offscreen -nocrashhandler)

add_executable(filter_layers_gpu_tests TestFilterLayersGpu.cpp)
target_link_libraries(filter_layers_gpu_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME filter_layers_gpu_tests COMMAND filter_layers_gpu_tests -platform offscreen)

add_executable(rgb_split_gpu_tests TestRgbSplitGpu.cpp)
target_link_libraries(rgb_split_gpu_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME rgb_split_gpu_tests COMMAND rgb_split_gpu_tests)
add_test(NAME rgb_split_no_driver_tests COMMAND rgb_split_gpu_tests --fallback)
set_tests_properties(rgb_split_no_driver_tests PROPERTIES ENVIRONMENT
    "VK_DRIVER_FILES=/nonexistent/compositor-vulkan-icd.json;VK_ICD_FILENAMES=/nonexistent/compositor-vulkan-icd.json")

add_executable(lens_effects_gpu_tests TestLensEffectsGpu.cpp)
target_link_libraries(lens_effects_gpu_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME lens_effects_gpu_tests COMMAND lens_effects_gpu_tests)
add_test(NAME lens_effects_no_driver_tests COMMAND lens_effects_gpu_tests --fallback)
set_tests_properties(lens_effects_no_driver_tests PROPERTIES ENVIRONMENT
    "VK_DRIVER_FILES=/nonexistent/compositor-vulkan-icd.json;VK_ICD_FILENAMES=/nonexistent/compositor-vulkan-icd.json")

add_executable(feature_gpu_tests TestFeatureGpu.cpp)
target_link_libraries(feature_gpu_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME feature_gpu_tests COMMAND feature_gpu_tests)
find_package(Python3 QUIET COMPONENTS Interpreter)

add_executable(gpu_renderer_tests TestGpuRenderer.cpp)
target_link_libraries(gpu_renderer_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME gpu_renderer_tests COMMAND gpu_renderer_tests)
add_test(NAME gpu_renderer_no_driver_tests COMMAND gpu_renderer_tests --fallback)
set_tests_properties(gpu_renderer_no_driver_tests PROPERTIES ENVIRONMENT
    "VK_DRIVER_FILES=/nonexistent/compositor-vulkan-icd.json;VK_ICD_FILENAMES=/nonexistent/compositor-vulkan-icd.json")
if(Python3_Interpreter_FOUND)
    add_test(NAME rendering_shader_source_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/compile-rendering-shader.py" --check)
endif()

add_executable(gpu_benchmark ../tools/GpuBenchmark.cpp)
target_link_libraries(gpu_benchmark PRIVATE compositor_core)

add_executable(gpu_document_tests TestGpuDocument.cpp)
target_link_libraries(gpu_document_tests PRIVATE compositor_core Qt6::Test)
add_test(NAME gpu_document_tests COMMAND gpu_document_tests)

add_executable(gpu_ui_tests TestGpuUi.cpp)
target_link_libraries(gpu_ui_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME gpu_ui_tests COMMAND gpu_ui_tests -platform offscreen)

add_executable(lens_benchmark ../tools/LensBenchmark.cpp)
target_link_libraries(lens_benchmark PRIVATE compositor_core)

add_executable(feature_benchmark ../tools/FeatureBenchmark.cpp)
target_link_libraries(feature_benchmark PRIVATE compositor_ui)

add_executable(tool_smoke_tests
    TestToolSmoke.cpp
)
target_include_directories(tool_smoke_tests PRIVATE ../src ../vendor/compositor-rendering)
target_link_libraries(tool_smoke_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME tool_smoke_tests COMMAND tool_smoke_tests -platform offscreen)

add_executable(upstream193_tests TestUpstream193.cpp)
target_link_libraries(upstream193_tests PRIVATE compositor_ui Qt6::Test PkgConfig::LIBWEBP ZLIB::ZLIB)
target_compile_definitions(upstream193_tests PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME upstream193_tests COMMAND upstream193_tests -platform offscreen -nocrashhandler)

# macOS Compositor 2.0 - 2.2.1: rendering and session, the windows, and movie export, apart so they run side by side.
foreach(part "upstream221_tests TestUpstream221.cpp" "upstream221_ui_tests TestUpstream221Ui.cpp" "movie_export_tests TestMovieExport.cpp" "filter_preview_tests TestFilterPreviews.cpp")
    separate_arguments(part)
    list(GET part 0 name)
    list(GET part 1 source)
    add_executable(${name} ${source})
    target_include_directories(${name} PRIVATE ../src ../vendor/compositor-rendering)
    target_link_libraries(${name} PRIVATE compositor_ui Qt6::Test)
    target_compile_definitions(${name} PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    add_test(NAME ${name} COMMAND ${name} -platform offscreen -nocrashhandler)
endforeach()

# MCP control (mac 1.9.3 CompositorMCP, EditorAutomation, MCPConnect).
add_executable(mcp_tests TestMcp.cpp)
target_link_libraries(mcp_tests PRIVATE compositor_ui Qt6::Test)
target_compile_definitions(mcp_tests PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME mcp_tests COMMAND mcp_tests -platform offscreen -nocrashhandler)

# What a full audit against macOS Compositor 1.9.3 found missing (Export As GIF playback, update checks, placing filter
# points on the canvas, sampling into color pickers, the selection amount panel).
add_executable(parity_audit_tests TestParityAudit.cpp)
target_link_libraries(parity_audit_tests PRIVATE compositor_ui Qt6::Test)
add_test(NAME parity_audit_tests COMMAND parity_audit_tests -platform offscreen -nocrashhandler)
