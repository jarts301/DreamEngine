dream_add_interface(ray_scene)

# The scene is built on the graphics card.
target_link_libraries(dream_interface_ray_scene INTERFACE dream::interface_rhi)
