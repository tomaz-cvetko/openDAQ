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
#include <coretypes/function_factory.h>
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/data_rule_factory.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/multi_reader2_factory.h>
#include <opendaq/packet_factory.h>
#include <opendaq/processing_fb_settings.h>
#include <opendaq/search_filter_factory.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

BEGIN_NAMESPACE_OPENDAQ

// What the block decides from its inputs' descriptors and its settings
class FbSetup
{
public:
    struct Input
    {
        InputPortConfigPtr port;
        DataDescriptorPtr descriptor;  // null while the input is not read
    };

    const std::vector<Input>& inputs() const { return inputList; }
    const DataDescriptorPtr& domain() const { return domainDescriptor; }

    void setOutput(SizeT index, const DataDescriptorPtr& descriptor) { outputs.at(index) = descriptor; }

    // One output sample per `size` input samples, every `hop` input samples. Default: 1 and 1
    void setWindow(SizeT size, SizeT hop = 0)
    {
        window = size;
        this->hop = hop == 0 ? size : hop;
        if (window == 0 || this->hop > window)
            throw std::invalid_argument("The window must hold at least one sample and at least one hop");
    }

    // Leaves one input out. With fixed inputs, which the block needs, it is an error
    void reject(SizeT slot, const std::string& reason)
    {
        inputList.at(slot).descriptor = nullptr;
        rejected.push_back(fmt::format("{}: {}", inputList[slot].port.getLocalId(), reason));
    }

private:
    template <typename, typename...>
    friend class ProcessingFb;

    std::vector<Input> inputList;
    DataDescriptorPtr domainDescriptor;
    std::vector<DataDescriptorPtr> outputs;
    std::vector<std::string> rejected;
    SizeT window = 1;
    SizeT hop = 1;
};

// The samples of one process call
class FbBlock
{
public:
    SizeT count() const { return rows; }  // output samples to write
    bool restarted() const { return first; }  // the samples do not continue the previous call's

    // (count - 1) * hop + window contiguous samples, in the read type; null for an input that is not read
    template <typename T = double>
    const T* input(SizeT slot = 0) const
    {
        return static_cast<const T*>(in[slot]);
    }

    // The window of one output sample
    template <typename T = double>
    const T* window(SizeT row, SizeT slot = 0) const
    {
        return input<T>(slot) + row * hop;
    }

    // `count` samples of the output's own type
    template <typename T = double>
    T* output(SizeT index = 0) const
    {
        return static_cast<T*>(out[index]);
    }

    Int tick(SizeT row) const { return firstTick + static_cast<Int>(row) * rowTicks; }  // relative to the domain rule's start
    SizeT inputCount() const { return in.size(); }

private:
    template <typename, typename...>
    friend class ProcessingFb;

    SizeT rows = 0;
    SizeT hop = 1;
    bool first = true;
    Int firstTick = 0;
    Int rowTicks = 0;
    std::vector<const void*> in;
    std::vector<void*> out;
};

// Experimental: the API may change between releases
//
// Reads the inputs, runs `process` on whole windows and sends the outputs. The type's input policy decides the ports:
// OneAlwaysEmpty takes one id, the prefix of its ports; any other policy takes the ids of the fixed ports.
// `readerParams` presets the reader and is owned by the block from then on; without it every input must be a scalar number,
// read as Float64
template <typename TSettings = NoFbSettings, typename... Interfaces>
class ProcessingFb : public FunctionBlockImpl<IFunctionBlock, Interfaces...>
{
public:
    using Settings = TSettings;

    void applyCommonSettings(const Settings& common)
    {
        auto lock = this->getRecursiveConfigLock2();
        settings = common;
        reconfigure();
    }

protected:
    using Impl = FunctionBlockImpl<IFunctionBlock, Interfaces...>;

    ProcessingFb(const FunctionBlockTypePtr& type,
                 const FbArgs& args,
                 const std::vector<std::string>& inputIds,
                 const std::vector<std::string>& outputIds,
                 const MultiReader2ParamsPtr& readerParams = nullptr)
        : Impl(type, args.context, args.parent, args.localId)
        , dynamicInputs(type.getInputPolicy() == FunctionBlockInputPolicy::OneAlwaysEmpty)
        , params(readerParams.assigned() ? readerParams : defaultParams(dynamicInputs, inputIds.size()))
    {
        this->initComponentStatus();
        if (!args.commonSettings)
            settings.declare(SettingsBinder(this->objPtr, [this] { onSettingsChanged(); }));
        createOutputs(outputIds);

        auto inputs = List<IComponent>();
        if (dynamicInputs)
            addFreePort(inputIds.at(0));
        else
            for (const auto& id : inputIds)
                inputs.pushBack(this->createAndAddInputPort(id, PacketReadyNotification::None));
        params.setInputs(inputs);
        createReader();
    }

