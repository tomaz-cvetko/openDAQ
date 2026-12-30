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
#include <opendaq/base_fb_impl.h>
#include <opendaq/multi_reader2_factory.h>
#include <opendaq/search_filter_factory.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

BEGIN_NAMESPACE_OPENDAQ

// What the base can read for the block, and the type it reads it in. Other conditions go through FbSetup::reject
struct FbReading
{
    // Numbers are converted to this type. Undefined reads every input in its own type, also structs and complex numbers
    SampleType type = SampleType::Float64;
    bool arrays = false;  // also accept samples with dimensions
};

// What the block decides from its inputs' descriptors and its settings
class FbSetup : public FbOutputSetup
{
public:
    struct Input
    {
        InputPortConfigPtr port;
        DataDescriptorPtr descriptor;  // null while the input is not read
    };

    using FbOutputSetup::FbOutputSetup;

    const std::vector<Input>& inputs() const { return inputList; }
    const DataDescriptorPtr& domain() const { return domainDescriptor; }

    // The time axis of the inputs for a free output, with explicit times
    DataDescriptorPtr eventDomain() const
    {
        return DataDescriptorBuilderCopy(domainDescriptor).setSampleType(SampleType::Int64).setRule(ExplicitDataRule()).build();
    }

    // One output sample per `size` input samples, every `hop` input samples. Default: 1 and 1
    void setWindow(SizeT size, SizeT hop = 0)
    {
        window = size;
        this->hop = hop == 0 ? size : hop;
        if (window == 0)
            throw std::invalid_argument("The window must hold at least one sample");
        if (this->hop > window)
            throw std::invalid_argument(fmt::format("The hop ({}) must not be larger than the window ({})", this->hop, window));
    }

    // The sample of its window that gives an output sample its time: 0 the first (default), size - 1 the newest
    void setOutputTime(SizeT sample) { timeSample = sample; }

    // Starts the first window at the first sample. By default it waits until the output times are multiples of the hop, up
    // to one hop. Without the wait, a block that reads outputs started at different times usually can't align them
    void startAtOnce() { atOnce = true; }

    // Input samples the buffer of each input holds, at least a window. More queued data takes several process calls
    void setBuffer(SizeT samples) { buffer = samples; }

    // The samples go where provideBuffers says. The block cuts its own windows then, so the window stays 1
    void useOwnBuffers() { ownBuffers = true; }

    // Leaves one input out. With fixed inputs, which the block needs, it is an error
    void reject(SizeT slot, const std::string& reason)
    {
        inputList.at(slot).descriptor = nullptr;
        rejected.push_back(fmt::format("{}: {}", inputList[slot].port.getLocalId(), reason));
    }

private:
    template <typename, typename, typename...>
    friend class ProcessingFb;

    std::vector<Input> inputList;
    DataDescriptorPtr domainDescriptor;
    std::vector<std::string> rejected;
    SizeT window = 1;
    SizeT hop = 1;
    SizeT timeSample = 0;
    bool atOnce = false;
    SizeT buffer = 0;  // 0: chosen by the base
    bool ownBuffers = false;
};

// The samples of one process call
class FbSamples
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
        return reinterpret_cast<const T*>(static_cast<const std::uint8_t*>(in[slot]) + row * hop * sampleSizes[slot]);
    }

    // Values in one sample of the input: the product of its dimension sizes, 1 without dimensions
    SizeT elements(SizeT slot = 0) const { return elementCounts[slot]; }

    // `count` samples of the output's own type; null for a free output
    template <typename T = double>
    T* output(SizeT index = 0) const
    {
        return static_cast<T*>(out[index]);
    }

    // Time of the first sample in the window, relative to the domain rule's start
    Int tick(SizeT row) const { return firstTick + static_cast<Int>(row) * rowTicks; }

    // The same with the start, as the times of a free output with FbSetup::eventDomain
    Int time(SizeT row) const { return ruleStart + tick(row); }

    SizeT inputCount() const { return in.size(); }

    // The block runs, with this text in its status until another warning, clearWarning or the next configure
    void warn(const std::string& text) const { warning = text; }
    void clearWarning() const { warning = std::string(); }

