#include <coreobjects/eval_value_factory.h>
#include <coreobjects/unit_factory.h>
#include <opendaq/range_factory.h>
#include <ref_fb_module/scaling_fb_impl.h>

#include <algorithm>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Scaling
{

void ScalingSettings::declare(const SettingsBinder& bind)
{
    bind(scale, FloatProperty("Scale", 1.0));
    bind(offset, FloatProperty("Offset", 0.0));
    bind(useCustomOutputRange, BoolProperty("UseCustomOutputRange", False));
    bind(outputHighValue, FloatProperty("OutputHighValue", 10.0, EvalValue("$UseCustomOutputRange")));
    bind(outputLowValue, FloatProperty("OutputLowValue", -10.0, EvalValue("$UseCustomOutputRange")));
    bind(outputUnit, StringProperty("OutputUnit", ""));
}

void ScalingOwnSettings::declare(const SettingsBinder& bind)
{
    bind(outputName, StringProperty("OutputName", ""));
}

ScalingFbImpl::ScalingFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Output"})
{
}

FunctionBlockTypePtr ScalingFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleScalingInstance", "Scaling", "Scales one signal", FunctionBlockInputPolicy::Fixed, moduleInfo);
}

FunctionBlockTypePtr ScalingFbImpl::CreateParentType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleScalingGroup",
                      "Scaling group",
                      "Common settings of the scaling function blocks nested in it",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo,
                      "RefFBModuleScalingInstance");
}

void ScalingFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    const auto builder = DataDescriptorBuilder()
                             .setSampleType(SampleType::Float64)
                             .setName(own.outputName.empty() ? input.getName() + "/Scaled" : String(own.outputName))
                             .setUnit(settings.outputUnit.empty() ? input.getUnit() : Unit(settings.outputUnit));
    if (settings.useCustomOutputRange)
        builder.setValueRange(Range(settings.outputLowValue, settings.outputHighValue));
    else if (const auto range = input.getValueRange(); range.assigned())
    {
        const double a = settings.scale * range.getLowValue().getFloatValue() + settings.offset;
        const double b = settings.scale * range.getHighValue().getFloatValue() + settings.offset;
        builder.setValueRange(Range(std::min(a, b), std::max(a, b)));
    }
    setup.setOutput(0, builder.build());
}

void ScalingFbImpl::process(const FbSamples& samples)
{
    const double* in = samples.input();
    double* out = samples.output();
    for (SizeT i = 0; i < samples.count(); ++i)
        out[i] = settings.scale * in[i] + settings.offset;
}

}

END_NAMESPACE_REF_FB_MODULE
