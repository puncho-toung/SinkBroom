/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "mdl/EntityBlueprint.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{

TEST_CASE("EntityBlueprint helpers")
{
  SECTION("entityGroupName and display name")
  {
    CHECK(entityGroupName("monster_zombie_fat") == "monster");
    CHECK(entityGroupName("func_static") == "func");
    CHECK(entityGroupName("worldspawn").empty());
    CHECK(entityGroupName("_leading").empty());

    CHECK(entityGroupDisplayName("monster") == "Monster");
    CHECK(entityGroupDisplayName("") == "Misc");
  }

  SECTION("validateEntityName")
  {
    CHECK(!validateEntityName("monster_custom_imp").has_value());
    CHECK(!validateEntityName("func_door_01").has_value());
    CHECK(!validateEntityName("_private_base").has_value());

    CHECK(validateEntityName("").has_value());
    CHECK(validateEntityName("123_starts_digit").has_value());
    CHECK(validateEntityName("has space").has_value());
    CHECK(validateEntityName("has:colon").has_value());
    CHECK(validateEntityName("has\"quote").has_value());
  }

  SECTION("assetKindForKey")
  {
    CHECK(assetKindForKey("model") == EntityAssetKind::Model);
    CHECK(assetKindForKey("model_gib") == EntityAssetKind::Model);
    CHECK(assetKindForKey("proxymodel") == EntityAssetKind::Model);

    CHECK(assetKindForKey("mtr_flashShader") == EntityAssetKind::Material);
    CHECK(assetKindForKey("texture") == EntityAssetKind::Material);
    CHECK(assetKindForKey("mat_override") == EntityAssetKind::Material);
    CHECK(assetKindForKey("inv_icon") == EntityAssetKind::Material);

    CHECK(assetKindForKey("snd_burn") == EntityAssetKind::Sound);
    CHECK(assetKindForKey("s_shader") == EntityAssetKind::Sound);

    CHECK(assetKindForKey("smokeParticleSystem") == EntityAssetKind::Particle);
    CHECK(assetKindForKey("smoke_burnParticleSystem") == EntityAssetKind::Particle);

    CHECK(assetKindForKey("fx_teleporter") == EntityAssetKind::Fx);
    CHECK(assetKindForKey("skin") == EntityAssetKind::Skin);
    CHECK(assetKindForKey("skin_gib") == EntityAssetKind::Skin);
    CHECK(assetKindForKey("ragdoll") == EntityAssetKind::Ragdoll);
    CHECK(assetKindForKey("articulatedFigure") == EntityAssetKind::Ragdoll);
    CHECK(assetKindForKey("gui") == EntityAssetKind::Gui);
    CHECK(assetKindForKey("gui2") == EntityAssetKind::Gui);
    CHECK(assetKindForKey("gui_parm1") == EntityAssetKind::None);
    CHECK(assetKindForKey("def_projectile") == EntityAssetKind::EntityDef);
    CHECK(assetKindForKey("inherit") == EntityAssetKind::EntityDef);
    CHECK(assetKindForKey("use_aas") == EntityAssetKind::Aas);
    CHECK(assetKindForKey("scriptobject") == EntityAssetKind::ScriptObject);
    CHECK(assetKindForKey("spawnclass") == EntityAssetKind::SpawnClass);
    CHECK(assetKindForKey("anim") == EntityAssetKind::Animation);
    CHECK(assetKindForKey("anim1") == EntityAssetKind::Animation);
    CHECK(assetKindForKey("health") == EntityAssetKind::None);
  }
}

} // namespace tb::mdl
