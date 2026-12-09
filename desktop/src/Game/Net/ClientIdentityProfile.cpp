#include "Game/Net/ClientIdentityProfile.hpp"
#include "Core/Update.hpp"
#include <algorithm>
#include <array>

namespace zephyr::game {
namespace {
bool numericVersion(std::string_view value) {
    if(value.empty() || value.size()>32 || value.front()=='.' || value.back()=='.') return false;
    bool dot=false;
    for(unsigned char c:value) {
        if(c=='.') {if(dot) return false;dot=true;}
        else {if(c<'0'||c>'9') return false;dot=false;}
    }
    return true;
}
core::Error invalid(const char* message) { return {core::ErrorCode::UPDATE_MANIFEST_MALFORMED,message}; }
}

Result<ClientIdentityProfile> parseClientIdentityProfile(const JsonValue& value) {
    if(!value.isObject() || value["schema"].type()!=JsonValue::Type::Int || value["schema"].asInt()!=1)
        return invalid("Unsupported client profile schema; a compatible Zephyr build is required.");
    ClientIdentityProfile result;
    if(value["revision"].type()!=JsonValue::Type::Int || value["revision"].asInt()<=0)
        return invalid("Client profile revision must be a positive integer.");
    result.revision=static_cast<uint64_t>(value["revision"].asInt());
    const auto protocol=[&](std::string_view key)->uint32_t {
        const auto& field=value[key];
        return field.type()==JsonValue::Type::Int && field.asInt()>0 && field.asInt()<=65535
            ? static_cast<uint32_t>(field.asInt()):0;
    };
    result.protocol=protocol("protocol"); result.redirectProtocol=protocol("redirect_protocol");
    if(!result.protocol || !result.redirectProtocol) return invalid("Client profile protocols must be integers in 1..65535.");
    if(!value["game_version"].isString()) return invalid("Client profile game version is missing.");
    result.gameVersion=value["game_version"].asString();
    if(!numericVersion(result.gameVersion)) return invalid("Client profile game version must be dotted numeric text.");
    const auto& fields=value["greeting_fields"];
    if(!fields.isObject() || fields.size()==0 || fields.size()>16 || !fields.contains("adc"))
        return invalid("Client profile needs adc and no more than 16 greeting fields.");
    constexpr std::array<std::string_view,24> reserved={"protocol","ltoken","platformid","game_version","deviceversion",
        "rid","mac","wk","hash","hash2","token","tankidname","tankidpass","klv","user","uuidtoken","auth","password","username",
        "version","secret","secrets","machine_id","client_id"};
    for(const auto& [key,field]:fields.asObject()) {
        auto lower=key;
        std::ranges::transform(lower,lower.begin(),[](unsigned char c){return c>='A'&&c<='Z'?static_cast<char>(c-'A'+'a'):static_cast<char>(c);});
        if(key.empty() || key.size()>32 || !std::ranges::all_of(key,[](unsigned char c){
            return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';
        }) || std::ranges::find(reserved,lower)!=reserved.end() || !field.isString())
            return invalid("Client profile contains a reserved or invalid greeting field.");
        const auto text=field.asString();
        if(key=="adc" && text.empty()) return invalid("Client profile adc must not be empty.");
        if(text.size()>128 || !std::ranges::all_of(text,[](unsigned char c){return c>=32 && c<=126 && c!='|';}))
            return invalid("Client profile greeting values must be bounded printable single-line text.");
        result.greetingFields.emplace_back(key,text);
    }
    return result;
}

core::Status applyClientIdentityProfile(GrowtopiaConstants& constants,const ClientIdentityProfile& profile) {
    if(profile.revision<constants.compatibilityRevision || profile.protocol<constants.protocol ||
        profile.redirectProtocol<constants.redirectProtocol || core::compareVersions(profile.gameVersion,constants.gameVersion)<0)
        return invalid("Client profile rollback refused; keeping the newer known identity.");
    // Revalidate typed input too: callers cannot bypass the wire-field boundary.
    JsonValue value=JsonValue::object();value.set("schema",1);value.set("revision",profile.revision);
    value.set("protocol",profile.protocol);value.set("redirect_protocol",profile.redirectProtocol);value.set("game_version",profile.gameVersion);
    JsonValue fields=JsonValue::object();for(const auto& [key,text]:profile.greetingFields) fields.set(key,text);
    value.set("greeting_fields",std::move(fields));
    if(const auto checked=parseClientIdentityProfile(value); checked.hasError()) return checked.error();
    if(profile.revision==constants.compatibilityRevision && constants.compatibilityRevision!=0 &&
        (profile.protocol!=constants.protocol || profile.redirectProtocol!=constants.redirectProtocol ||
         profile.gameVersion!=constants.gameVersion || profile.greetingFields!=constants.greetingFields))
        return invalid("Client profile changed without a new revision.");
    constants.protocol=profile.protocol; constants.redirectProtocol=profile.redirectProtocol;
    constants.gameVersion=profile.gameVersion; constants.greetingFields=profile.greetingFields;
    constants.compatibilityRevision=profile.revision;
    return core::Status::ok();
}
}
