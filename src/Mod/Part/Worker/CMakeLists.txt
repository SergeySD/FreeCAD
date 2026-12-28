# SPDX-License-Identifier: LGPL-2.1-or-later

# Compile these wrappers into the worker, so that both sides use the same algorithms.
set(offset_fix ${CMAKE_CURRENT_SOURCE_DIR}/../App/BRepOffsetAPI_MakeOffsetFix)
set(occt_algo ${CMAKE_CURRENT_SOURCE_DIR}/../App/OcctAlgo)
set(occt_repair ${CMAKE_CURRENT_SOURCE_DIR}/../App/OcctRepair.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../App/modelRefine.cpp)
set(occt_solids ${CMAKE_CURRENT_SOURCE_DIR}/../App/OcctSolids)
set(surface_algo CurveAlgo.cpp FaceMakerAlgo.cpp ShapeAnalysis_FreeBoundsFix.cpp SurfaceAlgo.cpp WireJoinerCore.cpp)
list(TRANSFORM surface_algo PREPEND ../App/)
set(occt_calls ${CMAKE_CURRENT_SOURCE_DIR}/../App/OcctCalls)
add_library(OcctWorkerProtocol STATIC Protocol.cpp Geometry.cpp ${offset_fix}.cpp ${occt_algo}.cpp ${occt_repair}
    ${occt_solids}.cpp ${surface_algo} CallsWire.cpp ${occt_calls}.cpp
    ../App/OcctProbes.cpp ../App/OcctMesh.cpp ../App/OcctShapeTools.cpp)
target_compile_definitions(OcctWorkerProtocol PRIVATE PartExport=)
target_include_directories(OcctWorkerProtocol PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/src)
target_include_directories(OcctWorkerProtocol SYSTEM PUBLIC ${OCC_INCLUDE_DIR} ${nlohmann_json_INCLUDE_DIRS})
target_include_directories(OcctWorkerProtocol SYSTEM PRIVATE ${Boost_INCLUDE_DIRS})
target_link_directories(OcctWorkerProtocol PUBLIC ${OCC_LIBRARY_DIR})
target_link_libraries(OcctWorkerProtocol PUBLIC ${OCC_LIBRARIES} ${OCC_DEBUG_LIBRARIES})
if(TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(OcctWorkerProtocol PUBLIC nlohmann_json::nlohmann_json)
endif()
# Reconfigure when either end of the wire contract changes.
set(worker_sources Protocol.cpp Protocol.h Geometry.cpp Geometry.h Client.cpp Client.h Main.cpp PartBridge.h ProcessCleanup.h
    ../App/BRepOffsetAPI_MakeOffsetFix.cpp ../App/BRepOffsetAPI_MakeOffsetFix.h
    ../App/OcctAlgo.cpp ../App/OcctAlgo.h
    ../App/OcctRepair.cpp ../App/OcctRepair.h ../App/modelRefine.cpp ../App/modelRefine.h
    ../App/OcctSolids.cpp ../App/OcctSolids.h
    ${surface_algo} ../App/CurveAlgo.h ../App/ShapeAnalysis_FreeBoundsFix.h
    ../App/SurfaceAlgo.h ../App/SurfaceAlgoImpl.h ../App/WireJoinerCore.h
    CallsWire.cpp CallsWire.h ../App/OcctCalls.cpp ../App/OcctCalls.h ../App/OcctProbes.cpp ../App/OcctProbes.h ../App/OcctMesh.cpp ../App/OcctShapeTools.cpp WriteDocument.cpp
    ../../Import/App/DocumentReader.cpp ../../Import/App/DocumentReader.h)
set(worker_hashes "")
foreach(source IN LISTS worker_sources)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(SHA256 "${path}" digest)
    string(APPEND worker_hashes "${digest}")
endforeach()
string(SHA256 worker_id "${worker_hashes}")
target_compile_definitions(OcctWorkerProtocol PRIVATE
    FCOW_BUILD="fcow-1-${worker_id}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}-${CMAKE_SIZEOF_VOID_P}")

# Only the program uses XCAF. Part links the protocol library and must not load it.
add_library(OcctWorkerDocument STATIC WriteDocument.cpp ../../Import/App/DocumentReader.cpp)
target_include_directories(OcctWorkerDocument PUBLIC ${CMAKE_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/src)
target_compile_definitions(OcctWorkerDocument PUBLIC PartExport=)
target_link_libraries(OcctWorkerDocument PUBLIC OcctWorkerProtocol ${OCC_OCAF_LIBRARIES} ${OCC_OCAF_DEBUG_LIBRARIES}
    TKBinXCAF)
add_executable(FreeCADOcctWorker Main.cpp)
target_link_libraries(FreeCADOcctWorker PRIVATE OcctWorkerDocument)
set_target_properties(FreeCADOcctWorker PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_library(OcctWorkerClient STATIC Client.cpp)
target_link_libraries(OcctWorkerClient PUBLIC OcctWorkerProtocol ${QtCore_LIBRARIES})
set_target_properties(OcctWorkerProtocol OcctWorkerClient PROPERTIES POSITION_INDEPENDENT_CODE ON)

# PartDesign resolves the helper relative to App::Application::getHomePath().
if(APPLE)
    set_property(TARGET FreeCADOcctWorker APPEND PROPERTY INSTALL_RPATH "@loader_path/../lib")
endif()
install(TARGETS FreeCADOcctWorker RUNTIME DESTINATION bin COMPONENT OcctWorker)
