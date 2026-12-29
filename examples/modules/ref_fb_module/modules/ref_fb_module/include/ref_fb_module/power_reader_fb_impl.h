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
#include <opendaq/processing_fb_impl.h>
#include <ref_fb_module/common.h>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace PowerReader
{

struct PowerReaderSettings
{
    double voltageScale;
    double voltageOffset;
    double currentScale;
    double currentOffset;
    double customHighValue;
    double customLowValue;
    bool useCustomOutputRange;

    void declare(const SettingsBinder& bind);
};

// Multiplies a voltage and a current input; a voltage signal in another unit than volts is an error
class PowerReaderFbImpl final : public ProcessingFb<PowerReaderSettings>
{
public:
    explicit PowerReaderFbImpl(const FbArgs& args);

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);

private:
    void configure(FbSetup& setup) override;
    void process(const FbSamples& samples) override;

    RangePtr valueRange(const DataDescriptorPtr& voltage, const DataDescriptorPtr& current) const;
};

}

END_NAMESPACE_REF_FB_MODULE
