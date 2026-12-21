/*
 Copyright (C) 2010 Kristian Duske

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include "ui/FaceInspector.h"

#include <QLabel>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "gl/Material.h"
#include "mdl/BrushFace.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Patches.h"
#include "mdl/PatchNode.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/UtilityMaterials.h"
#include "ui/BorderLine.h"
#include "ui/FaceAttribsEditor.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowser.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/MaterialCollectionEditor.h"
#include "ui/QStyleUtils.h"
#include "ui/Splitter.h"
#include "ui/SwitchableTitledPanel.h"
#include "ui/TabBook.h"
#include "ui/TitledPanel.h"
#include "ui/ViewConstants.h"
#include "ui/WidgetState.h"

#include "kd/string_compare.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

// the pages of the material tab book
constexpr auto MaterialsPage = 0;
constexpr auto UtilityPage = 1;

// the pages of the Utility tab
constexpr auto UtilityBrowserPage = 0;
constexpr auto NoUtilityMaterialsPage = 1;

void resetMaterialBrowserInfo(mdl::Map& map, QWidget* materialBrowserInfo)
{
  const auto& gameConfig = map.gameInfo().gameConfig;
  materialBrowserInfo->setVisible(gameConfig.materialConfig.property != std::nullopt);
}

const std::vector<mdl::UtilityMaterialConfig>& utilityMaterials(const mdl::Map& map)
{
  return map.gameInfo().gameConfig.materialConfig.utilityMaterials;
}

/**
 * The object names of the pages, the stacked widget, its label and the two browsers only
 * let the tests find these parts; unlike the tab book's and the splitter's, they are not
 * settings keys.
 */
TabBookPage* createTabPage(const QString& name, QWidget* content)
{
  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(content, 1);

  auto* page = new TabBookPage{};
  page->setObjectName(name);
  page->setLayout(layout);
  return page;
}

struct ScopedDisableCollation
{
  mdl::Map& map;
  bool wasEnabled;

  explicit ScopedDisableCollation(mdl::Map& i_map)
    : map{i_map}
    , wasEnabled{i_map.isCommandCollationEnabled()}
  {
    map.setIsCommandCollationEnabled(false);
  }

  ~ScopedDisableCollation() { map.setIsCommandCollationEnabled(wasEnabled); }
};

void applyMaterialToSelection(
  mdl::Map& map,
  const std::string& materialName,
  const bool hasFaces,
  const bool hasPatches)
{
  if (hasFaces && hasPatches)
  {
    auto transaction = mdl::Transaction{map, "Set Material"};
    mdl::setBrushFaceAttributes(map, {.materialName = materialName});
    mdl::setPatchMaterial(map, materialName);
    transaction.commit();
  }
  else if (hasFaces)
  {
    mdl::setBrushFaceAttributes(map, {.materialName = materialName});
  }
  else if (hasPatches)
  {
    mdl::setPatchMaterial(map, materialName);
  }
}

} // namespace

