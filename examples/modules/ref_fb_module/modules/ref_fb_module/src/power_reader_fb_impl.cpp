#include <coreobjects/eval_value_factory.h>
#include <coreobjects/unit_factory.h>
#include <opendaq/range_factory.h>
#include <ref_fb_module/power_reader_fb_impl.h>

#include <algorithm>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace PowerReader
{

void PowerReaderSettings::declare(const SettingsBinder& bind)
{
    bind(voltageScale, FloatProperty("VoltageScale", 1.0));
    bind(voltageOffset, FloatProperty("VoltageOffset", 0.0));
    bind(currentScale, FloatProperty("CurrentScale", 1.0));
    bind(currentOffset, FloatProperty("CurrentOffset", 0.0));
    bind(customHighValue, FloatProperty("CustomHighValue", 10.0, EvalValue("$UseCustomOutputRange")));
    bind(customLowValue, FloatProperty("CustomLowValue", -10.0, EvalValue("$UseCustomOutputRange")));
    bind(useCustomOutputRange, BoolProperty("UseCustomOutputRange", False));
}

PowerReaderFbImpl::PowerReaderFbImpl(const FbArgs& args)
    : ProcessingFb(CreateType(args.moduleInfo), args, {"Voltage", "Current"}, {"Power"})
{
}

FunctionBlockTypePtr PowerReaderFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModulePowerReader",
                      "Power with reader",
                      "Calculates power using multi reader",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

RangePtr PowerReaderFbImpl::valueRange(const DataDescriptorPtr& voltage, const DataDescriptorPtr& current) const
{
    if (settings.useCustomOutputRange)
        return Range(settings.customLowValue, settings.customHighValue);
    const auto voltageRange = voltage.getValueRange();
    const auto currentRange = current.getValueRange();
    if (!voltageRange.assigned() || !currentRange.assigned())
        return nullptr;
    // Each input's range scaled as the samples are; the products of the ends bound the power for any sign of scale
    const double vh = settings.voltageScale * voltageRange.getHighValue().getFloatValue() + settings.voltageOffset;
    const double vl = settings.voltageScale * voltageRange.getLowValue().getFloatValue() + settings.voltageOffset;
    const double ch = settings.currentScale * currentRange.getHighValue().getFloatValue() + settings.currentOffset;
    const double cl = settings.currentScale * currentRange.getLowValue().getFloatValue() + settings.currentOffset;
    return Range(std::min({vh * ch, vh * cl, vl * ch, vl * cl}), std::max({vh * ch, vh * cl, vl * ch, vl * cl}));
}

void PowerReaderFbImpl::configure(FbSetup& setup)
{
    const auto voltage = setup.inputs()[0].descriptor;
    const auto current = setup.inputs()[1].descriptor;
    if (const auto unit = voltage.getUnit(); unit.assigned() && unit.getSymbol() != "V")
        setup.reject(0, "the unit must be V");
    setup.setOutput(0,
                    DataDescriptorBuilder()
                        .setSampleType(SampleType::Float64)
                        .setUnit(Unit("W", -1, "watt", "power"))
                        .setValueRange(valueRange(voltage, current))
                        .build());
}

void PowerReaderFbImpl::process(const FbSamples& samples)
{
    const double* voltage = samples.input(0);
    const double* current = samples.input(1);
    double* power = samples.output();
    for (SizeT i = 0; i < samples.count(); ++i)
        power[i] = (settings.voltageScale * voltage[i] + settings.voltageOffset) * (settings.currentScale * current[i] + settings.currentOffset);
}

}

END_NAMESPACE_REF_FB_MODULE