private:
    template <typename, typename, typename...>
    friend class ProcessingFb;

    SizeT rows = 0;
    SizeT hop = 1;
    bool first = true;
    Int firstTick = 0;
    Int rowTicks = 0;
    Int ruleStart = 0;
    std::vector<const void*> in;
    std::vector<SizeT> sampleSizes;
    std::vector<SizeT> elementCounts;
    std::vector<void*> out;
    mutable std::optional<std::string> warning;  // unset: unchanged
};

// Experimental: the API may change between releases
//
// Reads the inputs, runs `process` on whole windows and sends the outputs. The type's input policy decides the ports:
// OneAlwaysEmpty takes one id, the prefix of its ports; any other policy takes the ids of the ports, which setInputs can change.
// Without `reading` every input must be a scalar number, read as Float64
//
// The settings, statuses, free outputs and results from other threads are described at BaseFb
template <typename TSettings = NoFbSettings, typename TOwnSettings = NoFbSettings, typename... Interfaces>
class ProcessingFb : public BaseFb<TSettings, TOwnSettings, Interfaces...>
{
protected:
    using Super = BaseFb<TSettings, TOwnSettings, Interfaces...>;

    ProcessingFb(const FunctionBlockTypePtr& type,
                 const FbArgs& args,
                 const std::vector<std::string>& inputIds = {},
                 const std::vector<std::string>& outputIds = {},
                 const FbReading& reading = {})
        : Super(type, args)
        , dynamicInputs(type.getInputPolicy() == FunctionBlockInputPolicy::OneAlwaysEmpty)
        , reading(std::make_shared<const FbReading>(reading))
        , params(createParams(dynamicInputs, this->reading))
    {
        this->setOutputs(outputIds);
        if (dynamicInputs)
            addFreePort(inputIds.at(0));
        else
            this->setInputs(inputIds);
        createReader();
    }

    // Declares the outputs for the inputs' descriptors and the settings; throwing reports an error and stops the block
    // until the next call. Runs after either changed, while at least one input is read
    virtual void configure(FbSetup& setup) = 0;

    // Writes `samples.count()` samples to every output. Throwing stops the block as in configure. To keep running, catch the
    // exception here, write a value such as NaN and call `samples.warn`
    virtual void process(const FbSamples& samples) = 0;

    // Called before every read after useOwnBuffers. Sets where the next samples of each input that is not left out go, and
    // returns how many fit there without a gap, at most `available`. The read can return fewer: the block advances by
    // `count()` in process
    virtual SizeT provideBuffers(SizeT /*available*/, std::vector<void*>& /*targets*/)
    {
        throw std::logic_error("A block that uses its own buffers must override provideBuffers");
    }

    // An override calls this one: the reader follows the ports
    void inputsChanged(const std::vector<InputPortConfigPtr>& ports) override
    {
        auto inputs = List<IComponent>();
        for (const auto& port : ports)
            inputs.pushBack(port);
        params.setInputs(inputs);
        // A single input never waits for another, so a source faster than its clock (a file replay) must not lose data
        params.setAdditionalOptions(ports.size() == 1 ? Dict<IString, IBaseObject>({{"CriticalLimitSeconds", 0}}) : nullptr);
        if (!reader.assigned())
            return;
        takeStatus(reader.configure(params));
        restartWindows();
    }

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
        Super::removed();
    }

