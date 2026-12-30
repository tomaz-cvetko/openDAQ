#include <opendaq/instance_factory.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <ref_fb_module/module_dll.h>
#include <testutils/testutils.h>

#include <cmath>
#include <numeric>

using namespace daq;

class StatisticsTest : public testing::Test
{
protected:
    void SetUp() override
    {
        const auto logger = Logger();
        context = Context(Scheduler(logger), logger, TypeManager(), nullptr, nullptr);
        createModule(&module, context);
        group = module.createFunctionBlock("RefFBModuleStatisticsGroup", nullptr, "group");
        fb = group.addFunctionBlock("RefFBModuleStatisticsInstance");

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
            DataDescriptorBuilder().setSampleType(SampleType::Float64).setName("x").setUnit(Unit("V")).setValueRange(Range(0, 300)).build(),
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

static std::vector<double> ramp(SizeT count, double first = 1)
{
    std::vector<double> values(count);
    std::iota(values.begin(), values.end(), first);
    return values;
}

static void expectBlocks(const std::vector<double>& averages, const std::vector<double>& rms, const std::vector<Int>& starts, SizeT size)
{
    ASSERT_EQ(averages.size(), starts.size());
    ASSERT_EQ(rms.size(), starts.size());
    for (SizeT i = 0; i < starts.size(); ++i)
    {
        double sum = 0;
        double squares = 0;
        for (SizeT k = 0; k < size; ++k)
        {
            const double value = static_cast<double>(starts[i]) + 1 + static_cast<double>(k);
            sum += value;
            squares += value * value;
        }
        EXPECT_DOUBLE_EQ(averages[i], sum / static_cast<double>(size)) << i;
        EXPECT_DOUBLE_EQ(rms[i], std::sqrt(squares / static_cast<double>(size))) << i;
    }
}

TEST_F(StatisticsTest, BlocksForAnyPacketSize)
{
    connect();
    for (const SizeT packetSize : {10, 3, 15, 1})
    {
        const Int first = static_cast<Int>(sent);
        send(ramp(30, static_cast<double>(first) + 1), packetSize);
        const auto [averages, times] = take(0);
        const auto [rms, rmsTimes] = take(1);
        ASSERT_EQ(times, (std::vector<Int>{first, first + 10, first + 20})) << packetSize;
        ASSERT_EQ(rmsTimes, times);
        expectBlocks(averages, rms, times, 10);
    }
}

TEST_F(StatisticsTest, Overlap)
{
    group.setPropertyValue("Overlap", 50);
    connect();
    send(ramp(30), 7);
    const auto [averages, times] = take(0);
    ASSERT_EQ(times, (std::vector<Int>{0, 5, 10, 15, 20}));
    expectBlocks(averages, take(1).first, times, 10);
}

TEST_F(StatisticsTest, BlockSizeChangesWhileRunning)
{
    connect();
    send(ramp(10), 10);
    ASSERT_EQ(take(0).second, (std::vector<Int>{0}));
    take(1);
    group.setPropertyValue("BlockSize", 5);
    send(ramp(10, 11), 10);
    const auto [averages, times] = take(0);
    ASSERT_EQ(times, (std::vector<Int>{10, 15}));
    expectBlocks(averages, take(1).first, times, 5);
}

TEST_F(StatisticsTest, OutputDescriptors)
{
    connect();
    const auto check = [this](SizeT index, const std::string& name)
    {
        const DataDescriptorPtr output = fb.getSignals()[index].getDescriptor();
        EXPECT_EQ(output.getName(), name);
        EXPECT_EQ(output.getUnit(), Unit("V"));
        EXPECT_EQ(output.getValueRange(), Range(0, 300));
    };
    check(0, "x/Avg");
    check(1, "x/Rms");
    EXPECT_EQ(fb.getSignals()[0].getDomainSignal(), fb.getSignals()[1].getDomainSignal());
    EXPECT_EQ(fb.getSignals()[0].getDomainSignal().getDescriptor().getRule().getParameters().get("delta"), 10);
}

TEST_F(StatisticsTest, Statuses)
{
    EXPECT_EQ(status().first, "Warning");
    connect();
    EXPECT_EQ(status().first, "Ok");

    domain.setDescriptor(DataDescriptorBuilderCopy(domain.getDescriptor()).setRule(ExplicitDataRule()).build());
    context.getScheduler().waitAll();
    EXPECT_EQ(status().first, "Error");
}

TEST_F(StatisticsTest, SettingsAreOnlyOnTheGroup)
{
    ASSERT_TRUE(group.hasProperty("BlockSize"));
    ASSERT_FALSE(fb.hasProperty("BlockSize"));
    ASSERT_EQ(group.getInputPorts().getCount(), 0u);
}