    // Declares the outputs for the inputs' descriptors and the settings; throwing reports an error and stops the block
    // until the next call. Runs after either changed, while at least one input is read
    virtual void configure(FbSetup& setup) = 0;

    // Writes `block.count()` samples to every output. Throwing stops the block as in configure
    virtual void process(const FbBlock& block) = 0;

    Settings settings;

    void onConnected(const InputPortPtr& port) override
    {
        auto lock = this->getRecursiveConfigLock2();
        if (!reader.assigned() || !freePort.assigned() || port != freePort)
            return;
        addFreePort(portPrefix);
        handle(nullptr);
    }

    void removed() override
    {
        reader.release();
        Impl::removed();
    }

private:
    struct Slot
    {
        FbSetup::Input input;
        SizeT sampleSize = 0;
        std::vector<double> storage;  // the carried samples, then the ones just read

        std::uint8_t* at(SizeT sample) { return reinterpret_cast<std::uint8_t*>(storage.data()) + sample * sampleSize; }
    };

    static constexpr SizeT maxRead = 65536;

    static MultiReader2ParamsPtr defaultParams(bool dynamicInputs, SizeT inputCount)
    {
        const auto params = MultiReader2Params();
        params.setErrorPolicy(dynamicInputs ? MultiReader2ErrorPolicy::Exclude : MultiReader2ErrorPolicy::Invalidate);
        params.setAcceptsDescriptor(Function([](const ComponentPtr&, const DataDescriptorPtr& value, const DataDescriptorPtr&) -> bool
                                             { return scalarNumeric(value); }));
        // A single input never waits for another, so a source faster than its clock (a file replay) must not lose data
        if (!dynamicInputs && inputCount == 1)
            params.setAdditionalOptions(Dict<IString, IBaseObject>({{"CriticalLimitSeconds", 0}}));
        return params;
    }

    static bool scalarNumeric(const DataDescriptorPtr& descriptor)
    {
        switch (descriptor.getSampleType())
        {
            case SampleType::Float32:
            case SampleType::Float64:
            case SampleType::Int8:
            case SampleType::UInt8:
            case SampleType::Int16:
            case SampleType::UInt16:
            case SampleType::Int32:
            case SampleType::UInt32:
            case SampleType::Int64:
            case SampleType::UInt64:
                break;
            default:
                return false;
        }
        const auto dimensions = descriptor.getDimensions();
        return !dimensions.assigned() || dimensions.getCount() == 0;
    }

    void createOutputs(const std::vector<std::string>& ids)
    {
        if (ids.empty())
            return;
        domainSignal = this->createAndAddSignal(ids[0] + "Domain", nullptr, false);
        for (const auto& id : ids)
        {
            outputs.push_back(this->createAndAddSignal(id));
            outputs.back().setDomainSignal(domainSignal);
        }
    }

    void createReader()
    {
        reader = MultiReader2(params);
        reader.getOnDataAvailable() +=
            [this, thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>()](BaseObjectPtr&, EventArgsPtr<>&)
        {
            const auto thisFb = thisWeakRef.getRef();
            if (thisFb.assigned())
                drain();
        };
        SizeT count = 0;
        Int offset = 0;
        handle(reader.read(nullptr, nullptr, &count, 0, offset));
    }

    void onSettingsChanged()
    {
        auto lock = this->getRecursiveConfigLock2();
        reconfigure();
    }

    // ---- reading

    void drain()
    {
        auto lock = this->getAcquisitionLock2();
        while (reader.assigned())
        {
            SizeT count = std::min(reader.getAvailableCount(), std::max(maxRead, params.getMinReadCount()));
            std::vector<void*> targets;
            for (auto& slot : slots)
            {
                const SizeT doubles = ((carried + count) * slot.sampleSize + sizeof(double) - 1) / sizeof(double);
                if (slot.storage.size() < doubles)
                    slot.storage.resize(doubles);
                targets.push_back(slot.input.descriptor.assigned() ? slot.at(carried) : nullptr);
            }

            Int offset = 0;
            const MultiReader2StatusPtr status = reader.read(count > 0 ? targets.data() : nullptr, nullptr, &count, 0, offset);
            if (count > 0)
                feed(count, offset);  // under the descriptors before this status
            if (status.getHasChanges())
                handle(status);
            else if (count == 0)
                return;
        }
    }

