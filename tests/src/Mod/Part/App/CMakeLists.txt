# SPDX-License-Identifier: LGPL-2.1-or-later

add_executable(Part_tests_run
        Attacher.cpp
        AttachExtension.cpp
        BRepMesh.cpp
        BSplineCurveBiArcs.cpp
        FaceMakerBullseye.cpp
        FaceMakerUnified.cpp
        FeatureChamfer.cpp
        FeatureCompound.cpp
        FeatureExtrusion.cpp
        FeatureFillet.cpp
        FeatureMirroring.cpp
        FeatureOffset.cpp
        FeaturePartBoolean.cpp
        FeaturePartCommon.cpp
        FeaturePartCut.cpp
        FeaturePartFuse.cpp
        FeatureRevolution.cpp
        FuzzyBoolean.cpp
        Geometry.cpp
        LinkArrayPolar.cpp
        ModelRefine.cpp
        OcctCalls.cpp
        OcctFaultHandler.cpp
        OcctSolids.cpp
        PartFeature.cpp
        PartFeatures.cpp
        PartTestHelpers.cpp
        PreviewExtension.cpp
        PropertyLinkElementReferences.cpp
        PropertyTopoShape.cpp
        Tools.cpp
        TopoDS_Shape.cpp
        TopoShape.cpp
        TopoShapeCache.cpp
        TopoShapeExpansion.cpp
        TopoShapeFilletRoundTrip.cpp
        TopoShapeMakeElementRefine.cpp
        TopoShapeMakeShapeWithElementMap.cpp
        TopoShapeMapper.cpp
        TopoShapeMakeShape.cpp
        WireJoiner.cpp
)

set(PartTestData_Files
        brepfiles/countersink_cone.brep
        brepfiles/cylinder1.brep
        brepfiles/helix1.brep
        brepfiles/unorientableSolid.brep
)

ADD_CUSTOM_TARGET(PartTestData ALL
        SOURCES ${PartTestData_Files}
)

fc_target_copy_resource(PartTestData
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_BINARY_DIR}/tests
        ${PartTestData_Files})

configure_file(
    ${CMAKE_SOURCE_DIR}/src/Mod/PartDesign/PartDesignTests/Fixtures/oversized-fillet-25134.brep
    ${CMAKE_BINARY_DIR}/tests/brepfiles/oversized-fillet-25134.brep
    COPYONLY
)

