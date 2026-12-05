add_library(viewmodels STATIC
    src/main_view_model.cpp
    src/maps_view_model.cpp
    include/audiostretch/main_view_model.hpp
    include/audiostretch/maps_view_model.hpp
)
target_include_directories(viewmodels PUBLIC include)
target_link_libraries(viewmodels PUBLIC Qt6::Core Qt6::Gui core PRIVATE services)
set_target_properties(viewmodels PROPERTIES AUTOMOC ON)
titania_set_warnings(viewmodels)