    void feed(SizeT count, Int offset)
    {
        if (!running)
            return;
        if (!aligned)
        {
            const SizeT skip = samplesToGrid(offset);
            if (skip >= count)
                return;
            count -= skip;
            offset += static_cast<Int>(skip) * inputDelta;
            moveToFront(skip, count);
            aligned = true;
        }
        if (carried == 0)
            carriedTick = offset;
        const SizeT total = carried + count;
        const SizeT rows = total < window ? 0 : (total - window) / hop + 1;
        const SizeT used = rows * hop;
        if (rows > 0 && !processAndSend(rows))
            return;

        carried = total - used;
        carriedTick += static_cast<Int>(used) * inputDelta;
        moveToFront(used, carried);
    }

    void moveToFront(SizeT first, SizeT count)
    {
        if (first == 0 || count == 0)
            return;
        for (auto& slot : slots)
            if (slot.input.descriptor.assigned())
                std::memmove(slot.at(0), slot.at(first), count * slot.sampleSize);
    }

    // Windows start on multiples of the hop counted from the domain origin. Counted from the first sample instead, two
    // blocks that start at different times get grids no reader can align
    SizeT samplesToGrid(Int offset) const
    {
        const Int hopSamples = static_cast<Int>(hop);
        const Int sample = (offset + gridStart) / inputDelta;
        return static_cast<SizeT>(((-sample) % hopSamples + hopSamples) % hopSamples);
    }

    bool processAndSend(SizeT rows)
    {
        FbBlock block;
        block.rows = rows;
        block.hop = hop;
        block.first = restarted;
        block.firstTick = carriedTick;
        block.rowTicks = inputDelta * static_cast<Int>(hop);
        for (SizeT i = 0; i < slots.size(); ++i)
            block.in.push_back(accepted[i] ? slots[i].at(0) : nullptr);

        DataPacketPtr domainPacket;
        std::vector<DataPacketPtr> packets;
        if (!outputs.empty())
            domainPacket = DataPacket(domainSignal.getDescriptor(), rows, carriedTick);
        for (const auto& output : outputs)
        {
            packets.push_back(DataPacketWithDomain(domainPacket, output.getDescriptor(), rows));
            block.out.push_back(packets.back().getRawData());
        }

        try
        {
            process(block);
        }
        catch (const std::exception& e)
        {
            fail(e.what());
            return false;
        }
        restarted = false;

        if (domainPacket.assigned())
            domainSignal.sendPacket(domainPacket);
        for (SizeT i = 0; i < outputs.size(); ++i)
            outputs[i].sendPacket(packets[i]);
        return true;
    }

    // ---- statuses

    void handle(MultiReader2StatusPtr status)
    {
        while (dynamicInputs && syncPorts(status))
        {
        }
        if (!status.assigned())
            return;

        const auto inputs = status.getInputs();
        const bool valid = status.getStatus() != ComponentStatus::Error;
        bool restart = !valid || status.getResynchronized() || status.getDomainDescriptorChanged();
        slots.resize(inputs.getCount());
        for (SizeT i = 0; i < slots.size(); ++i)
        {
            const MultiReader2InputStatusPtr in = inputs[i];
            const auto descriptor = in.getDescriptor();
            restart = restart || in.getDescriptorChanged() || descriptor.assigned() != slots[i].input.descriptor.assigned();
            slots[i].input = {in.getInput().asPtr<IInputPortConfig>(true), descriptor};
            slots[i].sampleSize = in.getSampleSize();
        }
        inputDomain = status.getDomainDescriptor();
        lastStatus = status;
        if (restart)
            restartWindows();
        reconfigure();
    }

    void restartWindows()
    {
        carried = 0;
        aligned = false;
        restarted = true;
    }

    // Outputs keep their descriptors while no input is read, so a short dropout does not change them downstream
    void reconfigure()
    {
        running = false;
        if (!reader.assigned())
            return;
        FbSetup setup;
        for (const auto& slot : slots)
            setup.inputList.push_back(slot.input);
        const auto isRead = [](const FbSetup::Input& input) { return input.descriptor.assigned(); };
        if (std::none_of(setup.inputList.begin(), setup.inputList.end(), isRead))
            return report({});

        setup.domainDescriptor = inputDomain;
        setup.outputs.resize(outputs.size());
        try
        {
            configure(setup);
            if (!setup.rejected.empty() && (params.getErrorPolicy() == MultiReader2ErrorPolicy::Invalidate ||
                                            std::none_of(setup.inputList.begin(), setup.inputList.end(), isRead)))
                throw std::runtime_error(joined(setup.rejected));
            apply(setup);
        }
        catch (const std::exception& e)
        {
            return fail(e.what());
        }
        running = true;
        report(setup.rejected);
    }

