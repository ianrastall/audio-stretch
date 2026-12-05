titania_add_app(app
    OUTPUT_NAME AudioStretch
    DISPLAY_NAME "AudioStretch"
    ICON resources/app.ico
    SOURCES main.cpp main_window.cpp main_window.hpp maps_dialog.cpp maps_dialog.hpp widgets.cpp widgets.hpp
)
target_link_libraries(app PRIVATE viewmodels services titania::ui_docking)

# The Rubber Band 4.0.0 R3 manual shown by Help > Rubber Band reference.
qt_add_resources(app reference
    PREFIX /reference
    BASE "${PROJECT_SOURCE_DIR}/docs"
    FILES "${PROJECT_SOURCE_DIR}/docs/rubberband-r3-help.xml"
)
