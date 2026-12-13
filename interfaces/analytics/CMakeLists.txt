dream_add_interface(analytics)

# Uploads go through the platform's HTTP requests.
target_link_libraries(dream_interface_analytics INTERFACE dream::interface_platform)
