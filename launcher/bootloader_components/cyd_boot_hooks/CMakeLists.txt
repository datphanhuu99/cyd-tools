idf_component_register(SRCS "hooks.c")
# hook là weak: ép linker lấy file này
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bootloader_hooks_include")
