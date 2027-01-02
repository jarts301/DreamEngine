dream_add_interface(frame_generation)

# It draws through the graphics interface.
target_link_libraries(dream_interface_frame_generation INTERFACE dream::interface_rhi)