private:
    struct Slot
    {
        FbSetup::Input input;
        SizeT sampleSize = 0;
        SizeT elements = 1;
        std::unique_ptr<double[]> storage;  // the carried samples, then the ones just read; uninitialized
        SizeT storageSize = 0;

        std::uint8_t* at(SizeT sample) { return reinterpret_cast<std::uint8_t*>(storage.get()) + sample * sampleSize; }
    };

    static constexpr SizeT defaultReadBytes = 65536 * sizeof(double);

    static MultiReader2ParamsPtr createParams(bool dynamicInputs, const std::shared_ptr<const FbReading>& reading)
    {
        const auto params = MultiReader2Params();
        params.setValueReadType(reading->type);
        params.setErrorPolicy(dynamicInputs ? MultiReader2ErrorPolicy::Exclude : MultiReader2ErrorPolicy::Invalidate);
        params.setAcceptsDescriptor(Function(
            [reading](const ComponentPtr&, const DataDescriptorPtr& value, const DataDescriptorPtr&) -> bool
            { return whyRefused(value, *reading).empty(); }));
        return params;
    }

    static std::string whyRefused(const DataDescriptorPtr& descriptor, const FbReading& reading)
    {
        const auto unsupported = [&] { return convertSampleTypeToString(descriptor.getSampleType()) + " samples are not supported"; };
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
            case SampleType::ComplexFloat32:
            case SampleType::ComplexFloat64:
            case SampleType::RangeInt64:
            case SampleType::Struct:
                if (reading.type != SampleType::Undefined)
                    return unsupported();
                break;
            default:
                return unsupported();
        }
        const auto dimensions = descriptor.getDimensions();
        if (!reading.arrays && dimensions.assigned() && dimensions.getCount() != 0)
            return "arrays are not supported";
        return "";
    }

    static SizeT elementCount(const DataDescriptorPtr& descriptor)
    {
        SizeT count = 1;
        if (descriptor.assigned() && descriptor.getDimensions().assigned())
            for (const auto& dimension : descriptor.getDimensions())
                count *= dimension.getSize();
        return count;
    }

    void createReader()
    {
        reader = MultiReader2(params);
        reader.getOnDataAvailable() +=
            [this, thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>()](BaseObjectPtr&, EventArgsPtr<>&)
        {
            const auto thisFb = thisWeakRef.getRef();
            if (thisFb.assigned())
                readAvailable();
        };
        SizeT count = 0;
        Int offset = 0;
        handle(reader.read(nullptr, nullptr, &count, 0, offset));
    }

    // ---- reading

    void readAvailable()
    {
        auto lock = this->getAcquisitionLock2();
        while (reader.assigned())
        {
            SizeT count = reader.getAvailableCount();
            const bool wanted = this->isRunning() && count > 0 && findTargets(count);
            Int offset = 0;
            const MultiReader2StatusPtr status =
                wanted ? reader.read(targets.data(), nullptr, &count, 0, offset) : reader.skipSamples(&count, 0, offset);
            if (count > 0)
                feed(count, offset);  // under the descriptors before this status
            if (status.getHasChanges())
                handle(status);
            else if (count == 0)
            {
                // Another refused signal is no change to the reader, but the reason can differ
                if (lastStatus.getStatus() == ComponentStatus::Error)
                    this->report();
                return;
            }
        }
    }

    // Where the next samples go; lowers `count` to what fits. False if the block stopped. The reader needs a target for an
    // input the block left out too, which is always the base's buffer
    bool findTargets(SizeT& count)
    {
        targets.assign(slots.size(), nullptr);
        if (!ownBuffers)
        {
            count = std::min(count, capacity - carried);
            for (SizeT i = 0; i < slots.size(); ++i)
                if (slots[i].input.descriptor.assigned())
                    targets[i] = slots[i].at(carried);
            return true;
        }
        try
        {
            count = std::min(count, provideBuffers(count, targets));
            if (count == 0)
                throw std::runtime_error("The block's own buffers have no room");
            for (SizeT i = 0; i < slots.size(); ++i)
            {
                if (accepted[i] && targets.at(i) == nullptr)
                    throw std::logic_error(fmt::format("provideBuffers set no target for {}", slots[i].input.port.getLocalId()));
                if (!accepted[i] && slots[i].input.descriptor.assigned())
                {
                    targets.at(i) = slots[i].at(0);
                    count = std::min(count, capacity);
                }
            }
            return true;
        }
        catch (const std::exception& e)
        {
            this->fail(e.what());
            return false;
        }
    }

    void feed(SizeT count, Int offset)
    {
        if (!this->isRunning())
            return;
        if (!aligned)
        {
            const SizeT skip = atOnce ? 0 : samplesToGrid(offset);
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
        for (SizeT i = 0; i < slots.size(); ++i)
            if (accepted[i])
                std::memmove(slots[i].at(0), slots[i].at(first), count * slots[i].sampleSize);
    }

    // Output times are multiples of the hop counted from the domain origin. Counted from the first sample instead, two
    // blocks that start at different times get grids no reader can align
    SizeT samplesToGrid(Int offset) const
    {
        const Int hopSamples = static_cast<Int>(hop);
        const Int sample = (offset + gridStart) / inputDelta + static_cast<Int>(timeSample);
        return static_cast<SizeT>(((-sample) % hopSamples + hopSamples) % hopSamples);
    }

    bool processAndSend(SizeT rows)
    {
        FbSamples samples;
        samples.rows = rows;
        samples.hop = hop;
        samples.first = restarted;
        samples.firstTick = carriedTick;
        samples.ruleStart = ruleStart;
        samples.rowTicks = inputDelta * static_cast<Int>(hop);
        for (SizeT i = 0; i < slots.size(); ++i)
        {
            samples.in.push_back(!accepted[i] ? nullptr : ownBuffers ? targets[i] : slots[i].at(0));
            samples.sampleSizes.push_back(slots[i].sampleSize);
            samples.elementCounts.push_back(slots[i].elements);
        }

        DataPacketPtr domainPacket;
        if (const auto& domain = this->sharedDomainOutput(); domain.assigned())
            domainPacket = DataPacket(domain.getDescriptor(), rows, carriedTick + static_cast<Int>(timeSample) * inputDelta);
        std::vector<DataPacketPtr> packets(this->outputCount());
        for (SizeT i = 0; i < packets.size(); ++i)
        {
            if (!this->isFree(i))
                packets[i] = DataPacketWithDomain(domainPacket, this->outputSignal(i).getDescriptor(), rows);
            samples.out.push_back(packets[i].assigned() ? packets[i].getRawData() : nullptr);
        }

        try
        {
            process(samples);
        }
        catch (const std::exception& e)
        {
            this->fail(e.what());
            return false;
        }
        restarted = false;

        if (domainPacket.assigned())
            this->sharedDomainOutput().sendPacket(domainPacket);
        for (SizeT i = 0; i < packets.size(); ++i)
            if (packets[i].assigned())
                this->outputSignal(i).sendPacket(packets[i]);
        if (samples.warning.has_value())
            this->showWarning(*samples.warning);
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
        takeStatus(status);
        this->reconfigureNoLock();
    }

    void takeStatus(const MultiReader2StatusPtr& status)
    {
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
            slots[i].elements = elementCount(descriptor);
        }
        inputDomain = status.getDomainDescriptor();
        lastStatus = status;
        if (restart)
            restartWindows();
    }

    void restartWindows()
    {
        carried = 0;
        aligned = false;
        restarted = true;
    }

    // Outputs keep their descriptors while no input is read, so a short dropout does not change them downstream
    bool configureRun() override
    {
        if (this->isInError())
            restartWindows();
        FbSetup setup(this->fixedOutputCount());
        for (const auto& slot : slots)
            setup.inputList.push_back(slot.input);
        const auto isRead = [](const FbSetup::Input& input) { return input.descriptor.assigned(); };
        if (std::none_of(setup.inputList.begin(), setup.inputList.end(), isRead))
            return false;

        setup.domainDescriptor = inputDomain;
        configure(setup);
        if (!setup.rejected.empty() && (params.getErrorPolicy() == MultiReader2ErrorPolicy::Invalidate ||
                                        std::none_of(setup.inputList.begin(), setup.inputList.end(), isRead)))
            throw std::runtime_error(this->joined(setup.rejected));
        for (const auto& reason : setup.rejected)
            this->addWarning(reason);
        apply(setup);
        return true;
    }

    void apply(const FbSetup& setup)
    {
        if (setup.ownBuffers && setup.window != 1)
            throw std::invalid_argument("A block with its own buffers cuts its own windows");
        if (setup.timeSample >= setup.window)
            throw std::invalid_argument(
                fmt::format("The output time (sample {}) must be inside the window ({})", setup.timeSample, setup.window));
        if (setup.buffer != 0 && setup.buffer < setup.window)
            throw std::invalid_argument(
                fmt::format("The buffer ({}) must hold at least the window ({})", setup.buffer, setup.window));

        std::vector<bool> nowAccepted;
        for (const auto& input : setup.inputList)
            nowAccepted.push_back(input.descriptor.assigned());
        if (setup.window != window || setup.hop != hop || setup.timeSample != timeSample || setup.atOnce != atOnce ||
            setup.ownBuffers != ownBuffers || nowAccepted != accepted)
            restartWindows();
        window = setup.window;
        hop = setup.hop;
        timeSample = setup.timeSample;
        atOnce = setup.atOnce;
        ownBuffers = setup.ownBuffers;
        accepted = std::move(nowAccepted);
        allocateBuffers(setup.buffer);

        const auto rule = inputDomain.getRule().getParameters();
        inputDelta = rule.get("delta");
        ruleStart = rule.get("start");
        gridStart = ruleStart;
        if (const auto reference = inputDomain.getReferenceDomainInfo(); reference.assigned() && reference.getReferenceDomainOffset().assigned())
            gridStart += static_cast<Int>(reference.getReferenceDomainOffset());
        const auto outputDomain =
            hop == 1 ? inputDomain
                     : DataDescriptorBuilderCopy(inputDomain).setRule(LinearDataRule(inputDelta * static_cast<Int>(hop), ruleStart)).build();
        this->applyOutputs(setup, outputDomain);
    }

    void allocateBuffers(SizeT requested)
    {
        SizeT largest = 1;
        for (const auto& slot : slots)
            if (slot.input.descriptor.assigned())
                largest = std::max(largest, slot.sampleSize);
        capacity = requested != 0 ? requested : window + std::max<SizeT>(1, defaultReadBytes / largest);
        for (SizeT i = 0; i < slots.size(); ++i)
        {
            auto& slot = slots[i];
            const bool used = slot.input.descriptor.assigned() && !(ownBuffers && accepted[i]);
            const SizeT size = used ? (capacity * slot.sampleSize + sizeof(double) - 1) / sizeof(double) : 0;
            if (size == slot.storageSize)
                continue;
            std::unique_ptr<double[]> storage(size != 0 ? new double[size] : nullptr);
            if (carried > 0 && size != 0)
                std::memcpy(storage.get(), slot.at(0), carried * slot.sampleSize);
            slot.storage = std::move(storage);
            slot.storageSize = size;
        }
    }

    // The reader only knows that an input was refused; this puts the reason in its place
    std::string readerMessage() const
    {
        std::string message = lastStatus.getStatusMessage();
        for (const auto& slot : slots)
        {
            const auto signal = slot.input.port.getSignal();
            const auto descriptor = signal.assigned() ? signal.getDescriptor() : nullptr;
            const auto id = slot.input.port.getLocalId().toStdString();
            const auto refused = id + ": value descriptor rejected by the owner";
            const auto at = message.find(refused);
            if (at == std::string::npos || !descriptor.assigned())
                continue;
            if (const auto reason = whyRefused(descriptor, *reading); !reason.empty())
                message.replace(at, refused.size(), id + ": " + reason);
        }
        return message;
    }

    std::pair<ComponentStatus, std::string> inputStatus() override
    {
        if (slots.empty())
            return {ComponentStatus::Warning, "No signals connected!"};
        auto level = lastStatus.getStatus();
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
        return {level, readerMessage()};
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
    const std::shared_ptr<const FbReading> reading;
    MultiReader2ParamsPtr params;
    MultiReader2Ptr reader;
    MultiReader2StatusPtr lastStatus;

    std::vector<Slot> slots;
    std::vector<bool> accepted;  // per slot: read, and not rejected by the block
    DataDescriptorPtr inputDomain;
    Int inputDelta = 1;
    Int ruleStart = 0;
    Int gridStart = 0;  // the domain's start and reference offset, in ticks

    bool restarted = true;
    bool aligned = false;  // the next sample continues the window grid
    SizeT window = 1;
    SizeT hop = 1;
    SizeT timeSample = 0;  // the sample of a window that gives its output the time
    bool atOnce = false;
    SizeT capacity = 1;  // samples each slot's buffer holds
    bool ownBuffers = false;
    std::vector<void*> targets;
    SizeT carried = 0;  // samples kept at the front of every slot for the next window
    Int carriedTick = 0;

    InputPortConfigPtr freePort;
    std::string portPrefix;
    int nextPortId = 1;
};

END_NAMESPACE_OPENDAQ
