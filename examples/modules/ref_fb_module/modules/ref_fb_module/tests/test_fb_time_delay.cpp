#include <opendaq/instance_factory.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <ref_fb_module/module_dll.h>
#include <testutils/testutils.h>

using namespace daq;

class TimeDelayTest : public testing::Test
{
protected:
    void SetUp() override
    {
        const auto logger = Logger();
        context = Context(Scheduler(logger), logger, TypeManager(), nullptr, nullptr);
        createModule(&module, context);
        group = module.createFunctionBlock("RefFBModuleTimeDelayGroup", nullptr, "group");
        fb = group.addFunctionBlock("RefFBModuleTimeDelayInstance");

        domain = SignalWithDescriptor(context, timeDescriptor(LinearDataRule(1, 0)), nullptr, "time");
        input = SignalWithDescriptor(context, DataDescriptorBuilder().setSampleType(SampleType::Int64).build(), nullptr, "input");
        input.setDomainSignal(domain);
    }

    static DataDescriptorPtr timeDescriptor(const DataRulePtr& rule)
    {
        return DataDescriptorBuilder()
            .setSampleType(SampleType::Int64)
            .setRule(rule)
            .setTickResolution(Ratio(1, 1000))
            .setUnit(Unit("s", -1, "seconds", "time"))
            .setOrigin("1970-01-01T00:00:00")
            .build();
    }

    void connect()
    {
        fb.getInputPorts()[0].connect(input);
        context.getScheduler().waitAll();
        sink = PacketReader(fb.getSignals()[0]);
    }

    DataPacketPtr packet(SizeT count, Int time, const NumberPtr& valueOffset = nullptr)
    {
        const auto domainPacket = DataPacket(domain.getDescriptor(), count, time);
        return DataPacketWithDomain(domainPacket, input.getDescriptor(), count, valueOffset);
    }

    DataPacketPtr pass(const DataPacketPtr& data)
    {
        domain.sendPacket(data.getDomainPacket());
        input.sendPacket(data);
        context.getScheduler().waitAll();
        DataPacketPtr last;
        for (const auto& received : sink.readAll())
            if (const auto output = received.asPtrOrNull<IDataPacket>(); output.assigned())
                last = output;
        return last;
    }

    std::string status() const { return fb.getStatusContainer().getStatus("ComponentStatus").getValue(); }

    static Int firstTick(const DataPacketPtr& data) { return *static_cast<Int*>(data.getDomainPacket().getData()); }

    ContextPtr context;
    ModulePtr module;
    FunctionBlockPtr group;
    FunctionBlockPtr fb;
    SignalConfigPtr domain;
    SignalConfigPtr input;
    PacketReaderPtr sink;
};

TEST_F(TimeDelayTest, MovesTheTimeOfEverySample)
{
    connect();
    const auto send = [this](Int time)
    {
        const auto data = packet(3, time);
        for (Int i = 0; i < 3; ++i)
            static_cast<Int*>(data.getRawData())[i] = (Int{1} << 60) + time + i;  // exact only as an integer
        const auto output = pass(data);
        EXPECT_EQ(std::memcmp(output.getData(), data.getData(), 3 * sizeof(Int)), 0);
        return firstTick(output);
    };
    EXPECT_EQ(send(0), 0);
    group.setPropertyValue("TimeDelay", 100);
    EXPECT_EQ(send(3), 100003);
    group.setPropertyValue("TimeDelay", -100);
    EXPECT_EQ(send(6), -99994);
}

TEST_F(TimeDelayTest, CopiesArrays)
{
    input.setDescriptor(DataDescriptorBuilder()
                            .setSampleType(SampleType::Float32)
                            .setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 4))))
                            .build());
    connect();
    const auto data = packet(2, 0);
    for (int i = 0; i < 8; ++i)
        static_cast<float*>(data.getRawData())[i] = static_cast<float>(i);
    const auto output = pass(data);
    ASSERT_EQ(output.getRawDataSize(), 8 * sizeof(float));
    EXPECT_EQ(std::memcmp(output.getRawData(), data.getRawData(), 8 * sizeof(float)), 0);
}

TEST_F(TimeDelayTest, CalculatedAndScaledSamplesKeepTheirValues)
{
    input.setDescriptor(DataDescriptorBuilder().setSampleType(SampleType::Int64).setRule(LinearDataRule(2, 1)).build());
    connect();
    const auto output = pass(packet(3, 0, 10));
    const auto* values = static_cast<Int*>(output.getData());
    EXPECT_EQ(std::vector<Int>(values, values + 3), (std::vector<Int>{11, 13, 15}));

    input.setDescriptor(DataDescriptorBuilder()
                            .setSampleType(SampleType::Float64)
                            .setPostScaling(LinearScaling(0.5, 1, SampleType::Int16, ScaledSampleType::Float64))
                            .build());
    const auto scaled = packet(2, 3);
    static_cast<std::int16_t*>(scaled.getRawData())[0] = 4;
    static_cast<std::int16_t*>(scaled.getRawData())[1] = 6;
    const auto scaledOutput = pass(scaled);
    EXPECT_EQ(static_cast<double*>(scaledOutput.getData())[0], 3.0);
    EXPECT_EQ(static_cast<double*>(scaledOutput.getData())[1], 4.0);
}

TEST_F(TimeDelayTest, NeedsALinearDomain)
{
    EXPECT_EQ(status(), "Warning");
    connect();
    EXPECT_EQ(status(), "Ok");
    domain.setDescriptor(timeDescriptor(ExplicitDataRule()));
    context.getScheduler().waitAll();
    EXPECT_EQ(status(), "Error");
    domain.setDescriptor(timeDescriptor(LinearDataRule(1, 0)));
    context.getScheduler().waitAll();
    EXPECT_EQ(status(), "Ok");
}
