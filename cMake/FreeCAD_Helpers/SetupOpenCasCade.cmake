macro(SetupOpenCasCade)
    find_package(OCC 8.0)
    if(NOT OCC_FOUND)
        message(FATAL_ERROR "================================================================\n"
                            "OpenCASCADE 8.0 or newer not found!\n"
                            "================================================================\n")
    endif()
endmacro()
