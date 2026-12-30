#include <coreobjects/unit_factory.h>
#include <gtest/gtest.h>
#include <opendaq/binary_data_packet_factory.h>
#include <opendaq/common_settings_fb_impl.h>
#include <opendaq/context_factory.h>
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/data_rule_factory.h>
#include <opendaq/logger_factory.h>
#include <opendaq/packet_factory.h>
#include <opendaq/reader_factory.h>
#include <opendaq/packet_sink_fb_impl.h>
#include <opendaq/scheduler_factory.h>
#include <opendaq/signal_factory.h>

#include <map>
#include <thread>

namespace packet_sink_fb_tests
{

using namespace daq;

struct LogSettings
{
    bool binaryOnly;
    bool fail;

    void declare(const SettingsBinder& bind)
    {
        bind(binaryOnly, BoolProperty("BinaryOnly", False));
        bind(fail, BoolProperty("Fail", False));
    }
};

// Notes the size of every packet with its port
class LogFb final : public PacketSinkFb<LogSettings>
{
public:
    explicit LogFb(const FbArgs& args, bool dynamic)
        : PacketSinkFb(makeFbType("Log", "Log", "", dynamic ? FunctionBlockInputPolicy::OneAlwaysEmpty : FunctionBlockInputPolicy::Fixed, nullptr),
                       args,
                       dynamic ? std::vector<std::string>{"In"} : std::vector<std::string>{"A", "B"})
    {
    }

    std::vector<std::pair<std::string, SizeT>> log;
    using PacketSinkFb::showWarning;

private:
    void configure(PacketSinkSetup& setup) override
    {
        for (SizeT i = 0; i < setup.inputs().size(); ++i)
            if (const auto descriptor = setup.inputs()[i].descriptor;
                settings.binaryOnly && descriptor.assigned() && descriptor.getSampleType() != SampleType::Binary)
                setup.reject(i, "not binary");
    }

