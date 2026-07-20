include_guard(GLOBAL)

option(ELYSC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ELYSC_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ELYSC_WARNINGS_AS_ERRORS "Treat first-party warnings as errors" OFF)

if(ELYSC_ENABLE_SANITIZERS AND ELYSC_ENABLE_TSAN)
    message(FATAL_ERROR
        "ELYSC_ENABLE_SANITIZERS and ELYSC_ENABLE_TSAN are mutually exclusive")
endif()

add_library(elysc_project_options INTERFACE)

target_compile_options(elysc_project_options INTERFACE
    -freflection
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Woverloaded-virtual
    -Wnull-dereference
)

if(ELYSC_WARNINGS_AS_ERRORS)
    target_compile_options(elysc_project_options INTERFACE -Werror)
endif()

if(ELYSC_ENABLE_SANITIZERS)
    target_compile_options(elysc_project_options INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer)
    target_link_options(elysc_project_options INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer)
elseif(ELYSC_ENABLE_TSAN)
    target_compile_options(elysc_project_options INTERFACE
        -fsanitize=thread
        -fno-omit-frame-pointer)
    target_link_options(elysc_project_options INTERFACE
        -fsanitize=thread
        -fno-omit-frame-pointer)
endif()
