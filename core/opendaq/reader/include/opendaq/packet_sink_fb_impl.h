/*
 * Copyright 2022-2026 openDAQ d.o.o.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once
#include <opendaq/base_fb_impl.h>
#include <opendaq/data_packet_ptr.h>
#include <opendaq/event_packet_ids.h>
#include <opendaq/event_packet_utils.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

BEGIN_NAMESPACE_OPENDAQ

struct PacketInput
{
    InputPortConfigPtr port;
    DataDescriptorPtr descriptor;        // null while the port has no signal, or one without a descriptor
    DataDescriptorPtr domainDescriptor;  // null also when the signal has no domain
};

// A rejected input's packets are dropped
using PacketSinkSetup = FbInputSetup<PacketInput>;

// Experimental: the API may change between releases
//
// Hands over every packet as it arrives, for a display or a writer of any sample type, rate and domain. A block that
// calculates with numbers belongs on ProcessingFb, which also aligns its inputs. The ports follow the type's input policy as
// they do there. Outputs are always free, with their own domain
//
// The settings, statuses, free outputs and results from other threads are described at BaseFb
template <typename TSettings = NoFbSettings, typename TOwnSettings = NoFbSettings, typename... Interfaces>
class PacketSinkFb : public BaseFb<TSettings, TOwnSettings, Interfaces...>
{
public:
    void onDisconnected(const InputPortPtr& port) override
    {
        auto lock = this->getRecursiveConfigLock2();
        const auto slot = findSlot(port);
        if (slot == slots.end())
            return;
        if (!port.getSignal().assigned())  // or connected again already
            slot->input = {slot->input.port, nullptr, nullptr};
        this->syncPorts();
        this->reconfigureNoLock();
    }

    void onPacketReceived(const InputPortPtr& port) override
    {
        auto lock = this->getAcquisitionLock2();
        const typename Super::CallbackScope scope(*this);
        const auto connection = port.getConnection();
        if (!connection.assigned())
            return;
        for (PacketPtr packet = connection.dequeue(); packet.assigned(); packet = connection.dequeue())
        {
            const auto slot = findSlot(port);
            if (slot == slots.end())
                return;
            if (packet.getType() == PacketType::Event)
                handleEvent(*slot, packet.asPtr<IEventPacket>(true));
            else if (packet.getType() == PacketType::Data && this->isRunning() && slot->accepted)
                deliver(*slot, packet.asPtr<IDataPacket>(true));
        }
    }

protected:
    using Super = BaseFb<TSettings, TOwnSettings, Interfaces...>;

    PacketSinkFb(const FunctionBlockTypePtr& type, const FbArgs& args, const std::vector<std::string>& inputIds)
        : Super(type, args, PacketReadyNotification::Scheduler)
    {
        this->setInputs(inputIds);
        this->report();
    }

    // Runs after the descriptors, the ports or the settings changed, while at least one input has a descriptor. Throwing
    // reports an error and stops the block until the next call
    virtual void configure(PacketSinkSetup& setup) = 0;

    // A packet of an input that configure did not reject. Throwing stops the block as in configure
    virtual void receive(const PacketInput& input, const DataPacketPtr& packet) = 0;

    // An override calls this one. The free port has a slot too: its packets can arrive before onConnected
    void inputsChanged(const std::vector<InputPortConfigPtr>& ports) override
    {
        std::vector<Slot> wanted;
        const auto addSlot = [&](const InputPortConfigPtr& port)
        {
            const auto existing = findSlot(port);
            wanted.push_back(existing != slots.end() ? *existing : Slot{{port, nullptr, nullptr}});
        };
        for (const auto& port : ports)
            addSlot(port);
        if (this->emptyPort().assigned())
            addSlot(this->emptyPort());
        slots = std::move(wanted);
    }

    void removed() override
    {
        slots.clear();
        Super::removed();
    }

private:
    struct Slot
    {
        PacketInput input;
        bool accepted = false;
    };

    typename std::vector<Slot>::iterator findSlot(const InputPortPtr& port)
    {
        return std::find_if(slots.begin(), slots.end(), [&port](const Slot& slot) { return slot.input.port == port; });
    }

    void handleEvent(Slot& slot, const EventPacketPtr& packet)
    {
        if (packet.getEventId() != event_packet_id::DATA_DESCRIPTOR_CHANGED)
            return;
        const auto [valueChanged, domainChanged, value, domain] = parseDataDescriptorEventPacket(packet);
        if (valueChanged)
            slot.input.descriptor = value;
        if (domainChanged)
            slot.input.domainDescriptor = domain;
        if (valueChanged || domainChanged)
            this->reconfigureNoLock();
    }

    void deliver(const Slot& slot, const DataPacketPtr& packet)
    {
        try
        {
            receive(slot.input, packet);
        }
        catch (const std::exception& e)
        {
            this->fail(e.what());
        }
    }

    bool configureRun() override
    {
        PacketSinkSetup setup(this->fixedOutputCount());
        for (auto& slot : slots)
        {
            slot.accepted = false;
            if (!this->isFreePort(slot.input.port))
                setup.addInput(slot.input);
        }
        if (!setup.anyInput())
            return false;

        configure(setup);
        this->checkRejected(setup);
        this->applyOutputs(setup);
        for (SizeT i = 0; i < setup.inputs().size(); ++i)
            slots[i].accepted = setup.inputs()[i].descriptor.assigned();
        return true;
    }

    std::pair<ComponentStatus, std::string> inputStatus() override
    {
        std::vector<std::string> texts;
        SizeT connected = 0;
        for (const auto& slot : slots)
        {
            if (!slot.input.port.getSignal().assigned())
                continue;
            ++connected;
            if (!slot.input.descriptor.assigned())
                texts.push_back(fmt::format("{}: the signal has no descriptor", slot.input.port.getLocalId()));
        }
        if (connected == 0)
            texts.push_back("No signals connected!");
        return {texts.empty() ? ComponentStatus::Ok : ComponentStatus::Warning, this->joined(texts)};
    }

    std::vector<Slot> slots;  // the free port last
};

END_NAMESPACE_OPENDAQ