    void receive(const PacketInput& input, const DataPacketPtr& packet) override
    {
        if (settings.fail)
            throw std::runtime_error("disk full");
        log.emplace_back(input.port.getLocalId(), packet.getDataSize());
    }
};

// Sends the size of every packet, at the packet's place in the sequence. Nested in a group
class SizeFb final : public PacketSinkFb<LogSettings>
{
public:
    explicit SizeFb(const FbArgs& args)
        : PacketSinkFb(CreateType(args.moduleInfo), args, {"Input"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("Size", "Size", "", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("SizeGroup", "Size group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "Size");
    }

private:
    void configure(PacketSinkSetup& setup) override
    {
        if (settings.binaryOnly && setup.inputs()[0].descriptor.getSampleType() != SampleType::Binary)
            return setup.reject(0, "not binary");
        const auto integers = DataDescriptorBuilder().setSampleType(SampleType::Int64);
        setup.addOutput("Size", integers.build(), integers.setRule(ExplicitDataRule()).build());
    }

    void receive(const PacketInput& /*input*/, const DataPacketPtr& packet) override
    {
        send(0, received++, static_cast<Int>(packet.getDataSize()));
    }

    Int received = 0;
};

struct PortSettings
{
    Int ports;
    void declare(const SettingsBinder& bind) { bind(ports, IntProperty("Ports", 1)); }
};

// As many ports as the setting says. Counts the packets of each in a commit from inside receive
class PortsFb final : public PacketSinkFb<PortSettings>
{
public:
    explicit PortsFb(const FbArgs& args)
        : PacketSinkFb(makeFbType("Ports", "Ports", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"In0"})
    {
    }

    std::map<std::string, int> packets;

private:
    void settingsChanged() override
    {
        std::vector<std::string> ids;
        for (Int i = 0; i < settings.ports; ++i)
            ids.push_back("In" + std::to_string(i));
        setInputs(ids);
    }

    void configure(PacketSinkSetup& /*setup*/) override {}

    void receive(const PacketInput& input, const DataPacketPtr& /*packet*/) override
    {
        const auto before = packets[input.port.getLocalId()];
        const bool ran = currentRun().commit([&] { ++packets[input.port.getLocalId()]; });
        if (!ran || packets[input.port.getLocalId()] != before + 1)
            throw std::logic_error("the commit did not run at once");
    }
};

class PacketSinkFbTest : public testing::Test
{
protected:
    void create(bool dynamic)
    {
        fb = createWithImplementation<IFunctionBlock, LogFb>(FbArgs{nullptr, context, nullptr, "fb"}, dynamic);
        impl = static_cast<LogFb*>(fb.getObject());
    }

    SignalConfigPtr signal(SampleType type, const std::string& id) const
    {
        const auto descriptor = DataDescriptorBuilder().setSampleType(type).build();
        return SignalWithDescriptor(context, descriptor, nullptr, id);
    }

    static void send(const SignalConfigPtr& signal, SizeT count) { signal.sendPacket(DataPacket(signal.getDescriptor(), count)); }

    static void sendBinary(const SignalConfigPtr& signal, SizeT bytes)
    {
        signal.sendPacket(BinaryDataPacket(nullptr, signal.getDescriptor(), bytes));
    }

    std::string status() const { return fb.getStatusContainer().getStatus("ComponentStatus").getValue(); }
    std::string message() const { return fb.getStatusContainer().getStatusMessage("ComponentStatus"); }

    std::vector<std::string> ports() const
    {
        std::vector<std::string> ids;
        for (const auto& port : fb.getInputPorts())
            ids.push_back(port.getLocalId());
        return ids;
    }

    void wait() const { context.getScheduler().waitAll(); }
    void TearDown() override { wait(); }

    using Log = std::vector<std::pair<std::string, SizeT>>;
    using Ids = std::vector<std::string>;

    ContextPtr context = [] { const auto logger = Logger(); return Context(Scheduler(logger, 2), logger, TypeManager(), nullptr, nullptr); }();
    FunctionBlockPtr fb;
    LogFb* impl = nullptr;
};

TEST_F(PacketSinkFbTest, GetsPacketsOfAnyType)
{
    create(false);
    EXPECT_EQ(message(), "No signals connected!");
    const auto image = signal(SampleType::Binary, "image");
    const auto number = signal(SampleType::Int16, "number");
    fb.getInputPorts()[0].connect(image);
    fb.getInputPorts()[1].connect(number);
    wait();
    EXPECT_EQ(status(), "Ok") << message();
    sendBinary(image, 7);
    wait();
    send(number, 3);
    wait();
    EXPECT_EQ(impl->log, (Log{{"A", 7}, {"B", 6}}));
}

TEST_F(PacketSinkFbTest, FreePortFollowsTheConnections)
{
    create(true);
    const auto a = signal(SampleType::Int16, "a");
    const auto b = signal(SampleType::Int16, "b");
    EXPECT_EQ(ports(), (Ids{"In_1"}));
    fb.getInputPorts()[0].connect(a);
    fb.getInputPorts()[1].connect(b);
    EXPECT_EQ(ports(), (Ids{"In_1", "In_2", "In_3"}));
    wait();
    EXPECT_EQ(status(), "Ok") << message();
    fb.getInputPorts()[0].disconnect();
    EXPECT_EQ(ports(), (Ids{"In_2", "In_3"}));
    send(b, 1);
    wait();
    EXPECT_EQ(impl->log, (Log{{"In_2", 2}}));

    fb.getInputPorts()[0].connect(a);
    EXPECT_EQ(ports(), (Ids{"In_2", "In_3"}));
    send(a, 2);
    send(b, 2);
    wait();
    EXPECT_EQ(impl->log, (Log{{"In_2", 2}, {"In_2", 4}}));
}

TEST_F(PacketSinkFbTest, RejectedInputs)
{
    create(true);
    fb.setPropertyValue("BinaryOnly", True);
    const auto image = signal(SampleType::Binary, "image");
    const auto number = signal(SampleType::Int16, "number");
    fb.getInputPorts()[0].connect(number);
    wait();
    EXPECT_EQ(status(), "Error");
    EXPECT_EQ(message(), "In_1: not binary");
    fb.getInputPorts()[1].connect(image);
    wait();
    EXPECT_EQ(status(), "Warning");
    EXPECT_EQ(message(), "In_1: not binary");
    send(number, 1);
    sendBinary(image, 5);
    wait();
    EXPECT_EQ(impl->log, (Log{{"In_2", 5}}));
    fb.setPropertyValue("BinaryOnly", False);
    EXPECT_EQ(status(), "Ok") << message();

    create(false);
    fb.setPropertyValue("BinaryOnly", True);
    fb.getInputPorts()[0].connect(image);
    fb.getInputPorts()[1].connect(number);
    wait();
    EXPECT_EQ(status(), "Error");
}

TEST_F(PacketSinkFbTest, ThrowingReceiveStopsUntilConfigure)
{
    create(false);
    fb.setPropertyValue("Fail", True);
    const auto a = signal(SampleType::Int16, "a");
    fb.getInputPorts()[0].connect(a);
    send(a, 1);
    wait();
    EXPECT_EQ(status(), "Error");
    EXPECT_EQ(message(), "disk full");
    fb.setPropertyValue("Fail", False);
    EXPECT_EQ(status(), "Ok") << message();
    send(a, 1);
    wait();
    EXPECT_EQ(impl->log.size(), 1u);
}

TEST_F(PacketSinkFbTest, WarningWhileRunning)
{
    create(false);
    const auto a = signal(SampleType::Int16, "a");
    fb.getInputPorts()[0].connect(a);
    wait();
    impl->showWarning("slow");
    EXPECT_EQ(status(), "Warning");
    EXPECT_EQ(message(), "slow");
    impl->showWarning("");
    EXPECT_EQ(status(), "Ok");
}

TEST_F(PacketSinkFbTest, SignalWithoutADescriptor)
{
    create(false);
    const auto a = Signal(context, nullptr, "a");
    fb.getInputPorts()[0].connect(a);
    wait();
    EXPECT_EQ(message(), "A: the signal has no descriptor");
    a.setDescriptor(DataDescriptorBuilder().setSampleType(SampleType::Int16).build());
    wait();
    EXPECT_EQ(status(), "Ok") << message();
}

TEST_F(PacketSinkFbTest, PortsFollowASetting)
{
    fb = createWithImplementation<IFunctionBlock, PortsFb>(FbArgs{nullptr, context, nullptr, "fb"});
    auto& packets = static_cast<PortsFb*>(fb.getObject())->packets;
    const auto a = signal(SampleType::Int16, "a");
    const auto b = signal(SampleType::Int16, "b");
    fb.getInputPorts()[0].connect(a);
    fb.setPropertyValue("Ports", 2);
    EXPECT_EQ(ports(), (Ids{"In0", "In1"}));
    EXPECT_EQ(fb.getInputPorts()[0].getSignal(), a);
    fb.getInputPorts()[1].connect(b);
    wait();
    send(a, 1);
    send(b, 1);
    wait();
    EXPECT_EQ(status(), "Ok") << message();
    EXPECT_EQ(packets, (std::map<std::string, int>{{"In0", 1}, {"In1", 1}}));

    fb.setPropertyValue("Ports", 1);
    EXPECT_EQ(ports(), (Ids{"In0"}));
    EXPECT_EQ(b.getConnections().getCount(), 0u);
    send(a, 1);
    wait();
    EXPECT_EQ(packets["In0"], 2);

    std::thread sender([&a] { for (int i = 0; i < 2000; ++i) send(a, 1); });
    for (int i = 0; i < 100; ++i)
    {
        fb.setPropertyValue("Ports", 1 + i % 3);
        if (i % 3 == 1)
            fb.getInputPorts()[1].connect(b);
    }
    sender.join();
    wait();
    EXPECT_EQ(packets["In0"], 2002);
    EXPECT_EQ(status(), "Ok") << message();
}

TEST_F(PacketSinkFbTest, CommitInReceiveRunsAtOnce)
{
    fb = createWithImplementation<IFunctionBlock, PortsFb>(FbArgs{nullptr, context, nullptr, "fb"});
    const auto a = signal(SampleType::Int16, "a");
    fb.getInputPorts()[0].connect(a);
    wait();
    send(a, 1);
    wait();
    EXPECT_EQ(static_cast<PortsFb*>(fb.getObject())->packets["In0"], 1);
    EXPECT_EQ(status(), "Ok") << message();
}

TEST_F(PacketSinkFbTest, NestedInAGroupAndWithAnOutput)
{
    fb = createWithImplementation<IFunctionBlock, CommonSettingsFb<SizeFb>>(FbArgs{nullptr, context, nullptr, "group"});
    const auto nested = fb.addFunctionBlock("Size");
    EXPECT_FALSE(nested.hasProperty("BinaryOnly"));
    fb.setPropertyValue("BinaryOnly", True);
    const auto number = signal(SampleType::Int16, "number");
    nested.getInputPorts()[0].connect(number);
    wait();
    EXPECT_EQ(status(), "Warning");
    EXPECT_EQ(message(), "Nested function blocks in error: 1");

    fb.setPropertyValue("BinaryOnly", False);
    EXPECT_EQ(status(), "Ok") << message();
    const auto reader = PacketReader(nested.getSignals()[0]);
    send(number, 3);
    send(number, 1);
    wait();
    std::vector<Int> sizes;
    for (const auto& packet : reader.readAll())
        if (const auto data = packet.asPtrOrNull<IDataPacket>(); data.assigned())
            sizes.push_back(*static_cast<Int*>(data.getData()));
    EXPECT_EQ(sizes, (std::vector<Int>{6, 2}));
}

TEST_F(PacketSinkFbTest, ConnectionsChangeWhileDataFlows)
{
    create(true);
    std::vector<SignalConfigPtr> signals;
    for (int i = 0; i < 3; ++i)
        signals.push_back(signal(SampleType::Int16, "s" + std::to_string(i)));
    std::vector<std::thread> senders;
    for (const auto& source : signals)
        senders.emplace_back([&source] { for (int i = 0; i < 2000; ++i) send(source, 1); });
    for (int i = 0; i < 100; ++i)
    {
        const auto ports = fb.getInputPorts();
        ports[ports.getCount() - 1].connect(signals[i % 3]);
        if (i % 2)
            fb.getInputPorts()[0].disconnect();
    }
    for (auto& sender : senders)
        sender.join();
    while (fb.getInputPorts().getCount() > 1)
        fb.getInputPorts()[0].disconnect();
    wait();
    EXPECT_EQ(message(), "No signals connected!");
}

}
