dream_add_interface(upscaler)

# An upscaler draws through the graphics interface.
target_link_libraries(dream_interface_upscaler INTERFACE dream::interface_rhi)
