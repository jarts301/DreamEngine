dream_add_interface(renderer)

# A renderer draws through the graphics interface, draws the game interface's draw lists, and may have
# its picture made larger by an upscaler, trace rays through a scene that another module keeps, and
# have pictures made between its frames.
target_link_libraries(dream_interface_renderer INTERFACE
    dream::interface_frame_generation dream::interface_ray_scene dream::interface_rhi
    dream::interface_ui dream::interface_upscaler)
