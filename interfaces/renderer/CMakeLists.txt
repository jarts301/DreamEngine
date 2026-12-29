dream_add_interface(renderer)

# A renderer draws through the graphics interface, draws the game interface's draw lists, and may have
# its picture made larger by an upscaler.
target_link_libraries(dream_interface_renderer INTERFACE
    dream::interface_rhi dream::interface_ui dream::interface_upscaler)
