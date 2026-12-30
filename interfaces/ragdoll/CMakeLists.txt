dream_add_interface(ragdoll)
# Its bodies are in the project's physics world.
target_link_libraries(dream_interface_ragdoll INTERFACE dream::interface_physics3d)
