option(TABLETENNIS_ENABLE_DECOMP "Compile opt-in native tt-decomp hooks" OFF)
set(TT_DECOMP_DIR "" CACHE PATH "Path to the tt-decomp checkout")
if(NOT TABLETENNIS_ENABLE_DECOMP)
    return()
endif()
if(NOT EXISTS "${TT_DECOMP_DIR}/src/rage/math/ph_math.cpp")
    message(FATAL_ERROR "TABLETENNIS_ENABLE_DECOMP requires TT_DECOMP_DIR pointing to tt-decomp")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(decomp_sources
    "${TT_DECOMP_DIR}/src/rage/math/ph_math.cpp"
    "${TT_DECOMP_DIR}/src/rage/math/mat33.cpp"
    "${TT_DECOMP_DIR}/src/rage/math/swf_matrix.cpp"
    "${TT_DECOMP_DIR}/src/rage/math/mat44.cpp"
    "${TT_DECOMP_DIR}/src/physics/ph_physics.cpp"
    "${TT_DECOMP_DIR}/src/graphics/fx_effects.cpp"
    "${TT_DECOMP_DIR}/src/crt/memory.c")
set(decomp_bridge "${CMAKE_CURRENT_BINARY_DIR}/decomp/bridge.cpp")
add_custom_command(OUTPUT "${decomp_bridge}"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/extract_decomp_bridge.py"
        --root "${TT_DECOMP_DIR}" --output "${decomp_bridge}"
    DEPENDS ${decomp_sources} tools/extract_decomp_bridge.py
    VERBATIM COMMENT "Extracting reviewed tt-decomp function closure")
add_library(tabletennis_decomp STATIC "${decomp_bridge}")
target_include_directories(tabletennis_decomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
# Preserve explicit FMA boundaries, raw aliasing, and overlap load/store order.
target_compile_options(tabletennis_decomp PRIVATE -ffp-contract=off -fno-strict-aliasing -fno-builtin)
target_sources(tabletennis PRIVATE src/decomp/hooks.cpp)
target_link_libraries(tabletennis PRIVATE tabletennis_decomp)
