#include <coreobjects/unit_factory.h>
#include <ref_fb_module/statistics_fb_impl.h>

#include <cmath>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Statistics
{

void StatisticsSettings::declare(const SettingsBinder& bind)
{
    bind(blockSize, IntPropertyBuilder("BlockSize", 10).setMinValue(1).build());
    bind(overlap, IntPropertyBuilder("Overlap", 0).setMinValue(0).setMaxValue(99).setUnit(Unit("%")).build());
}

StatisticsFbImpl::StatisticsFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Avg", "Rms"})
{
}

FunctionBlockTypePtr StatisticsFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleStatisticsInstance",
                      "Statistics",
                      "Average and RMS of one signal, block by block",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

FunctionBlockTypePtr StatisticsFbImpl::CreateParentType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleStatisticsGroup",
                      "Statistics group",
                      "Common settings of the statistics function blocks nested in it",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo,
                      "RefFBModuleStatisticsInstance");
}

void StatisticsFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    const auto statistic = [&input](const char* suffix)
    {
        return DataDescriptorBuilder()
            .setSampleType(SampleType::Float64)
            .setName(input.getName() + suffix)
            .setUnit(input.getUnit())
            .setValueRange(input.getValueRange())
            .build();
    };
    setup.setOutput(0, statistic("/Avg"));
    setup.setOutput(1, statistic("/Rms"));
    setup.setWindow(settings.blockSize, settings.blockSize - settings.blockSize * settings.overlap / 100);
}

void StatisticsFbImpl::process(const FbSamples& samples)
{
    const double size = static_cast<double>(settings.blockSize);
    for (SizeT row = 0; row < samples.count(); ++row)
    {
        const double* in = samples.window(row);
        double sum = 0;
        double squares = 0;
        for (SizeT i = 0; i < settings.blockSize; ++i)
        {
            sum += in[i];
            squares += in[i] * in[i];
        }
        samples.output(0)[row] = sum / size;
        samples.output(1)[row] = std::sqrt(squares / size);
    }
}

}

END_NAMESPACE_REF_FB_MODULE
