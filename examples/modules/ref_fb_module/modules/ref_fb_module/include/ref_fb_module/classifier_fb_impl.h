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

#include <string>
#include <vector>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Classifier
{

struct ClassifierSettings
{
    SizeT blockSize;  // milliseconds
    double classWidth;
    bool useCustomClasses;
    std::vector<double> customClassList;
    bool useCustomInputRange;
    double inputHighValue;
    double inputLowValue;

    void declare(const SettingsBinder& bind);
};

struct ClassifierOwnSettings
{
    std::string outputName;

    void declare(const SettingsBinder& bind);
};

// A histogram of every block of samples: the share of samples from each class start up to the next one, stamped with the
// block's last sample. The last class holds only samples equal to its start; samples outside the classes are not counted
class ClassifierFbImpl final : public ProcessingFb<ClassifierSettings, ClassifierOwnSettings>
{
public:
    explicit ClassifierFbImpl(const FbArgs& args);

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);
    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo);

private:
    void configure(FbSetup& setup) override;
    void process(const FbSamples& samples) override;

    SizeT samplesPerBlock(FbSetup& setup) const;
    DimensionPtr makeClasses(const DataDescriptorPtr& input);

    std::vector<double> classStarts;
    SizeT blockSamples = 1;
};

using ClassifierGroupFbImpl = CommonSettingsFb<ClassifierFbImpl>;

}

END_NAMESPACE_REF_FB_MODULE
