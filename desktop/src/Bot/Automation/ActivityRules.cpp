#include "Bot/Automation/ActivityRules.hpp"
#include "Core/ParseNumber.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/Items/CrimeCombat.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace zephyr::bot::activity {
namespace {
std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}
std::optional<double> numberAfter(std::string_view s, std::string_view key) {
    const auto at = s.find(key);
    if (at == std::string_view::npos) return {};
    s = trim(s.substr(at + key.size()));
    double n = 0;
    auto r = core::parseDouble(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc{} || !std::isfinite(n) || n < 0) return {};
    if (r.ptr != s.data() + s.size() && !std::isspace(static_cast<unsigned char>(*r.ptr)) && *r.ptr != '|') return {};
    return n;
}
bool callback(std::string_view id, std::string_view prefix) {
    if (!id.starts_with(prefix)) return false;
    id.remove_prefix(prefix.size());
    if (id.empty() || id.size() > 5) return false;
    unsigned n = 0;
    auto r = std::from_chars(id.data(),id.data()+id.size(),n);
    return r.ec == std::errc{} && r.ptr == id.data()+id.size() && n > 0 && n <= 65535;
}
/// The server offers the tool under its own item name ("Surgical Sponge",
/// verified in the retail items.dat: 1258 Sponge, 1260 Scalpel, 1270 Stitches).
/// Older captures and the test fixtures use the bare tool name. Accept both.
std::string toolName(std::string_view label) {
    std::string out(trim(normalized(label)));
    constexpr std::string_view prefix = "surgical ";
    if (out.starts_with(prefix)) out.erase(0, prefix.size());
    return out;
}
Choice tool(const DialogRequest& d, std::string_view label, const char* reason) {
    for (const auto& b : d.buttons) {
        if (callback(b.id,"tool") && toolName(b.label) == label)
            return {b.id,reason,label != "fix it" && label != "fix it!"};
    }
    return {{},"Required tool unavailable: " + std::string(label),false};
}
bool knownDiagnosis(std::string_view s) {
    for (auto name : {"flu", "nose job", "lung tumor", "brain tumor", "heart attack", "liver infection", "kidney failure", "appendicitis", "world lock", "damaged spine", "herniated disc", "broken everything", "run over", "head injury", "trauma", "broke", "broken arm", "broken leg", "torn punching muscle", "gem cuts", "broken heart", "grumbleteeth", "chicken feet", "lupus", "moldy guts", "ecto-bones", "chaos infection", "fatty liver", "brainworms"})
        if (s.find(name) != std::string_view::npos) return true;
    return false;
}
}
std::string normalized(std::string_view s) {
    auto out = game::colorStripped(std::string(s));
    std::transform(out.begin(),out.end(),out.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    return out;
}
std::optional<int> embeddedNumber(const DialogRequest& d, std::string_view key) {
    std::optional<int> result;
    for (const auto& [k,v] : d.embedded) if(k==key) {
        if (result) return {}; // Ambiguous repeated protocol field.
        auto s = trim(v); if (!s.empty() && s.back()=='|') s.remove_suffix(1);
        int n = 0; auto r = std::from_chars(s.data(),s.data()+s.size(),n);
        if(r.ec!=std::errc{} || r.ptr!=s.data()+s.size() || n<0) return {};
        result=n;
    }
    return result;
}
std::optional<SurgeryPatient> surgeryPatient(const DialogRequest& d) {
    if(d.name!="surgery")return {};
    SurgeryPatient s;
    unsigned pulseRows=0, statusRows=0, temperatureRows=0, incisionRows=0;
    const auto text=normalized(d.text);
    // Status rows precede the spacer; action-result prose must not masquerade as vital signs.
    for (size_t at=0; at<text.size();) {
        const auto end=text.find('\n',at);
        auto line=trim(std::string_view(text).substr(at,end==std::string::npos?text.size()-at:end-at));
        if (line.find("pulse:")!=std::string_view::npos) {
            if(++pulseRows>1)return {};
            s.pulseKnown=line.find("pulse: strong")!=std::string_view::npos || line.find("pulse: steady")!=std::string_view::npos || line.find("pulse: weak")!=std::string_view::npos || line.find("pulse: extremely weak")!=std::string_view::npos;
            s.criticallyWeakPulse=line.find("extremely weak")!=std::string_view::npos;
            s.weakPulse=s.criticallyWeakPulse || line.find("pulse: weak")!=std::string_view::npos;
        }
        if (line.find("status:")!=std::string_view::npos) {
            if(++statusRows>1)return {};
            s.heartStopped=line.find("heart stopped")!=std::string_view::npos || line.find("heart has stopped")!=std::string_view::npos;
            if(line.find("unconscious")!=std::string_view::npos)s.consciousness=Consciousness::Unconscious;
            else if(line.find("coming to")!=std::string_view::npos)s.consciousness=Consciousness::ComingTo;
            else if(line.find("near coma")!=std::string_view::npos)s.consciousness=Consciousness::NearComa;
            else if(line.find("awake")!=std::string_view::npos)s.consciousness=Consciousness::Awake;
        }
        if(line.starts_with("temp:")) {
            if(++temperatureRows>1)return {};
            s.temperature=numberAfter(line,"temp:");
        }
        if(line.starts_with("incisions:")) {
            if(++incisionRows>1)return {};
            const auto n=numberAfter(line,"incisions:");
            if(n && *n<=100 && std::floor(*n)==*n)s.incisions=static_cast<unsigned>(*n);
        }
        if(line.starts_with("patient ") || line.starts_with("patient's ")) {
            s.undiagnosed|=line.find("not been diagnosed")!=std::string_view::npos;
            s.bleeding|=line.find("losing blood")!=std::string_view::npos;
            s.rapidBleeding|=line.find("very quickly")!=std::string_view::npos;
            s.feverRising|=line.find("fever is")!=std::string_view::npos;
            if(knownDiagnosis(line))s.diagnosis=std::string(line);
        }
        s.undiagnosed|=line.find("patient has not been diagnosed")!=std::string_view::npos;
        s.blind|=line.find("can't see what you are doing")!=std::string_view::npos;
        s.impairedVision|=line.find("hard to see your work")!=std::string_view::npos;
        s.dirty|=line.find("site: unclean")!=std::string_view::npos || line.find("site: unsanitary")!=std::string_view::npos || line.find("site: not sanitized")!=std::string_view::npos;
        s.siteKnown|=s.dirty || line.find("site: clean")!=std::string_view::npos;
        if(line.find("bone")!=std::string_view::npos && line.find("shattered")!=std::string_view::npos)s.shattered=true;
        if(line.find("bone")!=std::string_view::npos && line.find("broken")!=std::string_view::npos)s.broken=true;
        s.loveStruck|=line.find("love struck")!=std::string_view::npos;
        if(end==std::string::npos)break;
        at=end+1;
    }
    return s;
}
Choice surgeryChoice(const DialogRequest& d, bool fixed) {
    const auto parsed=surgeryPatient(d); if(!parsed)return {{},"Not a surgery dialog"};
    const auto& s=*parsed;
    auto get=[&](std::string_view label,const char* why){return tool(d,label,why);};
    auto antibiotics=[&](){auto c=get("antibiotics","Reduce fever");return c.button.empty()?get("lab kit","Unlock fever treatment"):c;};
    if(s.blind)return get("sponge","Restore obscured visibility");
    if(s.heartStopped)return get("defibrillator","Restart stopped heart");
    if(s.criticallyWeakPulse)return get("transfusion","Restore critically weak pulse");
    if(s.rapidBleeding && s.weakPulse)return get("stitches","Stop severe blood loss");
    if(s.impairedVision)return get("sponge","Restore visibility");
    if(!s.temperature || !s.incisions || !s.consciousness || !s.pulseKnown || !s.siteKnown)return {{},"Missing or malformed patient vital signs"};
    if(*s.temperature<80 || *s.temperature>120)return {{},"Unexpected temperature range"};
    if(s.loveStruck)return get("love mallet","Treat Love Struck");
    const bool awake=*s.consciousness==Consciousness::Awake || *s.consciousness==Consciousness::ComingTo;
    if(awake && *s.incisions>0)return get("anesthetic","Patient is waking with open incisions");
    if(s.bleeding && (*s.incisions==0 || fixed))return get("stitches","Treat bleeding");
    if(s.bleeding && s.rapidBleeding) {
        auto c=get("clamp","Reduce bleeding while preserving treatment incisions");
        return c.button.empty()?get("stitches","Stop severe bleeding"):c;
    }
    if(*s.temperature>=103 || s.feverRising)return antibiotics();
    if(s.undiagnosed) {
        auto c=get("ultrasound","Diagnose patient");
        return c.button.empty()?get("lab kit","Diagnose patient using an offered lab kit"):c;
    }
    if(s.diagnosis.empty())return {{},"Unsupported or missing diagnosis"};
    if(s.weakPulse)return get("transfusion","Stabilize weak pulse");
    if(s.dirty)return get("antiseptic","Clean the operating site");
    auto fix=get("fix it","Treat diagnosed problem");
    if(fix.button.empty())fix=get("fix it!","Treat diagnosed problem");
    if(!fix.button.empty()) {
        if(awake)return get("anesthetic","Put patient to sleep before treatment");
        if(*s.consciousness!=Consciousness::Unconscious)return {{},"Patient consciousness is unsafe for treatment"};
        return fix;
    }
    const bool boneOnly=s.diagnosis.find("broke his arm")!=std::string::npos || s.diagnosis.find("broke his leg")!=std::string::npos || s.diagnosis.find("broken arm")!=std::string::npos || s.diagnosis.find("broken leg")!=std::string::npos;
    const bool flu=s.diagnosis.find("flu")!=std::string::npos;
    const bool treated=fixed||boneOnly||flu;
    if(treated && s.shattered && *s.incisions>1)return get("stitches","Close to one incision for bone repair");
    if(treated && s.shattered && *s.incisions==1)return get("pins","Repair shattered bone through open incision");
    if(treated && !s.shattered && *s.incisions>0)return get("stitches","Close incisions after treatment");
    if(s.broken && !s.shattered && *s.incisions==0)return get("splint","Repair broken bone");
    if(*s.temperature>100.4)return antibiotics();
    if(!treated || (s.shattered && *s.incisions==0)) {
        if(awake)return get("anesthetic","Put patient to sleep before incision");
        if(*s.consciousness!=Consciousness::Unconscious)return {{},"Patient is not safely unconscious"};
        return get("scalpel","Advance the diagnosed treatment until the server offers Fix It");
    }
    return {{},"Await server result; no remaining supported treatment"};
}
std::optional<CrimePatient> crimePatient(const DialogRequest& d) {
    if(d.name!="crime_edit")return {};
    CrimePatient out; unsigned found=0;
    const auto text=normalized(d.text);
    CrimePatient::Fighter* current=nullptr;
    for(size_t at=0;at<text.size();) {
        const auto end=text.find('\n',at);
        auto line=trim(std::string_view(text).substr(at,end==std::string::npos?text.size()-at:end-at));
        const auto hp=line.find(" - life:");
        if(hp!=std::string_view::npos) {
            if(found>=2)return {};
            current=found++==0?&out.player:&out.villain;
            current->name=std::string(trim(line.substr(0,hp)));
            auto values=trim(line.substr(hp+8));
            const auto slash=values.find('/'); if(slash==std::string_view::npos)return {};
            const auto a=std::from_chars(values.data(),values.data()+slash,current->hp);
            const auto b=std::from_chars(values.data()+slash+1,values.data()+values.size(),current->maxHp);
            if(a.ec!=std::errc{}||a.ptr!=values.data()+slash||b.ec!=std::errc{}||b.ptr!=values.data()+values.size()||current->hp<0||current->maxHp<1||current->hp>current->maxHp||current->maxHp>10000)return {};
        } else if(current) { current->effects.append(line);current->effects.push_back('\n'); }
        if(end==std::string::npos)break;at=end+1;
    }
    return found==2?std::optional(out):std::nullopt;
}
Choice crimeChoice(const DialogRequest& d) {
    using namespace game::crime;
    const auto s=crimePatient(d);if(!s)return {{},"Missing or malformed battle HP"};
    const Villain* villain=nullptr;
    for(const auto& v:villains())if(normalized(v.name)==s->villain.name){villain=&v;break;}
    if(!villain || villain->randomDeck)return {{},"Villain deck is not established; manual play required"};
    float best=-std::numeric_limits<float>::infinity(); Choice result; bool unknownCard=false;
    const auto has=[&](std::string_view effect){return s->player.effects.find(effect)!=std::string::npos;};
    for(const auto& button:d.buttons) {
        if(!callback(button.id,"c"))continue;
        const auto label=normalized(button.label);
        const Card* c=nullptr;for(const auto& x:cards())if(normalized(x.name)==label){c=&x;break;}
        if(!c || c->passive()){unknownCard=true;continue;}
        unsigned countered=0,counter=0;
        for(auto foe:villain->deck) {countered+=counters(card(foe).element,c->element);counter+=counters(c->element,card(foe).element);}
        float damage=static_cast<float>(c->damage)*(1.0f-static_cast<float>(countered)/5.0f);
        if(c->id==CardId::Crush)damage=3.0f*static_cast<float>(std::count_if(villain->deck.begin(),villain->deck.end(),[](auto id){return card(id).element==Element::Lightning;}))/5.0f;
        if(c->id==CardId::Incinerate)damage+=static_cast<float>(std::count_if(villain->deck.begin(),villain->deck.end(),[](auto id){return card(id).element==Element::Muscle;}))/5.0f;
        if(s->villain.effects.find("block the next")!=std::string::npos && c->element!=Element::Lightning)damage=0;
        float score=damage*3.0f+static_cast<float>(counter)*0.7f;
        if(c->id==CardId::Regeneration)score+=std::min(2,s->player.maxHp-s->player.hp)*(s->player.hp<=3?4.0f:2.0f);
        if(c->id==CardId::Barrier)score+=s->player.hp<=2?3.0f:0.6f;
        if(c->id==CardId::Mirror)score+=static_cast<float>(std::count_if(villain->deck.begin(),villain->deck.end(),[](auto id){return card(id).element==Element::Fire;}));
        if(c->id==CardId::Storm && !has("thunderstorm"))score+=3;
        if(c->id==CardId::Charge && !has("overcharge"))score+=2;
        if(c->id==CardId::Overheat && !has("overheat"))score+=2;
        if(c->id==CardId::Flame && !has("flame on"))score+=1;
        if(c->id==CardId::Revive && s->player.hp<=2 && !has("resuscitate"))score+=4;
        if(has("puddle")&&c->element==Element::Lightning)score-=s->player.hp==1?100.0f:3.0f;
        if(c->damage>=s->villain.hp && c->damage>0)score+=2;
        if(score>best){best=score;result={button.id,"Evaluate offered card against observed HP, effects and known villain deck",false};}
    }
    if(result.button.empty() && unknownCard)return {{},"Unsupported offered card; manual choice required"};
    if(result.button.empty())for(const auto& b:d.buttons)if(b.id=="passturn")return {b.id,"No available card; pass turn",false};
    if(result.button.empty())result.reason="No supported legal card available";
    return result;
}
}
