cmake_minimum_required(VERSION 3.16)
project(sonokids_ui_tests LANGUAGES C CXX ASM)
find_package(JPEG REQUIRED)
set(LV_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE STRING "" FORCE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_DEMOS ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_THORVG_INTERNAL ON CACHE BOOL "" FORCE)
add_subdirectory(../../managed_components/lvgl__lvgl lvgl)
add_executable(ui_tests ../ui_render.cpp ../../components/artwork/jpeg.cpp ../../components/artwork/decode.cpp)
target_include_directories(ui_tests PRIVATE ../../components/model/include
    ../../components/artwork/include ../../components/board/include)
target_compile_features(ui_tests PRIVATE cxx_std_17)
target_link_libraries(ui_tests PRIVATE lvgl)
add_executable(ui_interaction_tests ../ui_interact.cpp ../../components/ui/ui.cpp
    ../../components/ui/fonts/sonokids_text_14.c ../../components/ui/fonts/sonokids_text_16.c
    ../../components/ui/fonts/sonokids_text_18.c ../../components/ui/fonts/sonokids_text_20.c
    ../../components/ui/fonts/sonokids_text_24.c
    ../../components/artwork/jpeg.cpp ../../components/artwork/decode.cpp ../../components/artwork/scaled.cpp)
target_include_directories(ui_interaction_tests PRIVATE support ../../components/model/include
    ../../components/ui/include ../../components/artwork/include ../../components/board/include)
target_compile_features(ui_interaction_tests PRIVATE cxx_std_17)
target_link_libraries(ui_interaction_tests PRIVATE lvgl JPEG::JPEG)
