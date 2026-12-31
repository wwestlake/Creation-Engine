# cmake -DCONFIG=<building> -DBUILD_DIR=<tree> -P: a Debug build builds the Release server and stages it as the
# compiler its programs hand FRust scripts to (docs/SCRIPT_COMPILATION.md). Nothing to do in other configurations.
if(NOT CONFIG STREQUAL "Debug")
    return()
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build "${BUILD_DIR}" --config Release --target CreationEngineServer
        -- /m:1 /nologo /v:q /nr:false
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The optimised script compiler (Release CreationEngineServer) did not build.")
endif()
file(COPY "${BUILD_DIR}/CreationEngineServer_artefacts/Release/" DESTINATION "${BUILD_DIR}/script-compiler"
    PATTERN "*.pdb" EXCLUDE PATTERN "*.lib" EXCLUDE PATTERN "*.exp" EXCLUDE PATTERN "script-cache" EXCLUDE)
