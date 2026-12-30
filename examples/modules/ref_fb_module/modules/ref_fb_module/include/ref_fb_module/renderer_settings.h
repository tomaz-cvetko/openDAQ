/*
 * Copyright 2022-2025 openDAQ d.o.o.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once
#include <coreobjects/eval_value_factory.h>
#include <coreobjects/property_factory.h>
#include <opendaq/processing_fb_settings.h>
#include <ref_fb_module/common.h>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Renderer
{

struct RendererSettings
{
    double duration;
    bool singleXAxis;
    bool singleYAxis;
    float lineThickness;
    bool freeze;
    int resolution;
    bool showLastValue;
    bool useCustomMinMaxValue;
    double customMaxValue;
    double customMinValue;
    bool useCustom2dRange;
    Int custom2dMinRange;
    Int custom2dMaxRange;

    void declare(const SettingsBinder& bind)
    {
        bind(duration, FloatPropertyBuilder("Duration", 1.0).setSuggestedValues(List<Float>(0.01, 0.1, 1.0, 10.0)).build());
        bind(singleXAxis, BoolProperty("SingleXAxis", False));
        bind(singleYAxis, BoolPropertyBuilder("SingleYAxis", False).setVisible(EvalValue("$SingleXAxis")).build());
        bind(lineThickness, FloatProperty("LineThickness", 1.0));
        bind(freeze, BoolProperty("Freeze", False));
        bind(resolution,
             SelectionProperty(
                 "Resolution", List<IString>("640x480", "800x600", "1024x768", "1280x720", "1920x1080", "2560x1440"), 1));
        bind(showLastValue, BoolProperty("ShowLastValue", False));
        bind(useCustomMinMaxValue, BoolProperty("UseCustomMinMaxValue", False));
        bind(customMaxValue, FloatPropertyBuilder("CustomMaxValue", 10.0).setVisible(EvalValue("$UseCustomMinMaxValue")).build());
        bind(customMinValue, FloatPropertyBuilder("CustomMinValue", -10.0).setVisible(EvalValue("$UseCustomMinMaxValue")).build());
        bind(useCustom2dRange, BoolProperty("UseCustom2dRangeValue", False));
        bind(custom2dMinRange, IntPropertyBuilder("Custom2dMinRange", 0).setVisible(EvalValue("$UseCustom2dRangeValue")).build());
        bind(custom2dMaxRange, IntPropertyBuilder("Custom2dMaxRange", 100).setVisible(EvalValue("$UseCustom2dRangeValue")).build());
    }
};

}

END_NAMESPACE_REF_FB_MODULE
