#include <config_protocol/config_client_device_impl.h>
#include <config_protocol/config_protocol_client.h>
#include <config_protocol/config_protocol_server.h>
#include <coreobjects/user_factory.h>
#include <gtest/gtest.h>
#include <opendaq/common_settings_fb_impl.h>
#include <opendaq/instance_factory.h>
#include <opendaq/mock/advanced_components_setup_utils.h>
#include <opendaq/module_impl.h>
#include <opendaq/processing_fb_impl.h>

namespace processing_fb_remote_tests
{

using namespace daq;
using namespace daq::config_protocol;

struct CommonSettings
{
    Int mode;
    void declare(const SettingsBinder& bind) { bind(mode, SelectionProperty("Mode", List<IString>("Sum", "Last"), 0)); }
};

struct OwnSettings
{
    double offset;

    void declare(const SettingsBinder& bind)
    {
        bind(offset, FloatProperty("Offset", 0.0));
        bind.object().addProperty(IntPropertyBuilder("Mode", 0).setVisible(False).setReadOnly(True).build());
        bind.object().addProperty(FloatPropertyBuilder("SumValue", 0.0).setReadOnly(True).setVisible(EvalValue("$Mode == 0")).build());
        bind.object().addProperty(FloatPropertyBuilder("LastValue", 0.0).setReadOnly(True).setVisible(EvalValue("$Mode == 1")).build());
    }
};

class ResultFb final : public ProcessingFb<CommonSettings, OwnSettings>
{
public:
    explicit ResultFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Output"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("ResultInstance", "Result", "", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("ResultGroup", "Result group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "ResultInstance");
    }

private:
    void settingsChanged() override { setReadOnlyValue("Mode", settings.mode); }
    void configure(FbSetup& setup) override { setup.setOutput(0, setup.inputs()[0].descriptor); }

    void process(const FbSamples& samples) override
    {
        double sum = own.offset;
        for (SizeT i = 0; i < samples.count(); ++i)
            sum += samples.output()[i] = samples.input()[i];
        if (settings.mode == 0)
            setReadOnlyValue("SumValue", sum);
        else
            setReadOnlyValue("LastValue", samples.input()[samples.count() - 1] + own.offset);
    }
};

class ResultModule final : public Module
{
public:
    explicit ResultModule(const ContextPtr& context)
        : Module("ResultModule", VersionInfo(1, 0, 0), context, "ResultModule")
    {
    }

    DictPtr<IString, IFunctionBlockType> onGetAvailableFunctionBlockTypes() override
    {
        const auto type = ResultFb::CreateParentType(moduleInfo);
        return Dict<IString, IFunctionBlockType>({{type.getId(), type}});
    }

    FunctionBlockPtr onCreateFunctionBlock(const StringPtr&, const ComponentPtr& parent, const StringPtr& localId, const PropertyObjectPtr&) override
    {
        return createWithImplementation<IFunctionBlock, CommonSettingsFb<ResultFb>>(FbArgs{moduleInfo, context, parent, localId});
    }
};

using ProcessingFbRemoteTest = testing::Test;

TEST_F(ProcessingFbRemoteTest, SettingsRulesAndResultsReachTheClient)
{
    const auto instance = Instance("[[none]]");
    const auto context = instance.getContext();
    instance.getModuleManager().addModule(createWithImplementation<IModule, ResultModule>(context));

    std::unique_ptr<ConfigProtocolClient<ConfigClientDeviceImpl>> client;
    ConfigProtocolServer server(
        instance.getRootDevice(),
        [&client](const PacketBuffer& packet)
        {
            if (client)
                client->triggerNotificationPacket(packet);
        },
        User("", ""),
        ClientType::Control,
        test_utils::dummyExtSigFolder(context));
    client = std::make_unique<ConfigProtocolClient<ConfigClientDeviceImpl>>(
        NullContext(),
        [&server](const PacketBuffer& packet) { return server.processRequestAndGetReply(packet); },
        [&server](const PacketBuffer& packet) { server.processNoReplyRequest(packet); },
        nullptr,
        nullptr,
        nullptr);
    const auto device = client->connect();
    device.asPtr<IPropertyObjectInternal>().enableCoreEventTrigger();

    const auto group = device.addFunctionBlock("ResultGroup");
    const auto fb = group.addFunctionBlock("ResultInstance");
    const auto shows = [&fb](const char* name)
    {
        for (const auto& property : fb.getVisibleProperties())
            if (property.getName() == name)
                return true;
        return false;
    };
    EXPECT_TRUE(shows("SumValue"));
    EXPECT_FALSE(shows("LastValue"));
    group.setPropertyValue("Mode", 1);
    fb.setPropertyValue("Offset", 10.0);
    EXPECT_FALSE(shows("SumValue"));
    EXPECT_TRUE(shows("LastValue"));

    const auto domainDescriptor = DataDescriptorBuilder()
                                      .setSampleType(SampleType::Int64)
                                      .setTickResolution(Ratio(1, 1000))
                                      .setRule(LinearDataRule(1, 0))
                                      .setUnit(Unit("s", -1, "seconds", "time"))
                                      .build();
    const auto domain = SignalWithDescriptor(context, domainDescriptor, nullptr, "time");
    const auto value = SignalWithDescriptor(context, DataDescriptorBuilder().setSampleType(SampleType::Float64).build(), nullptr, "value");
    value.setDomainSignal(domain);
    const FunctionBlockPtr local = instance.getFunctionBlocks()[0].getFunctionBlocks()[0];
    local.getInputPorts()[0].connect(value);
    context.getScheduler().waitAll();
    const auto domainPacket = DataPacket(domainDescriptor, 2, 0);
    const auto packet = DataPacketWithDomain(domainPacket, value.getDescriptor(), 2);
    auto* data = static_cast<double*>(packet.getRawData());
    data[0] = 1;
    data[1] = 3;
    domain.sendPacket(domainPacket);
    value.sendPacket(packet);
    context.getScheduler().waitAll();
    EXPECT_EQ(local.getPropertyValue("LastValue"), 13.0);
    EXPECT_EQ(fb.getPropertyValue("LastValue"), 13.0);

    value.setDescriptor(DataDescriptorBuilder().setSampleType(SampleType::String).build());
    context.getScheduler().waitAll();
    EXPECT_EQ(group.getStatusContainer().getStatus("ComponentStatus").getValue(), "Warning");
}

}
