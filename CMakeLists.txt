cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

# Hidden symbols: mesh_core.c and mesh_chunk.c are also in the modules that read
# the other formats.
add_definitions(-fpic -fvisibility=hidden)

SET(MESH3D_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_mesh3d.c
        ${CMAKE_CURRENT_SOURCE_DIR}/scene_mesh3d.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_scene.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_core.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_chunk.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_load.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_render.c
)

SET(MESH3D_INC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(mesh3d
        "${MESH3D_SRC}"
        ""
        []
        ""
        "${MESH3D_INC}"
        ""
        "1")
