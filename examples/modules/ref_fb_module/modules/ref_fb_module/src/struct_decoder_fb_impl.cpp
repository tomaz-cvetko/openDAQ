#include <ref_fb_module/struct_decoder_fb_impl.h>

#include <cstring>
#include <stdexcept>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace StructDecoder
{

StructDecoderFbImpl::StructDecoderFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {}, FbReading{SampleType::Undefined})
{
}

FunctionBlockTypePtr StructDecoderFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleStructDecoder",
                      "Struct decoder",
                      "Decodes signals with struct data type and outputs signal for each struct component.",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

void StructDecoderFbImpl::configure(FbSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    if (input.getSampleType() != SampleType::Struct)
        return setup.reject(0, "the samples must be structs");

    structSize = input.getSampleSize();
    fieldSizes.clear();
    for (const auto& field : input.getStructFields())
    {
        if (field.getRule().getType() != DataRuleType::Explicit || field.getPostScaling().assigned())
            throw std::runtime_error(fmt::format("Field {} is not stored in the struct as it is", field.getName()));
        fieldSizes.push_back(field.getSampleSize());
        setup.addOutput(field.getName(), field);
    }
}

void StructDecoderFbImpl::process(const FbSamples& samples)
{
    const auto* field = samples.input<std::uint8_t>();
    for (SizeT i = 0; i < fieldSizes.size(); field += fieldSizes[i++])
        for (SizeT row = 0; row < samples.count(); ++row)
            std::memcpy(samples.output<std::uint8_t>(i) + row * fieldSizes[i], field + row * structSize, fieldSizes[i]);
}

}

END_NAMESPACE_REF_FB_MODULE
