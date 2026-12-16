dream_add_interface(online_services)

# Services are reached through the platform's HTTP requests.
target_link_libraries(dream_interface_online_services INTERFACE dream::interface_platform)
