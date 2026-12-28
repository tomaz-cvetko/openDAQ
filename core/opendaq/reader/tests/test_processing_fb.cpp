#include <coreobjects/unit_factory.h>
#include <gtest/gtest.h>
#include <opendaq/common_settings_fb_impl.h>
#include <opendaq/context_factory.h>
#include <opendaq/dimension_factory.h>
#include <opendaq/input_port_factory.h>
#include <opendaq/logger_factory.h>
#include <opendaq/processing_fb_impl.h>
#include <opendaq/range_factory.h>
#include <opendaq/scheduler_factory.h>
#include <opendaq/signal_factory.h>
#include <opendaq/work_factory.h>

#include <atomic>
#include <cmath>
#include <future>
#include <memory>
#include <thread>

namespace processing_fb_tests
{

using namespace daq;

struct ScaleSettings
{
    double scale;
    double offset;

    void declare(const SettingsBinder& bind)
    {
        bind(scale, FloatProperty("Scale", 1.0));
        bind(offset, FloatProperty("Offset", 0.0));
    }
};

class ScaleFb final : public ProcessingFb<ScaleSettings>
{
public:
    explicit ScaleFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Output"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestScaleInstance", "Scale", "", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestScale", "Scale group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "TestScaleInstance");
    }

private:
    void configure(FbSetup& setup) override
    {
        const auto range = setup.inputs()[0].descriptor.getValueRange();
        const auto scaled = [this](const NumberPtr& value) { return settings.scale * value.getFloatValue() + settings.offset; };
        setup.setOutput(0,
                        DataDescriptorBuilder()
                            .setSampleType(SampleType::Float64)
                            .setValueRange(daq::Range(scaled(range.getLowValue()), scaled(range.getHighValue())))
                            .build());
    }

    void process(const FbBlock& block) override
    {
        for (SizeT i = 0; i < block.count(); ++i)
            block.output()[i] = settings.scale * block.input()[i] + settings.offset;
    }
};

using ScaleParentFb = CommonSettingsFb<ScaleFb>;

// Inputs in another unit than the first one read are left out of the sum
class SumFb final : public ProcessingFb<>
{
public:
    explicit SumFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"SumPort"}, {"Sum"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestSum", "Sum", "Sums equal-rate signals", FunctionBlockInputPolicy::OneAlwaysEmpty, moduleInfo);
    }

private:
    void configure(FbSetup& setup) override
    {
        DataDescriptorPtr first;
        double low = 0;
        double high = 0;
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
            if (const auto range = descriptor.getValueRange(); range.assigned())
            {
                low += range.getLowValue().getFloatValue();
                high += range.getHighValue().getFloatValue();
            }
        }
        setup.setOutput(0,
                        DataDescriptorBuilder()
                            .setSampleType(SampleType::Float64)
                            .setUnit(first.getUnit())
                            .setValueRange(low < high ? daq::Range(low, high) : daq::Range(-10, 10))
                            .build());
    }

    void process(const FbBlock& block) override
    {
        double* sum = block.output();
        std::fill_n(sum, block.count(), 0.0);
        for (SizeT slot = 0; slot < block.inputCount(); ++slot)
            if (const double* in = block.input(slot))
                for (SizeT i = 0; i < block.count(); ++i)
                    sum[i] += in[i];
    }
};

struct StatisticsSettings
{
    SizeT blockSize;
    SizeT overlap;

    void declare(const SettingsBinder& bind)
    {
        bind(blockSize, IntPropertyBuilder("BlockSize", 10).setMinValue(1).build());
        bind(overlap, IntPropertyBuilder("Overlap", 0).setMinValue(0).setMaxValue(99).setUnit(Unit("%")).build());
    }
};

class StatisticsFb final : public ProcessingFb<StatisticsSettings>
{
public:
    explicit StatisticsFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Avg", "Rms"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestStatisticsInstance", "Statistics instance", "Average and RMS per block", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestStatistics", "Statistics", "Common settings of nested statistics instances", FunctionBlockInputPolicy::Fixed,
                          moduleInfo, "TestStatisticsInstance");
    }

