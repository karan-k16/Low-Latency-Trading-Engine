include(CheckCXXCompilerFlag)

add_library(lle_compile_options INTERFACE)

target_compile_options(lle_compile_options INTERFACE
  -Wall -Wextra -Wpedantic
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-gnu-zero-variadic-macro-arguments>
  $<$<CONFIG:Release>:-O3>
  $<$<CONFIG:RelWithDebInfo>:-O3 -fno-omit-frame-pointer>)

if(LLE_NATIVE)
  check_cxx_compiler_flag("-march=native" LLE_HAS_MARCH_NATIVE)
  check_cxx_compiler_flag("-mcpu=native" LLE_HAS_MCPU_NATIVE)
  if(LLE_HAS_MARCH_NATIVE)
    target_compile_options(lle_compile_options INTERFACE -march=native)
  elseif(LLE_HAS_MCPU_NATIVE)
    target_compile_options(lle_compile_options INTERFACE -mcpu=native)
  endif()
endif()

if(LLE_PROFILE_FRAMES)
  target_compile_definitions(lle_compile_options INTERFACE LLE_PROFILE_FRAMES=1)
  target_compile_options(lle_compile_options INTERFACE -fno-inline-functions -fno-optimize-sibling-calls)
endif()

if(LLE_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT LLE_IPO_OK OUTPUT LLE_IPO_MSG)
  if(LLE_IPO_OK)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  else()
    message(WARNING "LTO not supported: ${LLE_IPO_MSG}")
  endif()
endif()

if(LLE_SANITIZE)
  target_compile_options(lle_compile_options INTERFACE
    -fsanitize=${LLE_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(lle_compile_options INTERFACE -fsanitize=${LLE_SANITIZE})
endif()