if(TARGET FreeCADOcctWorker)
    target_link_libraries(Part_tests_run OcctWorkerClient)
    target_compile_definitions(Part_tests_run PRIVATE
        FCOW_TEST_PROGRAM="$<TARGET_FILE:FreeCADOcctWorker>")
    add_dependencies(Part_tests_run FreeCADOcctWorker)
    # The default policy skips the tests of the local fillet and chamfer guards.
    add_test(NAME OcctFaultHandlerLocal COMMAND Part_tests_run --gtest_filter=OcctFaultHandlerTest.*)
    set_tests_properties(OcctFaultHandlerLocal PROPERTIES
        ENVIRONMENT "FREECAD_OCCT_WORKER=off"
        FAIL_REGULAR_EXPRESSION "SKIPPED;FAILED;Running 0 tests")

    add_test(NAME OcctSolidsLocal COMMAND Part_tests_run --gtest_filter=OcctSolids.*)
    set_tests_properties(OcctSolidsLocal PROPERTIES ENVIRONMENT "FREECAD_OCCT_WORKER=off"
        FAIL_REGULAR_EXPRESSION "FAILED;Running 0 tests")

    add_executable(OcctWorkerFaultFixture OcctWorkerFaultFixture.cpp)
    target_include_directories(OcctWorkerFaultFixture PRIVATE ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker)
    target_link_libraries(OcctWorkerFaultFixture PRIVATE OcctWorkerProtocol)
    add_executable(OcctWorkerRuleFixture OcctWorkerRuleFixture.cpp)
    target_include_directories(OcctWorkerRuleFixture PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/src)
    target_include_directories(OcctWorkerRuleFixture SYSTEM PRIVATE ${Boost_INCLUDE_DIRS})
    target_compile_definitions(OcctWorkerRuleFixture PRIVATE PartExport=)
    target_link_libraries(OcctWorkerRuleFixture PRIVATE OcctWorkerProtocol)
    add_executable(OcctWorkerCallFixture OcctWorkerCallFixture.cpp)
    target_include_directories(OcctWorkerCallFixture PRIVATE ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker)
    target_link_libraries(OcctWorkerCallFixture PRIVATE OcctWorkerProtocol)
    add_executable(OcctWorkerWatchdogFixture OcctWorkerWatchdogFixture.cpp
        ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker/Main.cpp)
    target_include_directories(OcctWorkerWatchdogFixture PRIVATE ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker)
    target_link_libraries(OcctWorkerWatchdogFixture PRIVATE OcctWorkerDocument)
    add_executable(OcctWorker_tests_run OcctWorker.cpp)
    target_include_directories(OcctWorker_tests_run PRIVATE ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker)
    target_link_libraries(OcctWorker_tests_run PRIVATE OcctWorkerClient GTest::gtest_main)
    target_compile_definitions(OcctWorker_tests_run PRIVATE
        WORKER_PATH="$<TARGET_FILE:FreeCADOcctWorker>"
        FIXTURE_PATH="$<TARGET_FILE:OcctWorkerFaultFixture>"
        BREP_PATH="${CMAKE_BINARY_DIR}/tests/brepfiles/oversized-fillet-25134.brep")
    add_dependencies(OcctWorker_tests_run FreeCADOcctWorker OcctWorkerFaultFixture OcctWorkerRuleFixture
        OcctWorkerCallFixture OcctWorkerWatchdogFixture)
    add_test(NAME OcctWorker COMMAND OcctWorker_tests_run)
    add_executable(OcctWorkerShutdown OcctWorkerShutdown.cpp)
    target_include_directories(OcctWorkerShutdown PRIVATE ${CMAKE_SOURCE_DIR}/src/Mod/Part/Worker)
    target_link_libraries(OcctWorkerShutdown PRIVATE OcctWorkerClient)
    add_dependencies(OcctWorkerShutdown OcctWorkerFaultFixture)
    add_test(NAME OcctWorkerExit COMMAND OcctWorkerShutdown "$<TARGET_FILE:OcctWorkerFaultFixture>")
    set_tests_properties(OcctWorkerExit PROPERTIES TIMEOUT 15)
    add_test(NAME OcctWorkerWatchdog
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OcctWorkerWatchdog.py"
                "$<TARGET_FILE:FreeCADOcctWorker>" "$<TARGET_FILE:OcctWorkerWatchdogFixture>"
                "$<TARGET_FILE:OcctWorkerFaultFixture>")
    set_tests_properties(OcctWorkerWatchdog PROPERTIES TIMEOUT 80 LABELS "Slow")
    add_test(NAME OcctWorkerIdle
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OcctWorkerWatchdog.py"
                --idle "$<TARGET_FILE:FreeCADOcctWorker>" "$<TARGET_FILE:OcctWorkerFaultFixture>")
    set_tests_properties(OcctWorkerIdle PROPERTIES TIMEOUT 55 LABELS "Slow")
    if(BUILD_PART_DESIGN)
        add_library(OcctWorkerCancel MODULE OcctWorkerCancel.cpp)
        target_link_libraries(OcctWorkerCancel PRIVATE FreeCADBase Python3::Python)
        set_target_properties(OcctWorkerCancel PROPERTIES PREFIX "")
        add_dependencies(OcctWorker_tests_run OcctWorkerCancel)
        if(BUILD_GUI AND BUILD_SKETCHER AND BUILD_TECHDRAW)
            add_test(NAME OcctWorkerGuiRecovery
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OcctWorkerGuiRecovery.py"
                        "$<TARGET_FILE:FreeCADMain>")
            set_tests_properties(OcctWorkerGuiRecovery PROPERTIES TIMEOUT 120)
        endif()
        foreach(policy IN ITEMS 0 1)
            set(suffix "")
            if(policy)
                set(suffix Persistent)
            endif()
            add_test(NAME OcctWorkerIntegration${suffix}
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OcctWorkerIntegration.py"
                        "$<TARGET_FILE:FreeCADMainCmd>" "$<TARGET_FILE:OcctWorkerFaultFixture>"
                        "$<TARGET_FILE:OcctWorkerCancel>")
            set_tests_properties(OcctWorkerIntegration${suffix} PROPERTIES TIMEOUT 400
                ENVIRONMENT "FREECAD_OCCT_WORKER_PERSISTENT=${policy}")
            if(BUILD_GUI)
                add_test(NAME OcctWorkerEscape${suffix}
                    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OcctWorkerEscape.py"
                            "$<TARGET_FILE:FreeCADMain>")
                set_tests_properties(OcctWorkerEscape${suffix} PROPERTIES TIMEOUT 180
                    ENVIRONMENT "FREECAD_OCCT_WORKER_PERSISTENT=${policy}")
            endif()
        endforeach()
    endif()
endif()