private:
    void configure(FbSetup& setup) override
    {
        const auto input = setup.inputs()[0].descriptor;
        const auto statistic = [&](const char* suffix)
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

    void process(const FbBlock& block) override
    {
        for (SizeT row = 0; row < block.count(); ++row)
        {
            const double* in = block.window(row);
            double sum = 0;
            double squares = 0;
            for (SizeT i = 0; i < settings.blockSize; ++i)
            {
                sum += in[i];
                squares += in[i] * in[i];
            }
            block.output(0)[row] = sum / static_cast<double>(settings.blockSize);
            block.output(1)[row] = std::sqrt(squares / static_cast<double>(settings.blockSize));
        }
    }
};

using StatisticsParentFb = CommonSettingsFb<StatisticsFb>;

struct LimitSettings
{
    double limit;
    void declare(const SettingsBinder& bind) { bind(limit, FloatProperty("Limit", 5.0)); }
};

class LimitFb final : public ProcessingFb<LimitSettings>
{
public:
    explicit LimitFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Limit", "Limit", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, setup.inputs()[0].descriptor);
        setup.setWindow(3, 1);
    }

    void process(const FbBlock& block) override
    {
        for (SizeT i = 0; i < block.count(); ++i)
        {
            if (block.window(i)[2] > settings.limit)
                throw std::runtime_error("over the limit");
            block.output()[i] = block.window(i)[2];
        }
    }
};

struct Source
{
    SignalConfigPtr value;
    SignalConfigPtr domain;
    DataDescriptorPtr domainDescriptor;

    Source(const ContextPtr& context,
           const std::string& id,
           const DataDescriptorPtr& valueDescriptor,
           Int ticksPerSecond = 1000,
           const DataRulePtr& rule = LinearDataRule(1, 0))
    {
        domainDescriptor = DataDescriptorBuilder()
                               .setSampleType(SampleType::Int64)
                               .setTickResolution(Ratio(1, ticksPerSecond))
                               .setOrigin("1970-01-01T00:00:00")
                               .setRule(rule)
                               .setUnit(Unit("s", -1, "seconds", "time"))
                               .build();
        domain = SignalWithDescriptor(context, domainDescriptor, nullptr, id + "_time");
        value = SignalWithDescriptor(context, valueDescriptor, nullptr, id);
        value.setDomainSignal(domain);
    }

    template <typename T>
    void send(Int offset, const std::vector<T>& samples)
    {
        const auto domainPacket = DataPacket(domain.getDescriptor(), samples.size(), offset);
        const auto packet = DataPacketWithDomain(domainPacket, value.getDescriptor(), samples.size());
        std::copy(samples.begin(), samples.end(), static_cast<T*>(packet.getRawData()));
        domain.sendPacket(domainPacket);
        value.sendPacket(packet);
    }
};

struct Sink
{
    InputPortConfigPtr port;

    Sink(const ContextPtr& context, const SignalPtr& signal)
    {
        port = InputPort(context, nullptr, "sink");
        port.connect(signal);
    }

    std::vector<double> values;
    std::vector<Int> ticks;

    void take()
    {
        for (PacketPtr packet = port.getConnection().dequeue(); packet.assigned(); packet = port.getConnection().dequeue())
        {
            const auto data = packet.asPtrOrNull<IDataPacket>();
            if (!data.assigned())
                continue;
            const SizeT size = data.getRawDataSize();
            if (data.getDataDescriptor().getSampleType() == SampleType::UInt8)
                for (SizeT i = 0; i < size; ++i)
                    values.push_back(static_cast<std::uint8_t*>(data.getRawData())[i]);
            else
                values.insert(values.end(), static_cast<double*>(data.getRawData()), static_cast<double*>(data.getRawData()) + size / sizeof(double));
            auto* tick = static_cast<Int*>(data.getDomainPacket().getData());
            ticks.insert(ticks.end(), tick, tick + data.getSampleCount());
        }
    }
};