    void apply(const FbSetup& setup)
    {
        if (setup.window != window || setup.hop != hop)
            restartWindows();
        window = setup.window;
        hop = setup.hop;

        accepted.clear();
        for (const auto& input : setup.inputList)
            accepted.push_back(input.descriptor.assigned());

        const auto rule = inputDomain.getRule().getParameters();
        inputDelta = rule.get("delta");
        gridStart = rule.get("start");
        if (const auto reference = inputDomain.getReferenceDomainInfo(); reference.assigned() && reference.getReferenceDomainOffset().assigned())
            gridStart += static_cast<Int>(reference.getReferenceDomainOffset());
        if (outputs.empty())
            return;
        const auto outputDomain =
            hop == 1 ? inputDomain
                     : DataDescriptorBuilderCopy(inputDomain).setRule(LinearDataRule(inputDelta * static_cast<Int>(hop), rule.get("start"))).build();
        setDescriptor(domainSignal, outputDomain);
        for (SizeT i = 0; i < outputs.size(); ++i)
        {
            if (!setup.outputs[i].assigned())
                throw std::logic_error(fmt::format("configure set no descriptor for output {}", outputs[i].getLocalId()));
            setDescriptor(outputs[i], setup.outputs[i]);
        }
    }

    static std::string joined(const std::vector<std::string>& parts)
    {
        std::string text;
        for (const auto& part : parts)
            text += (text.empty() ? "" : "; ") + part;
        return text;
    }

    static void setDescriptor(const SignalConfigPtr& signal, const DataDescriptorPtr& descriptor)
    {
        if (signal.getDescriptor() != descriptor)
            signal.setDescriptor(descriptor);
    }

    void fail(const std::string& message)
    {
        running = false;
        restartWindows();
        for (const auto& output : outputs)
            setDescriptor(output, nullptr);
        this->setComponentStatusWithMessage(ComponentStatus::Error, message);
    }

    void report(const std::vector<std::string>& rejected)
    {
        if (slots.empty())
            return this->setComponentStatusWithMessage(ComponentStatus::Warning, "No signals connected!");
        auto level = lastStatus.getStatus();
        std::string message = lastStatus.getStatusMessage();
        if (level == ComponentStatus::Error)
        {
            const auto inputs = lastStatus.getInputs();
            const bool onlyDisconnected = std::all_of(inputs.begin(), inputs.end(), [](const MultiReader2InputStatusPtr& in)
            {
                return in.getError() == MultiReader2InputError::None || in.getError() == MultiReader2InputError::Disconnected;
            });
            if (onlyDisconnected)
                level = ComponentStatus::Warning;
        }
        if (!rejected.empty())
        {
            level = ComponentStatus::Warning;
            message += (message.empty() ? "" : "; ") + joined(rejected);
        }
        this->setComponentStatusWithMessage(level, message);
    }

    // ---- ports of OneAlwaysEmpty

    void addFreePort(const std::string& prefix)
    {
        portPrefix = prefix;
        freePort = this->createAndAddInputPort(fmt::format("{}_{}", prefix, nextPortId++), PacketReadyNotification::None);
    }

    // A port joins the reader when it is no longer the free one, and is removed when its signal left
    bool syncPorts(MultiReader2StatusPtr& status)
    {
        auto inputs = List<IComponent>();
        std::vector<InputPortConfigPtr> left;
        for (const InputPortConfigPtr port : this->inputPorts.getItems(search::Any()))
        {
            if (port == freePort)
                continue;
            if (port.getSignal().assigned())
                inputs.pushBack(port);
            else
                left.push_back(port);
        }
        if (left.empty() && inputs.getCount() == params.getInputs().getCount())
            return false;
        params.setInputs(inputs);
        status = reader.configure(params);
        for (const auto& port : left)
            this->removeInputPort(port);
        return true;
    }

    const bool dynamicInputs;
    MultiReader2ParamsPtr params;
    MultiReader2Ptr reader;
    MultiReader2StatusPtr lastStatus;

    std::vector<Slot> slots;
    std::vector<bool> accepted;  // per slot: read, and not rejected by the block
    DataDescriptorPtr inputDomain;
    Int inputDelta = 1;
    Int gridStart = 0;  // the domain's start and reference offset, in ticks

    SignalConfigPtr domainSignal;
    std::vector<SignalConfigPtr> outputs;

    bool running = false;  // the last configure succeeded
    bool restarted = true;
    bool aligned = false;  // the next sample continues the window grid
    SizeT window = 1;
    SizeT hop = 1;
    SizeT carried = 0;  // samples kept at the front of every slot for the next window
    Int carriedTick = 0;

    InputPortConfigPtr freePort;
    std::string portPrefix;
    int nextPortId = 1;
};

END_NAMESPACE_OPENDAQ
