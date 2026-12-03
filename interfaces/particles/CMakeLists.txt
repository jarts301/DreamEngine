dream_add_interface(particles)

# A module that moves particles on the GPU makes its buffers and work through the graphics
# interface (ADR 0066).
target_link_libraries(dream_interface_particles INTERFACE dream::interface_rhi)