class ProcessingFbTest : public testing::Test
{
protected:
    ContextPtr context = [] { const auto logger = Logger(); return Context(Scheduler(logger, 2), logger, TypeManager(), nullptr, nullptr); }();

    template <typename Fb>
    FunctionBlockPtr create()
    {
        return createWithImplementation<IFunctionBlock, Fb>(FbArgs{nullptr, context, nullptr, "fb"});
    }

    static DataDescriptorBuilderPtr number(SampleType type = SampleType::Float64)
    {
        return DataDescriptorBuilder().setSampleType(type).setName("x").setUnit(Unit("V")).setValueRange(daq::Range(-1, 2));
    }

    static std::string status(const FunctionBlockPtr& fb) { return fb.getStatusContainer().getStatus("ComponentStatus").getValue(); }
    static std::string message(const FunctionBlockPtr& fb) { return fb.getStatusContainer().getStatusMessage("ComponentStatus"); }

    void wait() { context.getScheduler().waitAll(); }
    void TearDown() override { wait(); }
};

using V = std::vector<double>;
using Ticks = std::vector<Int>;

TEST_F(ProcessingFbTest, ScalingInstancesFollowTheirParent)
{
    const auto parent = create<ScaleParentFb>();
    parent.setPropertyValue("Scale", 2.0);
    const auto a = parent.addFunctionBlock("TestScaleInstance");
    const auto b = parent.addFunctionBlock("TestScaleInstance");
    ASSERT_EQ(a.getLocalId(), "TestScaleInstance_1");
    ASSERT_EQ(b.getLocalId(), "TestScaleInstance_2");
    ASSERT_FALSE(a.hasProperty("Scale"));
    ASSERT_EQ(status(a), "Warning");

    Source sa(context, "a", number(SampleType::Int16).build());
    Source sb(context, "b", number().build());
    a.getInputPorts()[0].connect(sa.value);
    b.getInputPorts()[0].connect(sb.value);
    wait();
    ASSERT_EQ(status(a), "Ok");
    Sink oa(context, a.getSignals()[0]);
    Sink ob(context, b.getSignals()[0]);

    sa.send<std::int16_t>(0, {1, 2, 3});
    sb.send<double>(100, {0.5});
    wait();
    parent.setPropertyValue("Offset", 10.0);
    sa.send<std::int16_t>(3, {4});
    wait();
    oa.take();
    ob.take();
    EXPECT_EQ(oa.values, (V{2, 4, 6, 18}));
    EXPECT_EQ(oa.ticks, (Ticks{0, 1, 2, 3}));
    EXPECT_EQ(ob.values, V{1});
    EXPECT_EQ(ob.ticks, Ticks{100});
    const DataDescriptorPtr output = a.getSignals()[0].getDescriptor();
    EXPECT_EQ(output.getValueRange(), daq::Range(8, 14));
}

TEST_F(ProcessingFbTest, InvisibleInstanceFollowsToo)
{
    const auto parent = create<ScaleParentFb>();
    const auto fb = parent.addFunctionBlock("TestScaleInstance");
    fb.setVisible(false);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    parent.setPropertyValue("Scale", 3.0);
    source.send<double>(0, {1});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{3});
}

TEST_F(ProcessingFbTest, SavedIdIsKept)
{
    const auto parent = create<ScaleParentFb>();
    const auto config = PropertyObject();
    config.addProperty(StringProperty("LocalId", "saved"));
    EXPECT_EQ(parent.addFunctionBlock("TestScaleInstance", config).getLocalId(), "saved");
    EXPECT_THROW(parent.addFunctionBlock("Other"), InvalidParameterException);
}

