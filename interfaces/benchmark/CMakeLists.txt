dream_add_interface(benchmark)

# A module measures the GPU by drawing with the graphics interface (ADR 0105).
target_link_libraries(dream_interface_benchmark INTERFACE dream::interface_rhi)
