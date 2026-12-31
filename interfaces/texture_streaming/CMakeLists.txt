dream_add_interface(texture_streaming)

# Its textures are described as the graphics interface takes them.
target_link_libraries(dream_interface_texture_streaming INTERFACE dream::interface_rhi)