TEST_F(ProcessingFbTest, BatchUpdateConfiguresOnce)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    const auto port = InputPort(context, nullptr, "events");
    port.connect(fb.getSignals()[0]);
    while (port.getConnection().dequeue().assigned())
    {
    }
    fb.beginUpdate();
    fb.setPropertyValue("Scale", 2.0);
    fb.setPropertyValue("Offset", 1.0);
    fb.endUpdate();
    EXPECT_EQ(port.getConnection().getPacketCount(), 1u);
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-1, 5));
}

TEST_F(ProcessingFbTest, ScalingRejectsArraysAndRecovers)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 4)))).build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
    source.value.setDescriptor(number().build());
    wait();
    EXPECT_EQ(status(fb), "Ok");
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {7});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{7});
}

TEST_F(ProcessingFbTest, SumLeavesOutAnotherUnitAndRemovesPorts)
{
    const auto fb = create<SumFb>();
    ASSERT_EQ(fb.getInputPorts().getCount(), 1u);
    Source a(context, "a", number().build());
    Source b(context, "b", number(SampleType::Int32).build());
    Source amps(context, "c", number().setUnit(Unit("A")).build());
    fb.getInputPorts()[0].connect(a.value);
    fb.getInputPorts()[1].connect(b.value);
    fb.getInputPorts()[2].connect(amps.value);
    wait();
    ASSERT_EQ(fb.getInputPorts().getCount(), 4u);
    EXPECT_EQ(status(fb), "Warning");
    EXPECT_NE(message(fb).find("SumPort_3"), std::string::npos) << message(fb);
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-2, 4));

    Sink sink(context, fb.getSignals()[0]);
    a.send<double>(0, {1, 2, 3});
    b.send<std::int32_t>(1, {10, 20});
    amps.send<double>(0, {100, 100, 100});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{12, 23}));
    EXPECT_EQ(sink.ticks, (Ticks{1, 2}));

    // The unit follows the first input that is left: no input has to be judged again
    for (int i = 0; i < 2; ++i)
    {
        fb.getInputPorts()[0].disconnect();
        wait();  // the port leaves on the scheduler
    }
    EXPECT_EQ(fb.getInputPorts().getCount(), 2u);
    EXPECT_EQ(status(fb), "Ok");
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getUnit(), Unit("A"));
}

TEST_F(ProcessingFbTest, StatisticsOverlapsAcrossPacketsAndRestartsAtAGap)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    fb.setPropertyValue("Overlap", 50);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, {0, 1, 2});
    wait();
    source.send<double>(3, {3, 4, 5, 6});
    wait();
    source.send<double>(100, {10, 10});
    wait();
    source.send<double>(102, {20, 20, 30, 30});
    wait();
    avg.take();
    EXPECT_EQ(avg.values, (V{1.5, 3.5, 15, 25}));
    EXPECT_EQ(avg.ticks, (Ticks{0, 2, 100, 102}));
}

TEST_F(ProcessingFbTest, StatisticsWindowChangesWhileRunning)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink rms(context, fb.getSignals()[1]);
    source.send<double>(0, {1, 1, 1});
    wait();
    fb.setPropertyValue("BlockSize", 2);
    source.send<double>(3, {9, 3, 3, 5, 5});
    wait();
    rms.take();
    EXPECT_EQ(rms.values, (V{3, 5}));
    EXPECT_EQ(rms.ticks, (Ticks{4, 6}));
}

