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
#include <coreobjects/property_object_ptr.h>
#include <coreobjects/property_ptr.h>
#include <coreobjects/property_value_event_args_ptr.h>
#include <opendaq/component_type_builder_factory.h>
#include <opendaq/component_type_private.h>
#include <opendaq/context_ptr.h>
#include <opendaq/function_block_type_ptr.h>
#include <opendaq/module_info_ptr.h>

#include <functional>
#include <memory>
#include <string>
#include <type_traits>

BEGIN_NAMESPACE_OPENDAQ

// Experimental: part of ProcessingFb and PacketSinkFb, see processing_fb_impl.h and packet_sink_fb_impl.h

struct FbArgs
{
    ModuleInfoPtr moduleInfo;
    ContextPtr context;
    ComponentPtr parent;
    StringPtr localId;
    bool commonSettings = false;  // the settings live on the parent, which pushes them; the block declares no properties
};

inline FunctionBlockTypePtr makeFbType(const std::string& id,
                                       const std::string& name,
                                       const std::string& description,
                                       FunctionBlockInputPolicy inputPolicy,
                                       const ModuleInfoPtr& moduleInfo,
                                       const StringPtr& commonSettingsTypeId = nullptr,
                                       const PropertyObjectPtr& defaultConfig = nullptr)
{
    const auto builder = FunctionBlockTypeBuilder().setId(id).setName(name).setDescription(description).setInputPolicy(inputPolicy);
    if (commonSettingsTypeId.assigned())
        builder.setCommonSettingsTypeId(commonSettingsTypeId);
    if (defaultConfig.assigned())
        builder.setDefaultConfig(defaultConfig);
    const FunctionBlockTypePtr type = builder.build();
    if (moduleInfo.assigned())
        checkErrorInfo(type.asPtr<IComponentTypePrivate>(true)->setModuleInfo(moduleInfo));
    return type;
}

// Declares a property and keeps a member equal to its value. `changed` runs after a write, once for a whole update batch
class SettingsBinder
{
public:
    SettingsBinder(const PropertyObjectPtr& object, std::function<void()> changed)
        : target(object)
        , changed(std::make_shared<std::function<void()>>(std::move(changed)))
    {
        object.getOnEndUpdate() += [changed = this->changed](PropertyObjectPtr&, EndUpdateEventArgsPtr&) { (*changed)(); };
    }

    // The block or group the properties are added to, for properties, handlers and rules without a member
    const PropertyObjectPtr& object() const { return target; }

    // Numbers, booleans, strings and enums. An enum takes a selection's index or an enumeration's integer value
    template <typename T>
    void operator()(T& member, const PropertyPtr& property) const
    {
        (*this)(member, property, convert<T>);
    }

    // `parse` makes the member from the property's value, such as a struct or a list
    template <typename T, typename Parse>
    void operator()(T& member, const PropertyPtr& property, Parse parse) const
    {
        target.addProperty(property);
        member = parse(target.getPropertyValue(property.getName()));
        target.getOnPropertyValueWrite(property.getName()) +=
            [&member, parse = std::make_shared<Parse>(std::move(parse)), changed = changed](PropertyObjectPtr&,
                                                                                            PropertyValueEventArgsPtr& args)
        {
            member = (*parse)(args.getValue());
            if (!args.getIsUpdating())
                (*changed)();
        };
    }

private:
    template <typename T>
    static T convert(const BaseObjectPtr& value)
    {
        if constexpr (std::is_same_v<T, bool>)
            return static_cast<Bool>(value);
        else if constexpr (std::is_enum_v<T> || std::is_integral_v<T>)
            return static_cast<T>(static_cast<Int>(value));
        else if constexpr (std::is_floating_point_v<T>)
            return static_cast<T>(static_cast<Float>(value));
        else if constexpr (std::is_same_v<T, std::string>)
            return static_cast<std::string>(value);
        else
            return value;
    }

    const PropertyObjectPtr& target;
    std::shared_ptr<std::function<void()>> changed;  // shared, as an event handler holds at most 64 bytes
};

struct NoFbSettings
{
    void declare(const SettingsBinder&)
    {
    }
};

END_NAMESPACE_OPENDAQ
