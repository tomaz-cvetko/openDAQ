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

#include <kiss_fft.h>

#include <memory>
#include <vector>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace FFT
{

struct FFTSettings
{
    SizeT lineCount;

    void declare(const SettingsBinder& bind);
};

class FFTFbImpl final : public ProcessingFb<FFTSettings>
{
public:
    explicit FFTFbImpl(const FbArgs& args);

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);
    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo);

private:
    void configure(FbSetup& setup) override;
    void process(const FbSamples& samples) override;

    struct FreePlan
    {
        void operator()(kiss_fft_cfg plan) const
        {
            kiss_fft_free(plan);
        }
    };

    std::unique_ptr<kiss_fft_state, FreePlan> plan;
    std::vector<kiss_fft_cpx> time;
    std::vector<kiss_fft_cpx> spectrum;
};

using FFTGroupFbImpl = CommonSettingsFb<FFTFbImpl>;

}

END_NAMESPACE_REF_FB_MODULE
