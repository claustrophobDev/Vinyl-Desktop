#pragma once

#include "app/Wifi.h"
#include "data/FeatureSettings.h"
#include "ui/Widgets.h"

enum class ToolPage { Wifi, Stream };

float drawTools(Ui& ui, D2D1_RECT_F area, float scroll, ToolPage page,
                const FeatureSettings& prefs, const wifi::Network& network);
void drawPrivatePage(Ui& ui, D2D1_RECT_F area);
