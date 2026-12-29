#include <coreobjects/unit_factory.h>
#include <ref_fb_module/time_delay_fb_impl.h>

#include <cstring>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace TimeDelay
{

void TimeDelaySettings::declare(const SettingsBinder& bind)
{
    bind(seconds, IntPropertyBuilder("TimeDelay", 0).setUnit(Unit("s", -1, "seconds", "time")).build());
}

TimeDelayFbImpl::TimeDelayFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Data"}, FbReading{SampleType::Undefined, true})
{
}

FunctionBlockTypePtr TimeDelayFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleTimeDelayInstance",
                      "Time Delay",
                      "Moves the time of one signal forwards or backwards",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

FunctionBlockTypePtr TimeDelayFbImpl::CreateParentType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleTimeDelayGroup",
                      "Time Delay group",
                      "Common settings of the time delay function blocks nested in it",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo,
                      "RefFBModuleTimeDelayInstance");
}

void TimeDelayFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    sampleSize = input.getSampleSize();
    // The samples arrive calculated and scaled
    setup.setOutput(0, DataDescriptorBuilderCopy(input).setRule(ExplicitDataRule()).setPostScaling(nullptr).build());

    const auto resolution = setup.domain().getTickResolution();
    setup.shiftOutputTime(settings.seconds * resolution.getDenominator() / resolution.getNumerator());
}

void TimeDelayFbImpl::process(const FbSamples& samples)
{
    std::memcpy(samples.output<void>(), samples.input<void>(), samples.count() * sampleSize);
}

}

END_NAMESPACE_REF_FB_MODULE
