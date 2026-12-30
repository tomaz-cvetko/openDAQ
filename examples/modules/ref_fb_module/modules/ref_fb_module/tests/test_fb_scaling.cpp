#include <opendaq/instance_factory.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <ref_fb_module/module_dll.h>
#include <testutils/testutils.h>

#include <cmath>

using namespace daq;

class ScalingTest : public testing::Test
{
protected:
    void SetUp() override
    {
        const auto logger = Logger();
        context = Context(Scheduler(logger), logger, TypeManager(), nullptr, nullptr);
        createModule(&module, context);
        group = module.createFunctionBlock("RefFBModuleScalingGroup", nullptr, "scaling");

        domain = SignalWithDescriptor(context,
                                      DataDescriptorBuilder()
                                          .setSampleType(SampleType::Int64)
                                          .setTickResolution(Ratio(1, 1000))
                                          .setRule(LinearDataRule(1, 0))
                                          .setUnit(Unit("s", -1, "seconds", "time"))
                                          .build(),
                                      nullptr,
                                      "time");
        input = SignalWithDescriptor(context, descriptor().build(), nullptr, "input");
        input.setDomainSignal(domain);
    }

    static DataDescriptorBuilderPtr descriptor()
    {
        return DataDescriptorBuilder().setSampleType(SampleType::Int32).setName("x").setUnit(Unit("V")).setValueRange(Range(-1, 2));
    }

    FunctionBlockPtr addConnected()
    {
        const auto fb = group.addFunctionBlock("RefFBModuleScalingInstance");
        fb.getInputPorts()[0].connect(input);
        context.getScheduler().waitAll();
        return fb;
    }

    static StringPtr status(const FunctionBlockPtr& fb)
    {
        return fb.getStatusContainer().getStatus("ComponentStatus").getValue();
    }

    ContextPtr context;
    ModulePtr module;
    FunctionBlockPtr group;
    SignalConfigPtr domain;
    SignalConfigPtr input;
};

TEST_F(ScalingTest, ScalesAndKeepsTheDomain)
{
    group.setPropertyValue("Scale", 2.0);
    group.setPropertyValue("Offset", 1.0);
    const auto fb = addConnected();
    const auto reader = StreamReader<double, Int>(fb.getSignals()[0]);

    const auto domainPacket = DataPacket(domain.getDescriptor(), 3, 7);
    const auto packet = DataPacketWithDomain(domainPacket, input.getDescriptor(), 3);
    auto* data = static_cast<std::int32_t*>(packet.getRawData());
    data[0] = 0;
    data[1] = 1;
    data[2] = -5;
    domain.sendPacket(domainPacket);
    input.sendPacket(packet);
    context.getScheduler().waitAll();

    SizeT count = 0;
    reader.read(nullptr, &count);  // the descriptor event
    double values[3]{};
    Int ticks[3]{};
    count = 3;
    reader.readWithDomain(values, ticks, &count);
    ASSERT_EQ(count, 3u);
    EXPECT_EQ(std::vector<double>(values, values + 3), (std::vector<double>{1, 3, -9}));
    EXPECT_EQ(std::vector<Int>(ticks, ticks + 3), (std::vector<Int>{7, 8, 9}));
}

TEST_F(ScalingTest, OutputDescriptor)
{
    const auto fb = addConnected();
    group.setPropertyValue("Scale", -3.0);
    DataDescriptorPtr output = fb.getSignals()[0].getDescriptor();
    EXPECT_EQ(output.getName(), "x/Scaled");
    EXPECT_EQ(output.getUnit(), Unit("V"));
    EXPECT_EQ(output.getValueRange(), Range(-6, 3));

    group.setPropertyValue("UseCustomOutputRange", true);
    group.setPropertyValue("OutputLowValue", -40.0);
    group.setPropertyValue("OutputHighValue", 40.0);
    fb.setPropertyValue("OutputName", "force");
    group.setPropertyValue("OutputUnit", "N");
    output = fb.getSignals()[0].getDescriptor();
    EXPECT_EQ(output.getName(), "force");
    EXPECT_EQ(output.getUnit(), Unit("N"));
    EXPECT_EQ(output.getValueRange(), Range(-40, 40));
}

TEST_F(ScalingTest, EachInstanceHasItsOwnOutputName)
{
    const auto named = addConnected();
    const auto other = addConnected();
    named.setPropertyValue("OutputName", "force");
    group.setPropertyValue("Scale", 2.0);
    EXPECT_EQ(named.getSignals()[0].getDescriptor().getName(), "force");
    EXPECT_EQ(other.getSignals()[0].getDescriptor().getName(), "x/Scaled");
    EXPECT_FALSE(group.hasProperty("OutputName"));
}

TEST_F(ScalingTest, CustomRangeUpsideDownIsAnErrorUntilFixed)
{
    const auto fb = addConnected();
    group.setPropertyValue("UseCustomOutputRange", true);
    group.setPropertyValue("OutputLowValue", 20.0);
    EXPECT_EQ(status(fb), "Error");
    group.setPropertyValue("OutputHighValue", 30.0);
    EXPECT_EQ(status(fb), "Ok");
}

TEST_F(ScalingTest, InputWithoutARange)
{
    input.setDescriptor(descriptor().setValueRange(nullptr).build());
    const auto fb = addConnected();
    EXPECT_EQ(status(fb), "Ok");
    EXPECT_FALSE(fb.getSignals()[0].getDescriptor().getValueRange().assigned());
}
