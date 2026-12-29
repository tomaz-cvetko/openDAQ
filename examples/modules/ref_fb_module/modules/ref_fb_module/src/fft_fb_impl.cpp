#include <coreobjects/unit_factory.h>
#include <opendaq/dimension_factory.h>
#include <opendaq/range_factory.h>
#include <opendaq/reader_utils.h>
#include <ref_fb_module/fft_fb_impl.h>

#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace FFT
{

void FFTSettings::declare(const SettingsBinder& bind)
{
    bind(lineCount, IntPropertyBuilder("LineCount", 1024).setMinValue(1).setMaxValue(1 << 20).build());
}

FFTFbImpl::FFTFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Amplitude"})
{
}

FunctionBlockTypePtr FFTFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType(
        "RefFBModuleFFTInstance", "FFT", "Amplitude spectrum of one signal", FunctionBlockInputPolicy::Fixed, moduleInfo);
}

FunctionBlockTypePtr FFTFbImpl::CreateParentType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleFFTGroup",
                      "FFT group",
                      "Common settings of the FFT function blocks nested in it",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo,
                      "RefFBModuleFFTInstance");
}

// Line 0 of the output is the first frequency above DC, the last line is half the sample rate
void FFTFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    const SizeT size = 2 * settings.lineCount;
    const double resolution = static_cast<double>(reader::getSampleRate(setup.domain())) / static_cast<double>(size);
    const auto frequencies =
        Dimension(LinearDimensionRule(resolution, resolution, settings.lineCount), Unit("Hz", -1, "Hertz"), "Frequency");
    const auto builder = DataDescriptorBuilder()
                             .setSampleType(SampleType::Float64)
                             .setName(input.getName() + "/Amplitude")
                             .setDimensions(List<IDimension>(frequencies))
                             .setUnit(input.getUnit());
    if (const auto range = input.getValueRange(); range.assigned())
        builder.setValueRange(
            Range(0, std::max(std::abs(range.getLowValue().getFloatValue()), std::abs(range.getHighValue().getFloatValue()))));
    setup.setOutput(0, builder.build());
    setup.setWindow(size);

    if (time.size() == size)
        return;
    plan.reset(kiss_fft_alloc(static_cast<int>(size), 0, nullptr, nullptr));
    time.resize(size);
    spectrum.resize(size);
}

void FFTFbImpl::process(const FbSamples& samples)
{
    const SizeT lines = settings.lineCount;
    const double size = static_cast<double>(time.size());
    double* out = samples.output();
    for (SizeT row = 0; row < samples.count(); ++row)
    {
        const double* in = samples.window(row);
        for (SizeT i = 0; i < time.size(); ++i)
            time[i] = {static_cast<float>(in[i]), 0.0f};
        kiss_fft(plan.get(), time.data(), spectrum.data());

        for (SizeT line = 1; line <= lines; ++line)
        {
            // Every line but the last has a mirrored twin with the other half of its amplitude
            const double halves = line == lines ? 1 : 2;
            *out++ = halves * std::hypot(spectrum[line].r, spectrum[line].i) / size;
        }
    }
}

}

END_NAMESPACE_REF_FB_MODULE
