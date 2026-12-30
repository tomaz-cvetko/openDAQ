#include <opendaq/range_factory.h>
#include <ref_fb_module/sum_reader_fb_impl.h>

#include <algorithm>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace SumReader
{

SumReaderFbImpl::SumReaderFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"SumPort"}, {"Sum"})
{
}

FunctionBlockTypePtr SumReaderFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleSumReader",
                      "Sum with reader",
                      "Calculates equal-rate signal sum using multi reader",
                      FunctionBlockInputPolicy::OneAlwaysEmpty,
                      moduleInfo);
}

void SumReaderFbImpl::configure(FbSetup& setup)
{
    DataDescriptorPtr first;
    double low = 0;
    double high = 0;
    bool haveRange = true;
    for (SizeT i = 0; i < setup.inputs().size(); ++i)
    {
        const auto descriptor = setup.inputs()[i].descriptor;
        if (!descriptor.assigned())
            continue;
        if (!first.assigned())
            first = descriptor;
        if (descriptor.getUnit() != first.getUnit())
        {
            setup.reject(i, "another unit than the first input");
            continue;
        }
        const auto range = descriptor.getValueRange();
        haveRange = haveRange && range.assigned();
        if (haveRange)
        {
            low += range.getLowValue().getFloatValue();
            high += range.getHighValue().getFloatValue();
        }
    }
    setup.setOutput(0,
                    DataDescriptorBuilder()
                        .setSampleType(SampleType::Float64)
                        .setUnit(first.getUnit())
                        .setValueRange(haveRange ? Range(low, high) : nullptr)
                        .build());
}

void SumReaderFbImpl::process(const FbSamples& samples)
{
    double* sum = samples.output();
    std::fill_n(sum, samples.count(), 0.0);
    for (SizeT slot = 0; slot < samples.inputCount(); ++slot)
        if (const double* values = samples.input(slot))
            for (SizeT i = 0; i < samples.count(); ++i)
                sum[i] += values[i];
}

}

END_NAMESPACE_REF_FB_MODULE
