dream_add_interface(renderer)

# A renderer draws through the graphics interface, draws the game interface's draw lists, and may have
# its picture made larger by an upscaler, and trace rays through a scene that another module keeps.
target_link_libraries(dream_interface_renderer INTERFACE
    dream::interface_ray_scene dream::interface_rhi dream::interface_ui dream::interface_upscaler)
