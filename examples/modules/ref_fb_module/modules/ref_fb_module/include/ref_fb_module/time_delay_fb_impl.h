/*
 * Copyright 2022-2026 openDAQ d.o.o.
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
#include <opendaq/common_settings_fb_impl.h>
#include <opendaq/processing_fb_impl.h>
#include <ref_fb_module/common.h>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace TimeDelay
{

struct TimeDelaySettings
{
    Int seconds;

    void declare(const SettingsBinder& bind);
};

// Copies the samples and moves their time, forwards or backwards
class TimeDelayFbImpl final : public ProcessingFb<TimeDelaySettings>
{
public:
    explicit TimeDelayFbImpl(const FbArgs& args);

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);
    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo);

private:
    void configure(FbSetup& setup) override;
    void process(const FbSamples& samples) override;

    SizeT sampleSize = 0;
};

using TimeDelayGroupFbImpl = CommonSettingsFb<TimeDelayFbImpl>;

}

END_NAMESPACE_REF_FB_MODULE
