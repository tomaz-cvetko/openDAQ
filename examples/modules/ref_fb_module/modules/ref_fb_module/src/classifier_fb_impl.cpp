#include <coreobjects/eval_value_factory.h>
#include <coreobjects/unit_factory.h>
#include <opendaq/dimension_factory.h>
#include <opendaq/range_factory.h>
#include <opendaq/reader_utils.h>
#include <ref_fb_module/classifier_fb_impl.h>

#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Classifier
{

static constexpr double maxClassCount = 1 << 20;

void ClassifierSettings::declare(const SettingsBinder& bind)
{
    bind(blockSize, IntPropertyBuilder("BlockSize", 1).setMinValue(1).setUnit(Unit("ms")).build());
    bind(useCustomClasses,
         BoolPropertyBuilder("UseCustomClasses", false)
             .setDescription("Use the classes in CustomClassList instead of equally wide ones over the input's range")
             .build());
    bind(classWidth, FloatPropertyBuilder("ClassWidth", 1.0).setVisible(EvalValue("!$UseCustomClasses")).build());
    bind(customClassList,
         ListPropertyBuilder("CustomClassList", List<IFloat>())
             .setVisible(EvalValue("$UseCustomClasses"))
             .setDescription("The start of each class, ascending")
             .build(),
         [](const ListPtr<IBaseObject>& list)
         {
             std::vector<double> starts;
             for (const auto& start : list)
                 starts.push_back(static_cast<Float>(start));
             return starts;
         });
    bind(useCustomInputRange, BoolProperty("UseCustomInputRange", False));
    bind(inputHighValue, FloatProperty("InputHighValue", 10.0, EvalValue("$UseCustomInputRange")));
    bind(inputLowValue, FloatProperty("InputLowValue", -10.0, EvalValue("$UseCustomInputRange")));
}

void ClassifierOwnSettings::declare(const SettingsBinder& bind)
{
    bind(outputName, StringProperty("OutputName", ""));
}

ClassifierFbImpl::ClassifierFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Histogram"})
{
}

FunctionBlockTypePtr ClassifierFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleClassifierInstance",
                      "Classifier",
                      "Histogram of one signal, block by block",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

FunctionBlockTypePtr ClassifierFbImpl::CreateParentType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleClassifierGroup",
                      "Classifier group",
                      "Common settings of the classifier function blocks nested in it",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo,
                      "RefFBModuleClassifierInstance");
}

SizeT ClassifierFbImpl::samplesPerBlock(FbSetup& setup) const
{
    const double exact = static_cast<double>(settings.blockSize) * static_cast<double>(reader::getSampleRate(setup.domain())) / 1000.0;
    const double samples = std::max(1.0, std::round(exact));
    if (samples != exact)
        setup.warn(fmt::format("BlockSize is {} samples at this sample rate; using {}", exact, samples));
    return static_cast<SizeT>(samples);
}

DimensionPtr ClassifierFbImpl::makeClasses(const DataDescriptorPtr& input)
{
    if (settings.useCustomClasses)
    {
        classStarts = settings.customClassList;
        if (classStarts.empty())
            throw std::runtime_error("CustomClassList is empty");
        if (!std::is_sorted(classStarts.begin(), classStarts.end()))
            throw std::runtime_error("CustomClassList is not ascending");
        auto labels = List<IFloat>();
        for (const double start : classStarts)
            labels.pushBack(start);
        return Dimension(ListDimensionRule(labels));
    }

    double low = settings.inputLowValue;
    double high = settings.inputHighValue;
    if (!settings.useCustomInputRange)
    {
        const auto range = input.getValueRange();
        if (!range.assigned())
            throw std::runtime_error("The input has no value range; use UseCustomInputRange or UseCustomClasses");
        low = range.getLowValue().getFloatValue();
        high = range.getHighValue().getFloatValue();
    }
    if (low > high)
        std::swap(low, high);
    if (!(settings.classWidth > 0))
        throw std::runtime_error("ClassWidth must be above 0");
    const double count = std::ceil((high - low) / settings.classWidth) + 1;
    if (!(count <= maxClassCount))
        throw std::runtime_error(fmt::format("{} classes are too many; the limit is {}", count, maxClassCount));

    classStarts.resize(static_cast<SizeT>(count));
    for (SizeT i = 0; i < classStarts.size(); ++i)
        classStarts[i] = low + static_cast<double>(i) * settings.classWidth;
    return Dimension(LinearDimensionRule(settings.classWidth, low, classStarts.size()));
}

void ClassifierFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    blockSamples = samplesPerBlock(setup);
    setup.setWindow(blockSamples);
    setup.setOutputTime(blockSamples - 1);
    setup.setOutput(0,
                    DataDescriptorBuilder()
                        .setSampleType(SampleType::Float64)
                        .setName(own.outputName.empty() ? input.getName() + "/Classified" : String(own.outputName))
                        .setDimensions(List<IDimension>(makeClasses(input)))
                        .setValueRange(Range(0, 1))
                        .setUnit(Unit("%"))
                        .build());
}

void ClassifierFbImpl::process(const FbSamples& samples)
{
    double* shares = samples.output();
    for (SizeT row = 0; row < samples.count(); ++row, shares += classStarts.size())
    {
        std::fill_n(shares, classStarts.size(), 0.0);
        const double* in = samples.window(row);
        for (SizeT i = 0; i < blockSamples; ++i)
            if (in[i] >= classStarts.front() && in[i] <= classStarts.back())
                shares[std::upper_bound(classStarts.begin(), classStarts.end(), in[i]) - classStarts.begin() - 1] += 1;
        for (SizeT i = 0; i < classStarts.size(); ++i)
            shares[i] /= static_cast<double>(blockSamples);
    }
}

}

END_NAMESPACE_REF_FB_MODULE
