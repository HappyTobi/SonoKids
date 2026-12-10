idf_component_register(SRCS "content.cpp" "artwork.cpp" INCLUDE_DIRS "include"
    PRIV_REQUIRES lvgl)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