TEST_F(ProcessingFbTest, WindowsOfInstancesStartedAtDifferentTimesAlign)
{
    const auto parent = create<StatisticsParentFb>();
    parent.setPropertyValue("BlockSize", 4);
    const auto a = parent.addFunctionBlock("TestStatisticsInstance");
    const auto b = parent.addFunctionBlock("TestStatisticsInstance");
    Source sa(context, "a", number().build());
    Source sb(context, "b", number().build());
    a.getInputPorts()[0].connect(sa.value);
    b.getInputPorts()[0].connect(sb.value);
    const auto sum = createWithImplementation<IFunctionBlock, SumFb>(FbArgs{nullptr, context, nullptr, "sum"});
    wait();
    sum.getInputPorts()[0].connect(a.getSignals()[0]);
    sum.getInputPorts()[1].connect(b.getSignals()[0]);
    wait();
    Sink sink(context, sum.getSignals()[0]);
    sa.send<double>(0, V(16, 1.0));
    sb.send<double>(3, V(13, 2.0));
    wait();
    sink.take();
    EXPECT_EQ(status(sum), "Ok") << message(sum);
    EXPECT_EQ(sink.values, (V{3, 3, 3}));
    EXPECT_EQ(sink.ticks, (Ticks{4, 8, 12}));
}

TEST_F(ProcessingFbTest, SavedParentRestoresItsInstances)
{
    const auto saved = create<StatisticsParentFb>();
    saved.setPropertyValue("BlockSize", 3);
    saved.addFunctionBlock("TestStatisticsInstance");
    saved.removeFunctionBlock(saved.addFunctionBlock("TestStatisticsInstance"));
    saved.addFunctionBlock("TestStatisticsInstance");
    const auto config = PropertyObject();
    config.addProperty(StringProperty("LocalId", "named"));
    saved.addFunctionBlock("TestStatisticsInstance", config);
    const auto serializer = JsonSerializer();
    saved.asPtr<IUpdatable>().serializeForUpdate(serializer);

    const auto loaded = create<StatisticsParentFb>();
    JsonDeserializer().update(loaded.asPtr<IUpdatable>(), serializer.getOutput());
    ASSERT_EQ(loaded.getFunctionBlocks().getCount(), 3u);
    const auto fb = loaded.getFunctionBlocks()[2];
    EXPECT_EQ(fb.getLocalId(), "named");

    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 3});
    wait();
    avg.take();
    EXPECT_EQ(avg.values, V{2});
}

TEST_F(ProcessingFbTest, SettingsChangeWhileDataFlows)
{
    const auto parent = create<ScaleParentFb>();
    std::vector<std::unique_ptr<Source>> sources;
    std::vector<std::unique_ptr<Sink>> sinks;
    for (int i = 0; i < 4; ++i)
    {
        const auto fb = parent.addFunctionBlock("TestScaleInstance");
        sources.push_back(std::make_unique<Source>(context, fmt::format("s{}", i), number().build()));
        fb.getInputPorts()[0].connect(sources.back()->value);
        wait();
        sinks.push_back(std::make_unique<Sink>(context, fb.getSignals()[0]));
    }

    static constexpr int packets = 2000;
    std::vector<std::thread> writers;
    for (auto& source : sources)
        writers.emplace_back([&source] { for (int i = 0; i < packets; ++i) source->send<double>(10 * i, V(10, 1.0)); });
    for (int i = 1; i <= 200; ++i)
        parent.setPropertyValue("Scale", static_cast<double>(i));
    for (auto& writer : writers)
        writer.join();
    wait();

    for (auto& sink : sinks)
    {
        sink->take();
        ASSERT_EQ(sink->values.size(), 10u * packets);
        for (SizeT i = 1; i < sink->values.size(); ++i)
        {
            ASSERT_GE(sink->values[i], sink->values[i - 1]);
            ASSERT_EQ(sink->ticks[i], sink->ticks[i - 1] + 1);
        }
    }
}

TEST_F(ProcessingFbTest, WindowLongerThanOneRead)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 150000);
    Source source(context, "s", number().build(), 1000000);
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, V(400000, 2.0));
    wait();
    avg.take();
    EXPECT_EQ(avg.values, (V{2, 2}));
    EXPECT_EQ(avg.ticks, (Ticks{0, 150000}));
}

