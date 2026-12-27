add_executable(TbUiLibTest)
EMBED_UTF8_MANIFEST(TbUiLibTest)

target_sources(TbUiLibTest
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/RunAllTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SidebarTestUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SidebarTestUtils.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ActionContext.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ActionInfo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_Actions.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CellView.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CollapsibleBlade.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CompilationDialog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CompilationProfileManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CompilationRunner.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_CompilationTaskListBox.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_Console.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_DrawShapeToolStairsPage.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_DrawShapeToolExtensionPages.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ViewEditor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_EntityBrowserView.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_EntityDefinitionFileChooser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_EntityEditor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_EntityInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_EntityPropertyModel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_Es5Ui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_FaceInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_GamesPreferencePane.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_GameToolAutoDetect.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_GeometryToolsPalette.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_TextureDoc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_InputEvent.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_InterfacePreferencePane.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_IssueBrowser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LaunchGameEngine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LightEditorPanel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MapInspector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MapViewToolBox.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MapWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MapWindowManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MaterialBrowserView.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MaterialCollectionEditor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_MtrFileEditor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_PatchCollision.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_PrefabPanel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ProblemCategories.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QPathUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QPreferenceStore.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QPreferenceStoreUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QStringUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QVecUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_QuickCompileDialog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_RadialMenuWidget.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_RecentDocuments.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SculptPaintPalette.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SelectionHitchBenchmark.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SidebarManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SidebarPanel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SidebarPanelLayouts.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SidebarPanels.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SinkChromeStyle.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_KeyboardShortcutUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LayerListBox.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_SystemPaths.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_TabBar.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_TerrainPanel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_TextOutputAdapter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ToolSidebar.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_ToolSidebarConfig.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_UpdateVersion.cpp

  PUBLIC FILE_SET cmd_tool TYPE HEADERS
    BASE_DIRS ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>
)

add_compile_definitions(CATCH_CONFIG_ENABLE_ALL_STRINGMAKERS=1)

target_link_libraries(TbUiLibTest PRIVATE 
  CompilerConfig
  PrecompileQtHeaders
  PrecompileStdHeaders
  Catch2::Catch2WithMain
  Qt6::Network
  Qt6::OpenGL
  Qt6::OpenGLWidgets
  Qt6::Svg
  Qt6::Test
  Qt6::Widgets
  TbAppTestUtilsLib
  TbBaseTestUtilsLib
  TbElLib
  TbElTestUtilsLib
  TbFsTestUtilsLib
  TbMdlTestUtilsLib
  TbPreferencesLib
  TbRenderLib
  TbUiLib
  TbUiTestUtilsLib
  UpdateLib
)

if(TB_ENABLE_LIT_PREVIEW)
  target_sources(TbUiLibTest
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LitDocumentObserver.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LitSnapshotBuilder.cpp)
  target_link_libraries(TbUiLibTest PRIVATE TbLitBridgeLib)
  if(TB_ENABLE_LIT_BESPOKE)
    # The GPU tests reach the legacy bespoke session through TbLitLib; nothing links a Vulkan library (C9).
    target_sources(TbUiLibTest
      PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LitMeasure.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LitPreviewPanel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/tst_LitUserData.cpp)
    target_link_libraries(TbUiLibTest PRIVATE TbLitLib)
  endif()
endif()

set_target_properties(TbUiLibTest PROPERTIES AUTOMOC TRUE)

add_dependencies(TbUiLibTest CmdTool)
file(GENERATE
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/CmdTool.h"
  CONTENT "#define CMD_TOOL_PATH \"$<TARGET_FILE:CmdTool>\"")

# Copy fixtures
set(TEST_FIXTURE_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/fixture)
set(TEST_FIXTURE_DEST_DIR $<TARGET_FILE_DIR:TbUiLibTest>/fixture)

add_custom_command(TARGET TbUiLibTest POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${TEST_FIXTURE_DEST_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TEST_FIXTURE_SOURCE_DIR}" "${TEST_FIXTURE_DEST_DIR}/test"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/../../TbMdlLib/test/fixture/mdl/Game/Doom3BFG" "${TEST_FIXTURE_DEST_DIR}/test/mdl/Game/Doom3BFG"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TB_RESOURCE_DIR}/games" "${TEST_FIXTURE_DEST_DIR}/games"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TB_RESOURCE_DIR}/games-testing" "${TEST_FIXTURE_DEST_DIR}/games"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TB_RESOURCE_DIR}/graphics/images" "$<TARGET_FILE_DIR:TbUiLibTest>/images"
  # the GL views of the selection hitch benchmark load the shaders and the fonts
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TB_RESOURCE_DIR}/shader" "$<TARGET_FILE_DIR:TbUiLibTest>/shader"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${TB_RESOURCE_DIR}/fonts" "$<TARGET_FILE_DIR:TbUiLibTest>/fonts"
)

if(TB_ENABLE_LIT_PREVIEW)
  # the lit preview's LP1b fixture map and its engine goldens, for the end-to-end golden
  # (tst_LitSnapshotBuilder.cpp); after the copy above, which removes the folder first
  add_custom_command(TARGET TbUiLibTest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/../../TbLitLib/test/fixture/lit" "${TEST_FIXTURE_DEST_DIR}/test/lit"
  )
endif()

if(COMPILER_IS_MSVC)
  # The stack of the editor itself on Windows (app/TrenchBroom/CMakeLists.txt): 8 MB. The
  # default of 1 MB is too small for the largest test cases here, whose one function holds
  # a game info record per section (tst_LightEditorPanel.cpp).
  target_link_options(TbUiLibTest PRIVATE "/STACK:8388608")
endif()

include(Catch)
catch_discover_tests(TbUiLibTest)