FaceInspector::FaceInspector(
  AppController& appController, MapDocument& document, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{document}
{
  // no narrower than the inspector that held this page
  setMinimumWidth(350);
  createGui(appController);
  connectObservers();
}

FaceInspector::~FaceInspector()
{
  saveWidgetState(m_splitter);
  saveWidgetState(m_tabBook);
}

QString FaceInspector::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString FaceInspector::title() const
{
  return tr("Material Palette");
}

std::filesystem::path FaceInspector::iconPath() const
{
  return "FaceInspector.svg";
}

bool FaceInspector::shownByDefault() const
{
  return true;
}

bool FaceInspector::cancelMouseDrag()
{
  return m_faceAttribsEditor->cancelMouseDrag();
}

void FaceInspector::revealMaterial(const gl::Material* material)
{
  const auto& map = m_document.map();
  // a null material, which the map view passes for a face whose material is missing,
  // goes to the Materials tab, whose browser finds nothing to reveal
  const auto listedAsUtility =
    material
    && mdl::isUtilityMaterial(utilityMaterials(map), material->name());
  if (listedAsUtility)
  {
    m_tabBook->switchToPage(UtilityPage);
    m_utilityMaterialBrowser->revealMaterial(material);
    m_utilityMaterialBrowser->setSelectedMaterial(material);
    return;
  }

  m_tabBook->switchToPage(MaterialsPage);
  m_materialBrowser->revealMaterial(material);
  m_materialBrowser->setSelectedMaterial(material);
}

void FaceInspector::createGui(AppController& appController)
{
  m_splitter = new Splitter{Qt::Vertical};
  m_splitter->setObjectName("FaceInspector_Splitter");

  m_splitter->addWidget(createFaceAttribsEditor(appController));
  m_splitter->addWidget(createMaterialTabs(appController));

  // when the window resizes, the browser should get extra space
  m_splitter->setStretchFactor(0, 0);
  m_splitter->setStretchFactor(1, 1);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(m_splitter, 1);
  setLayout(layout);

  connect(
    m_materialBrowser,
    &MaterialBrowser::materialSelected,
    this,
    &FaceInspector::materialSelected);
  connect(
    m_materialBrowser,
    &MaterialBrowser::materialActivated,
    this,
    &FaceInspector::materialActivated);
  connect(
    m_utilityMaterialBrowser,
    &MaterialBrowser::materialSelected,
    this,
    &FaceInspector::materialSelected);
  connect(
    m_utilityMaterialBrowser,
    &MaterialBrowser::materialActivated,
    this,
    &FaceInspector::materialActivated);

  updateUtilityPage();
  restoreWidgetState(m_splitter);
  restoreWidgetState(m_tabBook);
}

QWidget* FaceInspector::createFaceAttribsEditor(AppController& appController)
{
  m_faceAttribsEditor = new FaceAttribsEditor{appController, m_document};
  return m_faceAttribsEditor;
}

QWidget* FaceInspector::createMaterialTabs(AppController& appController)
{
  // the face attributes stay above both tabs: they belong to the selected faces, not to
  // either set of materials
  m_tabBook = new TabBook{};
  m_tabBook->setObjectName("FaceInspector_TabBook");
  m_tabBook->addPage(
    createTabPage("FaceInspector_MaterialsPage", createMaterialBrowser(appController)),
    tr("Materials"));
  m_tabBook->addPage(
    createTabPage(
      "FaceInspector_UtilityPage", createUtilityMaterialBrowser(appController)),
    tr("Utility"));
  return m_tabBook;
}

QWidget* FaceInspector::createMaterialBrowser(AppController& appController)
{
  auto* panel =
    new SwitchableTitledPanel{tr("Material Browser"), {{tr("Browser"), tr("Settings")}}};

  m_materialBrowser =
    new MaterialBrowser{appController, m_document, MaterialBrowserScope::Regular};
  m_materialBrowser->setObjectName("FaceInspector_MaterialBrowser");

  auto* materialBrowserLayout = new QVBoxLayout{};
  materialBrowserLayout->setContentsMargins(0, 0, 0, 0);
  materialBrowserLayout->addWidget(m_materialBrowser, 1);
  panel->getPanel(0)->setLayout(materialBrowserLayout);

  auto* materialCollectionEditor = new MaterialCollectionEditor{m_document};
  m_materialBrowserInfo = createMaterialBrowserInfo();

  auto* materialCollectionEditorLayout = new QVBoxLayout{};
  materialCollectionEditorLayout->setContentsMargins(0, 0, 0, 0);
  materialCollectionEditorLayout->setSpacing(0);
  materialCollectionEditorLayout->addWidget(materialCollectionEditor, 1);
  materialCollectionEditorLayout->addWidget(m_materialBrowserInfo, 0);

  panel->getPanel(1)->setLayout(materialCollectionEditorLayout);

  return panel;
}

QWidget* FaceInspector::createMaterialBrowserInfo()
{
  auto* label = new QLabel{tr(
    R"(To manage wad files, select the "wad" property of the worldspawn entity to reveal a wad file manager below the entity property table.)")};

  label->setWordWrap(true);
  setInfoStyle(label);

  auto* labelLayout = new QVBoxLayout{};
  labelLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  labelLayout->addWidget(label);

  auto* panelLayout = new QVBoxLayout{};
  panelLayout->setContentsMargins(0, 0, 0, 0);
  panelLayout->setSpacing(0);
  panelLayout->addWidget(new BorderLine{}, 0);
  panelLayout->addLayout(labelLayout);

  auto* panel = new QWidget{};
  panel->setLayout(panelLayout);
  return panel;
}

QWidget* FaceInspector::createUtilityMaterialBrowser(AppController& appController)
{
  // no Settings page here: the enabled collections belong to the document and apply to
  // both tabs, so the Materials tab's Settings page covers this browser too
  auto* browserPanel = new TitledPanel{tr("Utility Materials")};
  m_utilityMaterialBrowser =
    new MaterialBrowser{appController, m_document, MaterialBrowserScope::Utility};
  m_utilityMaterialBrowser->setObjectName("FaceInspector_UtilityMaterialBrowser");

  auto* browserLayout = new QVBoxLayout{};
  browserLayout->setContentsMargins(0, 0, 0, 0);
  browserLayout->addWidget(m_utilityMaterialBrowser, 1);
  browserPanel->getPanel()->setLayout(browserLayout);

  auto* noUtilityMaterialsLabel =
    new QLabel{tr("This game declares no utility materials.")};
  noUtilityMaterialsLabel->setObjectName("FaceInspector_NoUtilityMaterials");
  noUtilityMaterialsLabel->setAlignment(Qt::AlignCenter);
  noUtilityMaterialsLabel->setWordWrap(true);

  m_utilityStack = new QStackedWidget{};
  m_utilityStack->setObjectName("FaceInspector_UtilityStack");
  m_utilityStack->addWidget(browserPanel);
  m_utilityStack->addWidget(noUtilityMaterialsLabel);
  return m_utilityStack;
}

void FaceInspector::materialSelected(const gl::Material* material)
{
  auto& map = m_document.map();
  const auto faces = map.selection().allBrushFaces();
  const auto& patches = map.selection().allPatches();

  if (material)
  {
    const auto wasMaterialArmed =
      map.armedPaintSource() == mdl::ArmedPaintSource::Material;
    map.setArmedPaintSource(mdl::ArmedPaintSource::Material);
    m_lastMaterialToggleOff.reset();

    if (!faces.empty() || !patches.empty())
    {
      const auto allFacesHaveMaterial = std::ranges::all_of(
        faces,
        [&](const auto& faceHandle) { return faceHandle.face().material() == material; });
      const auto allPatchesHaveMaterial = std::ranges::all_of(
        patches,
        [&](const auto* patchNode) { return patchNode->patch().material() == material; });
      const auto allHaveMaterial = allFacesHaveMaterial && allPatchesHaveMaterial;

      const auto materialNameToSet =
        !allHaveMaterial ? material->name() : mdl::BrushFace::NoMaterialName;

      map.setCurrentMaterialName(materialNameToSet);

      const auto modCountBefore = map.modificationCount();
      if (allHaveMaterial)
      {
        const auto disableCollation = ScopedDisableCollation{map};
        applyMaterialToSelection(
          map, materialNameToSet, !faces.empty(), !patches.empty());
      }
      else
      {
        applyMaterialToSelection(
          map, materialNameToSet, !faces.empty(), !patches.empty());
      }

      if (allHaveMaterial && map.modificationCount() != modCountBefore)
      {
        m_lastMaterialToggleOff = LastMaterialToggleOff{
          material->name(),
          map.modificationCount(),
        };
      }
    }
    else
    {
      const auto nextName =
        (!wasMaterialArmed || map.currentMaterialName() != material->name())
          ? material->name()
          : mdl::BrushFace::NoMaterialName;
      map.setCurrentMaterialName(nextName);
    }
  }
}

void FaceInspector::materialActivated(const gl::Material* material)
{
  if (!material)
  {
    return;
  }

  auto& map = m_document.map();
  const auto lastToggleOff = std::exchange(m_lastMaterialToggleOff, std::nullopt);
  const auto& materialName = material->name();

  map.setArmedPaintSource(mdl::ArmedPaintSource::Material);
  map.setCurrentMaterialName(materialName);

  if (!map.selection().hasAnyBrushFaces() && map.selection().allPatches().empty())
  {
    return;
  }

  if (
    lastToggleOff && lastToggleOff->materialName == materialName
    && lastToggleOff->modificationCount == map.modificationCount()
    && map.canUndoCommand())
  {
    map.discardLastUndoCommand();
    map.setCurrentMaterialName(materialName);
  }

  const auto faces = map.selection().allBrushFaces();
  const auto& patches = map.selection().allPatches();
  const auto allFacesHaveMaterial = std::ranges::all_of(
    faces,
    [&](const auto& faceHandle) { return faceHandle.face().materialName() == materialName; });
  const auto allPatchesHaveMaterial = std::ranges::all_of(
    patches,
    [&](const auto* patchNode) { return patchNode->patch().materialName() == materialName; });

  if (!allFacesHaveMaterial || !allPatchesHaveMaterial)
  {
    applyMaterialToSelection(map, materialName, !faces.empty(), !patches.empty());
  }
}

void FaceInspector::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect(this, &FaceInspector::documentWasLoaded);
}

void FaceInspector::documentWasLoaded()
{
  m_lastMaterialToggleOff.reset();
  resetMaterialBrowserInfo(m_document.map(), m_materialBrowserInfo);
  updateUtilityPage();
}

void FaceInspector::updateUtilityPage()
{
  // the game gate: a game whose config declares no utility materials has nothing to list
  // on the Utility tab, and its Materials tab lists every material
  m_utilityStack->setCurrentIndex(
    utilityMaterials(m_document.map()).empty() ? NoUtilityMaterialsPage
                                               : UtilityBrowserPage);
}

} // namespace tb::ui
