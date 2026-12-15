/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

#pragma once

//= INCLUDES ==================
#include "Widget.h"
#include "baking/LightBaker.h"
//=============================

class LightBakeWindow : public Widget
{
public:
    LightBakeWindow(Editor* editor);
    void OnTickVisible() override;

private:
    spartan::BakeSettings m_settings;
    char                  m_path_buffer[260] = "cache/world.spartan_bake";
};
