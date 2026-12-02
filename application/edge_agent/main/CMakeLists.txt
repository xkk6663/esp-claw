idf_build_get_property(main_all_components BUILD_COMPONENTS)
list(REMOVE_ITEM main_all_components "main")

idf_component_register(
    SRC_DIRS "."
    INCLUDE_DIRS "."
    REQUIRES ${main_all_components}
)
