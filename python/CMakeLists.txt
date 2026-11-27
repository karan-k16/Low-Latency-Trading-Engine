pybind11_add_module(_core MODULE src/bindings.cpp)
target_link_libraries(_core PRIVATE lle::lle)
install(TARGETS _core LIBRARY DESTINATION lle)
