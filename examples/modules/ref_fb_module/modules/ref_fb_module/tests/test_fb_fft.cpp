#include <opendaq/instance_factory.h>
#include <opendaq/module_ptr.h>
#include <opendaq/opendaq.h>
#include <ref_fb_module/module_dll.h>
#include <testutils/testutils.h>

#include <cmath>

using namespace daq;

class FFTTest : public testing::Test
{
protected:
    static constexpr double pi = 3.14159265358979323846;

    void SetUp() override
    {
        const auto logger = Logger();
        context = Context(Scheduler(logger), logger, TypeManager(), nullptr, nullptr);
        createModule(&module, context);
        group = module.createFunctionBlock("RefFBModuleFFTGroup", nullptr, "fft");
        fb = group.addFunctionBlock("RefFBModuleFFTInstance");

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
            DataDescriptorBuilder().setSampleType(SampleType::Float64).setName("x").setUnit(Unit("V")).setValueRange(Range(-7, 5)).build(),
            nullptr,
            "input");
        input.setDomainSignal(domain);
    }

    void connect()
    {
        fb.getInputPorts()[0].connect(input);
        context.getScheduler().waitAll();
        sink = PacketReader(fb.getSignals()[0]);
    }

    // `packetSize` samples per packet, of a cosine with `cycles` periods in `period` samples and an offset of 3
    void sendCosine(SizeT samples, SizeT packetSize, double cycles, double period)
    {
        for (SizeT first = 0; first < samples; first += packetSize)
        {
            const SizeT count = std::min(packetSize, samples - first);
            const auto domainPacket = DataPacket(domain.getDescriptor(), count, first);
            const auto packet = DataPacketWithDomain(domainPacket, input.getDescriptor(), count);
            auto* data = static_cast<double*>(packet.getRawData());
            for (SizeT i = 0; i < count; ++i)
                data[i] = 3 + 2 * std::cos(2 * pi * cycles * static_cast<double>(first + i) / period);
            domain.sendPacket(domainPacket);
            input.sendPacket(packet);
        }
        context.getScheduler().waitAll();
    }

    void takeSpectra(std::vector<std::vector<double>>& spectra, std::vector<Int>& ticks)
    {
        for (const auto& packet : sink.readAll())
        {
            const auto data = packet.asPtrOrNull<IDataPacket>();
            if (!data.assigned())
                continue;
            const SizeT lines = data.getRawDataSize() / sizeof(double) / data.getSampleCount();
            const auto* values = static_cast<double*>(data.getRawData());
            const auto* domainTicks = static_cast<Int*>(data.getDomainPacket().getData());
            for (SizeT i = 0; i < data.getSampleCount(); ++i)
            {
                spectra.emplace_back(values + i * lines, values + (i + 1) * lines);
                ticks.push_back(domainTicks[i]);
            }
        }
    }

    ContextPtr context;
    ModulePtr module;
    FunctionBlockPtr group;
    FunctionBlockPtr fb;
    SignalConfigPtr domain;
    SignalConfigPtr input;
    PacketReaderPtr sink;
};

TEST_F(FFTTest, LineAmplitudesAndFrequencies)
{
    group.setPropertyValue("LineCount", 16);
    connect();
    sendCosine(100, 7, 4, 32);

    std::vector<std::vector<double>> spectra;
    std::vector<Int> ticks;
    takeSpectra(spectra, ticks);
    ASSERT_EQ(ticks, (std::vector<Int>{0, 32, 64}));
    for (const auto& spectrum : spectra)
    {
        ASSERT_EQ(spectrum.size(), 16u);
        for (SizeT line = 0; line < 16; ++line)
            EXPECT_NEAR(spectrum[line], line == 3 ? 2.0 : 0.0, 1e-5) << line;
    }

    const DataDescriptorPtr output = fb.getSignals()[0].getDescriptor();
    const auto labels = output.getDimensions()[0].getLabels();
    EXPECT_DOUBLE_EQ(static_cast<double>(labels[3]), 125.0);
    EXPECT_DOUBLE_EQ(static_cast<double>(labels[15]), 500.0);
    EXPECT_EQ(output.getUnit(), Unit("V"));
    EXPECT_EQ(output.getValueRange(), Range(0, 7));
}

TEST_F(FFTTest, HalfTheSampleRateHasItsFullAmplitude)
{
    group.setPropertyValue("LineCount", 8);
    connect();
    sendCosine(16, 16, 8, 16);

    std::vector<std::vector<double>> spectra;
    std::vector<Int> ticks;
    takeSpectra(spectra, ticks);
    ASSERT_EQ(spectra.size(), 1u);
    EXPECT_NEAR(spectra[0][7], 2.0, 1e-5);
}

TEST_F(FFTTest, LineCountChangesWhileRunning)
{
    group.setPropertyValue("LineCount", 16);
    connect();
    sendCosine(64, 64, 4, 32);
    group.setPropertyValue("LineCount", 60000);
    sendCosine(300000, 1000, 100, 1000);

    std::vector<std::vector<double>> spectra;
    std::vector<Int> ticks;
    takeSpectra(spectra, ticks);
    ASSERT_GE(spectra.size(), 3u);
    EXPECT_EQ(spectra.back().size(), 60000u);
    EXPECT_NEAR(spectra.back()[100 * 120 - 1], 2.0, 1e-3);
}
