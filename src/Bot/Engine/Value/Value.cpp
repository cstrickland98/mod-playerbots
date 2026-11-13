/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Value.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Playerbots.h"
#include "Timer.h"

UnitCalculatedValue::UnitCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<Unit*>(botAI, name, checkInterval)
{
}

std::string const UnitCalculatedValue::Format()
{
    Unit* unit = Calculate();
    return unit ? unit->GetName() : "<none>";
}

std::string const UnitManualSetValue::Format()
{
    Unit* unit = Get();
    return unit ? unit->GetName() : "<none>";
}

std::string const Uint8CalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

std::string const Uint32CalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

std::string const FloatCalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

CDPairCalculatedValue::CDPairCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<CreatureData const*>(botAI, name, checkInterval)
{
    // lastCheckTime = getMSTime() - checkInterval / 2;
}

std::string const CDPairCalculatedValue::Format()
{
    CreatureData const* creatureData = Calculate();
    if (creatureData)
    {
        CreatureTemplate const* bmTemplate = sObjectMgr->GetCreatureTemplate(creatureData->id);
        return bmTemplate ? bmTemplate->Name : "<none>";
    }

    return "<none>";
}

CDPairListCalculatedValue::CDPairListCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<std::vector<CreatureData const*>>(botAI, name, checkInterval)
{
    // lastCheckTime = time(nullptr) - checkInterval / 2;
}

std::string const CDPairListCalculatedValue::Format()
{
    std::ostringstream out;
    out << "{";
    std::vector<CreatureData const*> cdPairs = Calculate();
    for (CreatureData const* cdPair : cdPairs)
    {
        out << cdPair->id << ",";
    }

    out << "}";
    return out.str();
}

ObjectGuidCalculatedValue::ObjectGuidCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<ObjectGuid>(botAI, name, checkInterval)
{
    // lastCheckTime = time(nullptr) - checkInterval / 2;
}

std::string const ObjectGuidCalculatedValue::Format()
{
    ObjectGuid guid = Calculate();
    return guid ? std::to_string(guid.GetRawValue()) : "<none>";
}

ObjectGuidListCalculatedValue::ObjectGuidListCalculatedValue(PlayerbotAI* botAI, std::string const name,
                                                             int32 checkInterval)
    : CalculatedValue<GuidVector>(botAI, name, checkInterval)
{
}

std::string const ObjectGuidListCalculatedValue::Format()
{
    std::ostringstream out;
    out << "{";

    GuidVector guids = Calculate();
    for (GuidVector::iterator i = guids.begin(); i != guids.end(); ++i)
    {
        ObjectGuid guid = *i;
        out << guid.GetRawValue() << ",";
    }
    out << "}";

    return out.str();
}

void UnitValueRef::Store(Unit* storedUnit, uint32 updateSerial)
{
    guid = storedUnit ? storedUnit->GetGUID() : ObjectGuid::Empty;
    unit = storedUnit;
    serial = updateSerial;
    if (mirror)
        *mirror = guid;
}

Unit* UnitValueRef::Resolve(PlayerbotAI* botAI)
{
    if (guid.IsEmpty())
        return nullptr;

    uint32 const currentSerial = botAI ? botAI->GetUpdateSerial() : 0;
    if (!(currentSerial & 1) || serial != currentSerial)
    {
        // A player on any map, as the pointer kept before allowed (group members); anything else on the bot's map,
        // the only map whose objects the bot's thread may reach
        Player* bot = botAI ? botAI->GetBot() : nullptr;
        Map* map = bot ? bot->FindMap() : nullptr;
        if (guid.IsPlayer())
            unit = ObjectAccessor::FindPlayer(guid);
        else if (!map)
            unit = nullptr;
        else if (guid.IsPet())
            unit = map->GetPet(guid);
        else
            unit = map->GetCreature(guid);

        serial = currentSerial;
    }

    // Prevent crashing by InWorld check
    return unit && unit->IsInWorld() ? unit : nullptr;
}

Unit* UnitCalculatedValue::Get()
{
    if (checkInterval >= 2)
    {
        time_t now = getMSTime();
        if (lastCheckTime && now - lastCheckTime < checkInterval)
            return unitRef.Resolve(botAI);

        lastCheckTime = now;
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(
        PERF_MON_VALUE, this->getName(), this->context ? &this->context->performanceStack : nullptr);
    Unit* unit = Calculate();
    if (pmo)
        pmo->finish();

    unitRef.Store(unit, botAI ? botAI->GetUpdateSerial() : 0);
    // Prevent crashing by InWorld check
    return unit && unit->IsInWorld() ? unit : nullptr;
}

Unit* UnitCalculatedValue::LazyGet()
{
    if (!lastCheckTime)
        return Get();

    return unitRef.Resolve(botAI);
}

Unit*& UnitCalculatedValue::RefGet()
{
    value = Get();
    return value;
}

void UnitCalculatedValue::Set(Unit* unit) { unitRef.Store(unit, botAI ? botAI->GetUpdateSerial() : 0); }

Unit* UnitManualSetValue::Get() { return unitRef.Resolve(botAI); }

Unit* UnitManualSetValue::LazyGet() { return unitRef.Resolve(botAI); }

Unit*& UnitManualSetValue::RefGet()
{
    value = Get();
    return value;
}

void UnitManualSetValue::Set(Unit* unit) { unitRef.Store(unit, botAI ? botAI->GetUpdateSerial() : 0); }

void UnitManualSetValue::Reset() { unitRef.Store(defaultValue, botAI ? botAI->GetUpdateSerial() : 0); }
