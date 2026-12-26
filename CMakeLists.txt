cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(MESH3D_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_mesh3d.c
        ${CMAKE_CURRENT_SOURCE_DIR}/scene_mesh3d.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_scene.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_load.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_gltf.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_3mf.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_fbx.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_las.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_e57.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_usd.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_cif.c
        ${CMAKE_CURRENT_SOURCE_DIR}/usd_layer.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_zip.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_image.c
        ${CMAKE_CURRENT_SOURCE_DIR}/mesh_render.c
)

# cgltf, stb_image and ufbx are single files, in include/.
SET(MESH3D_LIBS)

SET(MESH3D_INC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(mesh3d
        "${MESH3D_SRC}"
        "${MESH3D_LIBS}"
        []
        ""
        "${MESH3D_INC}"
        ""
        "1")