TEST_F(ProcessingFbTest, ThrowingProcessStopsUntilASettingChanges)
{
    const auto fb = create<LimitFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 3, 4});
    wait();
    source.send<double>(4, {6, 7});
    wait();
    EXPECT_EQ(message(fb), "over the limit");
    source.send<double>(6, {8});
    wait();
    fb.setPropertyValue("Limit", 100.0);
    EXPECT_EQ(status(fb), "Ok");
    source.send<double>(7, {9, 10, 11, 12});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{3, 4, 11, 12}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 7, 8}));
}

TEST_F(ProcessingFbTest, ClearedSettingReturnsToItsDefault)
{
    const auto parent = create<ScaleParentFb>();
    const auto fb = parent.addFunctionBlock("TestScaleInstance");
    parent.setPropertyValue("Scale", 5.0);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-5, 10));
    parent.clearPropertyValue("Scale");
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-1, 2));
}

TEST_F(ProcessingFbTest, OneInputKeepsMoreThanFiveSecondsQueued)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());  // 1 kHz
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);

    std::promise<void> release;
    const auto blocked = release.get_future().share();
    for (int i = 0; i < 2; ++i)
        context.getScheduler().scheduleWork(Work([blocked] { blocked.wait(); }));
    for (int i = 0; i < 100; ++i)
        source.send<double>(1000 * i, V(1000, 1.0));
    release.set_value();
    wait();
    sink.take();
    EXPECT_EQ(sink.values.size(), 100000u);
}

TEST_F(ProcessingFbTest, ExplicitDomainIsAnErrorUntilItIsLinear)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build(), 1000, ExplicitDataRule());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
    source.domain.setDescriptor(DataDescriptorBuilderCopy(source.domainDescriptor).setRule(LinearDataRule(1, 0)).build());
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {7});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{7});
}

TEST_F(ProcessingFbTest, WindowsCountFromTheRuleStart)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    Source source(context, "s", number().build(), 1000, LinearDataRule(10, 30));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(20, {0, 0, 0, 1, 1, 1, 1});  // ticks 50 to 110; windows start on multiples of 40
    wait();
    avg.take();
    EXPECT_EQ(avg.values, V{1});
    EXPECT_EQ(avg.ticks, Ticks{80});
}

TEST_F(ProcessingFbTest, NewInputDescriptorAppliesFromItsPacketOn)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2});
    source.value.setDescriptor(number(SampleType::Int16).setValueRange(daq::Range(0, 9)).build());
    source.send<std::int16_t>(2, {3, 4});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{1, 2, 3, 4}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2, 3}));
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(0, 9));
}

TEST_F(ProcessingFbTest, ReconnectsAfterADisconnect)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    for (Int i = 0; i < 3; ++i)
    {
        fb.getInputPorts()[0].connect(source.value);
        wait();
        EXPECT_EQ(status(fb), "Ok") << message(fb);
        Sink sink(context, fb.getSignals()[0]);
        source.send<double>(10 * i, {static_cast<double>(i)});
        wait();
        sink.take();
        EXPECT_EQ(sink.values, V{static_cast<double>(i)});
        fb.getInputPorts()[0].disconnect();
        wait();
        EXPECT_EQ(status(fb), "Warning");
    }
}

TEST_F(ProcessingFbTest, RemovedWhileDataFlows)
{
    const auto parent = create<ScaleParentFb>();
    Source source(context, "s", number().build());
    std::atomic<bool> stop{false};
    std::thread writer([&]
    {
        for (Int i = 0; !stop; ++i)
            source.send<double>(10 * i, V(10, 1.0));
    });
    for (int i = 0; i < 100; ++i)
    {
        const auto fb = parent.addFunctionBlock("TestScaleInstance");
        fb.getInputPorts()[0].connect(source.value);
        parent.setPropertyValue("Scale", static_cast<double>(i));
        parent.removeFunctionBlock(fb);
        EXPECT_TRUE(fb.isRemoved());
    }
    stop = true;
    writer.join();
    EXPECT_EQ(parent.getFunctionBlocks().getCount(), 0u);
}

}
