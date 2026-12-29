dream_add_interface(editor_tool)

# A tool shows its options with the debug interface's widgets.
target_link_libraries(dream_interface_editor_tool INTERFACE dream::interface_debug_ui)
