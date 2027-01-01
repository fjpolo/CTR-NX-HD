# CTR-NX: Crash Team Racing (PS1, NTSC-U) nativo para Nintendo Switch (NRO homebrew).
# El juego entero (main.c, unidad única de ctr-native) se compila como C++ de 64 bits (CTR_NATIVE_LP64, Ptr32) y
# la capa Switch (libnx + deko3d) sustituye a SDL3/OpenGL. Se configura dentro de bt4-nx-build:r1 con el toolchain
# Switch.cmake de devkitPro (work/nx-build.sh).
cmake_minimum_required(VERSION 3.21)
project(CTR_NX LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT NINTENDO_SWITCH)
    message(FATAL_ERROR "ctr-nx: configurar con el toolchain Switch.cmake de devkitPro")
endif()

get_filename_component(CTR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CTR_NX_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(CTR_NX_ROOT "sdmc:/switch/ctr-nx" CACHE STRING "Carpeta del juego en la SD")
set(CTR_NX_VERSION "1.1") # versión del port
# Online (salas con Supabase, nx_online.cpp): proyecto «CTR-NX Online» (us-east-1). La clave es la PÚBLICA
# (publishable: segura a la vista; las tablas solo se tocan con las funciones ctr_*). online.ini en la SD la puede cambiar.
set(CTR_NX_SUPABASE_URL "https://aqdhrmuhvgkhxxtyqxvj.supabase.co" CACHE STRING "URL del proyecto de Supabase (https://<id>.supabase.co)")
set(CTR_NX_SUPABASE_KEY "sb_publishable_VLXg91cUHbMO-qy0imVL2A_FiUpw4fm" CACHE STRING "Clave pública (anon / publishable) del proyecto de Supabase")

set(ctr_nx_arch -march=armv8-a+crc+crypto -mtune=cortex-a57 -ffunction-sections -fdata-sections -fno-omit-frame-pointer)

# ------------------------------------------------------------------ shaders (uam) incrustados
find_program(CTR_NX_UAM uam HINTS "${DEVKITPRO}/tools/bin" REQUIRED)
set(sh_src "${CTR_NX_DIR}/shaders")
set(sh_gen "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${sh_gen}")
set(sh_modules)
set(sh_embed)
function(ctr_nx_shader name stage glsl)
    add_custom_command(OUTPUT "${sh_gen}/${name}.dksh"
        COMMAND ${CTR_NX_UAM} -s ${stage} -o "${sh_gen}/${name}.dksh" "${glsl}"
        DEPENDS "${glsl}" VERBATIM)
endfunction()
ctr_nx_shader(psx_vsh vert "${sh_src}/psx_vsh.glsl")
ctr_nx_shader(quad_vsh vert "${sh_src}/quad_vsh.glsl")
ctr_nx_shader(blit_fsh frag "${sh_src}/blit_fsh.glsl")
ctr_nx_shader(ui_vsh vert "${sh_src}/ui_vsh.glsl")
ctr_nx_shader(ui_fsh frag "${sh_src}/ui_fsh.glsl")
ctr_nx_shader(world3d_vsh vert "${sh_src}/world3d_vsh.glsl")
ctr_nx_shader(world3d_fsh frag "${sh_src}/world3d_fsh.glsl")
list(APPEND sh_modules "${sh_gen}/psx_vsh.dksh" "${sh_gen}/quad_vsh.dksh" "${sh_gen}/blit_fsh.dksh" "${sh_gen}/ui_vsh.dksh" "${sh_gen}/ui_fsh.dksh" "${sh_gen}/world3d_vsh.dksh" "${sh_gen}/world3d_fsh.dksh")
list(APPEND sh_embed "kPsxVsh=${sh_gen}/psx_vsh.dksh" "kQuadVsh=${sh_gen}/quad_vsh.dksh" "kBlitFsh=${sh_gen}/blit_fsh.dksh"
     "kUiVsh=${sh_gen}/ui_vsh.dksh" "kUiFsh=${sh_gen}/ui_fsh.dksh"
     "kWorld3dVsh=${sh_gen}/world3d_vsh.dksh" "kWorld3dFsh=${sh_gen}/world3d_fsh.dksh")
foreach(bits 4 8 16 32)
    add_custom_command(OUTPUT "${sh_gen}/psx_fsh${bits}.dksh"
        COMMAND ${CMAKE_COMMAND} -DSRC=${sh_src}/psx_fsh.glsl -DOUT=${sh_gen}/psx_fsh${bits}.glsl -DBITS=${bits}
                -P "${sh_src}/variants.cmake"
        COMMAND ${CTR_NX_UAM} -s frag -o "${sh_gen}/psx_fsh${bits}.dksh" "${sh_gen}/psx_fsh${bits}.glsl"
        DEPENDS "${sh_src}/psx_fsh.glsl" "${sh_src}/variants.cmake" VERBATIM)
    list(APPEND sh_modules "${sh_gen}/psx_fsh${bits}.dksh")
    list(APPEND sh_embed "kPsxFsh${bits}=${sh_gen}/psx_fsh${bits}.dksh")
endforeach()
add_custom_command(OUTPUT "${sh_gen}/nx_dk_shaders.h"
    COMMAND ${CMAKE_COMMAND} "-DITEMS=${sh_embed}" -DOUT=${sh_gen}/nx_dk_shaders.h -P "${sh_src}/embed.cmake"
    DEPENDS ${sh_modules} "${sh_src}/embed.cmake" VERBATIM)
add_custom_target(ctr_nx_shaders DEPENDS "${sh_gen}/nx_dk_shaders.h")

# ------------------------------------------------------------------ el juego (main.c como C++)
add_library(ctr_nx_game OBJECT "${CTR_ROOT}/main.c")
set_source_files_properties("${CTR_ROOT}/main.c" PROPERTIES LANGUAGE CXX)
add_dependencies(ctr_nx_game ctr_nx_shaders)
target_include_directories(ctr_nx_game PRIVATE "${CTR_NX_DIR}/shim" "${CTR_ROOT}/include" "${CTR_ROOT}" "${sh_gen}"
    "${DEVKITPRO}/portlibs/switch/include")
target_compile_definitions(ctr_nx_game PRIVATE CTR_NATIVE CTR_INTERNAL CTR_NATIVE_LP64 CTR_60FPS
    CTR_NATIVE_VERSION="${CTR_NX_VERSION}-nx" CTR_NATIVE_BUILD_ID="ctr-nx" CTR_NX_ROOT="${CTR_NX_ROOT}" CTR_NX_ONLINE)
target_compile_options(ctr_nx_game PRIVATE -x c++ ${ctr_nx_arch} -O2 -fpermissive -fno-strict-aliasing -fwrapv
    -fno-exceptions -fno-rtti -w)

# ------------------------------------------------------------------ capa Switch
add_library(ctr_nx_platform OBJECT
    nx_main.cpp
    nx_sdl.cpp
    nx_threads.cpp
    nx_display.cpp
    nx_disc.cpp nx_autotest.cpp
    nx_menu.cpp nx_update.cpp nx_online.cpp nx_modern_assets.cpp)
add_dependencies(ctr_nx_platform ctr_nx_shaders)
target_include_directories(ctr_nx_platform PRIVATE "${CTR_NX_DIR}" "${CTR_NX_DIR}/shim" "${CTR_NX_DIR}/imgui" "${CTR_ROOT}" "${sh_gen}"
    "${DEVKITPRO}/portlibs/switch/include")
target_compile_definitions(ctr_nx_platform PRIVATE IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_compile_definitions(ctr_nx_platform PRIVATE CTR_NX_ROOT="${CTR_NX_ROOT}" CTR_NX_VERSION="${CTR_NX_VERSION}"
    CTR_NX_SUPABASE_URL="${CTR_NX_SUPABASE_URL}" CTR_NX_SUPABASE_KEY="${CTR_NX_SUPABASE_KEY}")
target_compile_options(ctr_nx_platform PRIVATE ${ctr_nx_arch} -O2 -Wall -Wno-unused-parameter -Wno-sign-compare)

# Menú del port: Dear ImGui 1.92 (MIT, platform/switch/imgui, la misma copia que REO-NX) dibujado con deko3d.
add_library(ctr_nx_imgui OBJECT imgui/imgui.cpp imgui/imgui_draw.cpp imgui/imgui_tables.cpp imgui/imgui_widgets.cpp)
target_include_directories(ctr_nx_imgui PRIVATE "${CTR_NX_DIR}/imgui")
target_compile_definitions(ctr_nx_imgui PRIVATE IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_compile_options(ctr_nx_imgui PRIVATE ${ctr_nx_arch} -O2 -w)

# ------------------------------------------------------------------ ejecutable y NRO
add_executable(ctr_nx $<TARGET_OBJECTS:ctr_nx_platform> $<TARGET_OBJECTS:ctr_nx_game> $<TARGET_OBJECTS:ctr_nx_imgui>)
# El actualizador (nx_update.cpp): libcurl de devkitPro sobre el TLS de libnx (certificados del sistema), como REO-NX.
target_link_libraries(ctr_nx PRIVATE deko3d "${DEVKITPRO}/portlibs/switch/lib/libcurl.a" "${DEVKITPRO}/portlibs/switch/lib/libpng16.a" "${DEVKITPRO}/portlibs/switch/lib/libz.a" nx m)
target_link_options(ctr_nx PRIVATE -Wl,--gc-sections -Wl,--defsym=__executable_start=_start)
set_target_properties(ctr_nx PROPERTIES OUTPUT_NAME ctr_nx SUFFIX ".elf")

set(ctr_nx_icon "${CTR_NX_DIR}/icon.jpg")
nx_generate_nacp(ctr_nx.nacp NAME "Crash Team Racing" AUTHOR "Unknown" VERSION "${CTR_NX_VERSION}")
if(EXISTS "${ctr_nx_icon}")
    nx_create_nro(ctr_nx NACP ctr_nx.nacp ICON "${ctr_nx_icon}" OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ctr-nx.nro")
else()
    nx_create_nro(ctr_nx NACP ctr_nx.nacp OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ctr-nx.nro")
endif()
# Símbolos (direcciones relativas a la imagen) para leer los fallos de runtime.log.
find_program(CTR_NX_NM aarch64-none-elf-nm HINTS "${DEVKITPRO}/devkitA64/bin")
if(CTR_NX_NM)
    add_custom_command(TARGET ctr_nx POST_BUILD
        COMMAND sh -c "'${CTR_NX_NM}' -n -C '$<TARGET_FILE:ctr_nx>' | grep -E '^[0-9a-f]+ [tTwW] ' > '${CMAKE_CURRENT_BINARY_DIR}/ctr-nx.sym'"
        VERBATIM)
endif()
