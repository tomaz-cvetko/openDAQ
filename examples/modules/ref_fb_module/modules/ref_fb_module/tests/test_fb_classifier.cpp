#include <opendaq/instance_factory.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <ref_fb_module/module_dll.h>
#include <testutils/testutils.h>

#include <cmath>
#include <numeric>

using namespace daq;

class ClassifierTest : public testing::Test
{
protected:
    void SetUp() override
    {
        const auto logger = Logger();
        context = Context(Scheduler(logger), logger, TypeManager(), nullptr, nullptr);
        createModule(&module, context);
        group = module.createFunctionBlock("RefFBModuleClassifierGroup", nullptr, "group");
        fb = group.addFunctionBlock("RefFBModuleClassifierInstance");

        domain = SignalWithDescriptor(context,
                                      DataDescriptorBuilder()
                                          .setSampleType(SampleType::Int64)
                                          .setTickResolution(Ratio(1, 1000))
                                          .setRule(LinearDataRule(1, 0))
                                          .setUnit(Unit("s", -1, "seconds", "time"))
                                          .build(),
                                      nullptr,
                                      "time");
        input = SignalWithDescriptor(
            context,
            DataDescriptorBuilder().setSampleType(SampleType::Float64).setName("x").setUnit(Unit("V")).setValueRange(Range(0, 4)).build(),
            nullptr,
            "input");
        input.setDomainSignal(domain);
    }

    void connect()
    {
        fb.getInputPorts()[0].connect(input);
        context.getScheduler().waitAll();
        for (const auto& signal : fb.getSignals())
            sinks.push_back(PacketReader(signal));
    }

    void send(const std::vector<double>& values, SizeT packetSize)
    {
        for (SizeT first = 0; first < values.size(); first += packetSize, sent += packetSize)
        {
            const SizeT count = std::min(packetSize, values.size() - first);
            const auto domainPacket = DataPacket(domain.getDescriptor(), count, sent);
            const auto packet = DataPacketWithDomain(domainPacket, input.getDescriptor(), count);
            std::copy_n(values.data() + first, count, static_cast<double*>(packet.getRawData()));
            domain.sendPacket(domainPacket);
            input.sendPacket(packet);
        }
        context.getScheduler().waitAll();
    }

    // The values and times sent since the last call
    std::pair<std::vector<double>, std::vector<Int>> take(SizeT output = 0)
    {
        std::pair<std::vector<double>, std::vector<Int>> result;
        for (const auto& packet : sinks[output].readAll())
        {
            const auto data = packet.asPtrOrNull<IDataPacket>();
            if (!data.assigned())
                continue;
            const auto* values = static_cast<double*>(data.getRawData());
            result.first.insert(result.first.end(), values, values + data.getRawDataSize() / sizeof(double));
            const auto* ticks = static_cast<Int*>(data.getDomainPacket().getData());
            result.second.insert(result.second.end(), ticks, ticks + data.getSampleCount());
        }
        return result;
    }

    std::pair<std::string, std::string> status() const
    {
        const auto container = fb.getStatusContainer();
        return {container.getStatus("ComponentStatus").getValue(), container.getStatusMessage("ComponentStatus")};
    }

    ContextPtr context;
    ModulePtr module;
    FunctionBlockPtr group;
    FunctionBlockPtr fb;
    SignalConfigPtr domain;
    SignalConfigPtr input;
    std::vector<PacketReaderPtr> sinks;
    SizeT sent = 0;
};

TEST_F(ClassifierTest, SharesOfEachBlockAtItsLastSample)
{
    group.setPropertyValue("BlockSize", 4);
    connect();
    // Blocks end at multiples of the block size, so the first sample belongs to none
    send({9, 0, 0.5, 1, 4, 2, 2, 2.9, 3}, 3);
    const auto [shares, times] = take();
    EXPECT_EQ(shares, (std::vector<double>{0.5, 0.25, 0, 0, 0.25, 0, 0, 0.75, 0.25, 0}));
    EXPECT_EQ(times, (std::vector<Int>{4, 8}));
}

TEST_F(ClassifierTest, SamplesOutsideTheClassesAreNotCounted)
{
    group.setPropertyValue("BlockSize", 4);
    group.setPropertyValue("UseCustomClasses", true);
    group.setPropertyValue("CustomClassList", List<IFloat>(1.0, 2.0, 10.0));
    connect();
    send({0, 0, 1.5, 9, 11}, 5);
    EXPECT_EQ(take().first, (std::vector<double>{0.25, 0.25, 0}));
}

TEST_F(ClassifierTest, NotANumberIsNotCounted)
{
    group.setPropertyValue("BlockSize", 2);
    connect();
    send({0, std::nan(""), 0}, 3);
    EXPECT_EQ(take().first, (std::vector<double>{0.5, 0, 0, 0, 0}));
}

TEST_F(ClassifierTest, ClassesFromTheRangeAndWidth)
{
    connect();
    const auto labels = [this] { return fb.getSignals()[0].getDescriptor().getDimensions()[0].getLabels(); };
    EXPECT_EQ(labels(), List<Float>(0, 1, 2, 3, 4));
    group.setPropertyValue("ClassWidth", 3.0);
    EXPECT_EQ(labels(), List<Float>(0, 3, 6));
    group.setPropertyValue("UseCustomInputRange", true);
    group.setPropertyValue("InputLowValue", -3.0);
    group.setPropertyValue("InputHighValue", 3.0);
    EXPECT_EQ(labels(), List<Float>(-3, 0, 3));
}

TEST_F(ClassifierTest, WarnsWhenTheBlockIsNotAWholeNumberOfSamples)
{
    domain.setDescriptor(DataDescriptorBuilderCopy(domain.getDescriptor()).setRule(LinearDataRule(4, 0)).build());
    group.setPropertyValue("BlockSize", 5);
    connect();
    EXPECT_EQ(status(), (std::pair<std::string, std::string>{"Warning", "BlockSize is 1.25 samples at this sample rate; using 1"}));
    group.setPropertyValue("BlockSize", 8);
    EXPECT_EQ(status().first, "Ok");
}

TEST_F(ClassifierTest, BadSettingsAreErrorsUntilFixed)
{
    connect();
    group.setPropertyValue("ClassWidth", 0.0);
    EXPECT_EQ(status(), (std::pair<std::string, std::string>{"Error", "ClassWidth must be above 0"}));
    group.setPropertyValue("ClassWidth", 1e-9);
    EXPECT_EQ(status().first, "Error");
    group.setPropertyValue("UseCustomClasses", true);
    EXPECT_EQ(status().second, "CustomClassList is empty");
    group.setPropertyValue("CustomClassList", List<IFloat>(2.0, 1.0));
    EXPECT_EQ(status().second, "CustomClassList is not ascending");
    group.setPropertyValue("CustomClassList", List<IFloat>(1.0, 2.0));
    EXPECT_EQ(status().first, "Ok");
}

TEST_F(ClassifierTest, OutputName)
{
    connect();
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getName(), "x/Classified");
    EXPECT_FALSE(group.hasProperty("OutputName"));
    fb.setPropertyValue("OutputName", "histogram");
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getName(), "histogram");
}
