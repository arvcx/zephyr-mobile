# Auto Surgery research

Research snapshot: 2026-12-01. This describes **game mechanics**, not medical advice. The requested Growtopia Wiki is community-maintained, not authoritative server documentation; the claims below are reported by that source and have not been independently verified against an authorized game session. In particular, no raw surgery dialog, button identifier, item ID, or packet schema was established from these pages. [Guide](https://growtopiawiki.com/w/Guide:Surgery), [tool index](https://growtopiawiki.com/w/Surgical_Tool).

## Patients and prerequisites

A player patient stands on a Hospital Bed or Starship Sickbay Bed and must not have the recovering mod; another player wrenches them and selects Perform Surgery. Surg-E and Train-E are robot patients. Train-E has no skill failures and only the first 20 successes increase surgeon skill; successes on Surg-E or players increase skill up to 100. Train-E does not count for the 5,000-surgery doctor title. Do not assume identical reward or cooldown behavior beyond these documented differences. [Guide](https://growtopiawiki.com/w/Guide:Surgery).

The Auto Surgeon Station is a different, paid hospital-world facility: the owner supplies tools and selects a malady and price; a patient pays to cure that malady. The wiki says the patient receives neither prize nor recovering mod. It is not evidence of the interactive surgery protocol. [Station](https://growtopiawiki.com/w/Auto_Surgeon_Station).

## Tools

The wiki lists 14 types; tools are consumed on use, including skill failures, subject to equipment effects. All except Love Mallet may come from a tool tree, tool bag, or Surgical Kit; the wiki separately says two Love Mallets accompany the kit during Valentine's Week. The Surgery Starter Pack supplies practice equipment rather than tools. The listed store contents and prices may change. An Empty Surgery Tray is an unavailable-tool indicator, not a surgical tool. [Tool index](https://growtopiawiki.com/w/Surgical_Tool), [guide](https://growtopiawiki.com/w/Guide:Surgery).

| Tool | Reported effect and prerequisite |
| --- | --- |
| Defibrillator | Restarts a stopped heart; only available then, and the guide says it must be used within two moves. |
| Sponge | Improves visibility; mandatory when nothing can be seen. |
| Anesthetic | Adds nine unconscious turns (four with hyperactive); unsafe excess can cause permanent coma. |
| Stitches | Reduces incisions and bleeding; closing the last incision stops bleeding. With no incisions it can treat bleeding. |
| Scalpel | Makes an incision; using it while awake fails surgery. Further cutting after the needed opening can worsen bleeding. |
| Ultrasound | Reveals most diagnoses, bones, and extra conditions; not needed for flu or nose job. |
| Antiseptic | Improves operation-site sanitation. |
| Lab Kit | Unlocks antibiotics and can reveal conditions. |
| Antibiotics | Reduces temperature/infection after lab work; effectiveness can vary. |
| Transfusion | Improves weak pulse; wasted at strong pulse. |
| Splint | Repairs broken bones. |
| Pins | Converts shattered to broken bones; requires an incision. |
| Clamp | Reduces bleeding; requires an incision. |
| Love Mallet | Treats seasonal Love Struck, which otherwise deepens unconsciousness. |

## Patient state and outcomes

Reported visible fields include pulse (strong, steady, weak, extremely weak), consciousness/heart status (awake, coming to, unconscious, near coma, heart stopped), numerical temperature and fever trend, sanitation, visibility, incision count, broken and shattered counts, bleeding and special-condition alerts. Missing fields must stay unknown: the guide does not specify which fields appear on every dialog. Visibility and bleeding can worsen across turns; a patient waking with open incisions can bleed heavily. A heart stop and fully obscured visibility can compete; the wiki recommends sponge first when visibility is merely becoming difficult, then defibrillator, but exact timing and blocked actions must be verified from actual dialogs. [Guide, patient status and tips](https://growtopiawiki.com/w/Guide:Surgery).

The guide reports successful completion when the diagnosis is fixed, bones and incisions cleared, no visible bleeding, temperature at most 100.4, and the heart is not stopped. Failure can follow an untreated heart stop, cutting an awake patient, bleeding out, temperature over 110, excess anesthesia, abandoning the patient, or destruction of the robot. The guide is internally uncertain on the exact hyperactive anesthesia limit, so do not encode a guessed threshold. [Guide](https://growtopiawiki.com/w/Guide:Surgery).

## Skill failures

A failure consumes the tool and may waste a turn or change state: scalpel can add an incision with excess bleeding; anesthetic can worsen visibility; antibiotics can accelerate fever; transfusion can worsen sanitation and visibility; splint can cause bleeding; pins can cause bleeding and reduce visibility. Defibrillator, sponge, stitches, ultrasound, antiseptic, lab kit, clamp and Fix It failures are described as wasted moves. The Love Mallet consequence is described as presumed rather than certain. Surgeon role Steady Hands reduces failure risk; its listed maximum is three percentage points at role level 10. These are not reliable probabilities for a simulator without additional measurement. [Guide](https://growtopiawiki.com/w/Guide:Surgery), [Surgeon role](https://growtopiawiki.com/w/Update:Role_Up!/Surgeon).

## Diagnoses

These are the guide's described starting patterns and typical incision requirements, not fixed action sequences. Additional conditions, skill failures and spontaneous events can change them. Fix It availability and the updated patient state must be observed; the guide does not always explicitly state when Fix It is pressed. [Guide](https://growtopiawiki.com/w/Guide:Surgery).

| Diagnosis | Reported distinguishing features / treatment progress |
| --- | --- |
| Broken Arm | One broken bone, slight bleeding; splint and stitches, no Fix It. |
| Broken Leg | One broken and one shattered; one incision for pins, then stitches and splints; no Fix It. |
| Bird, Turtle, Monkey Flu | Fever variants; lab work and antibiotics. |
| Nose Job | Clean; one incision; ultrasound unnecessary. |
| Lung Tumor | Clean; one incision and Fix It. |
| Heart Attack | Clean; two incisions. |
| Brain Tumor | Clean; five incisions. |
| Liver Infection | Fever and unclean; two incisions. |
| Kidney Failure | Fever and unclean; one incision. |
| Appendicitis | Rising fever and unsanitary; three incisions. |
| Swallowed a World Lock | Fever, unclean, low visibility; two incisions; sanitation and visibility deteriorate quickly. |
| Herniated Disc / Damaged spine | Near-fever, three incisions. |
| Broken Everything / run over by a truck | Four shattered bones and bleeding; two incisions, pins and splints. |
| Serious Head Injury | Weak pulse, rapid bleeding, unsanitary and low visibility; one incision. |
| Serious Trauma with punctured lung | Two broken, one shattered and bleeding; two incisions, pins and splints. |
| Massive Trauma | Three broken, two shattered and rapid bleeding; three incisions, pins and splints. |

## Maladies and vicious variants

| Malady | Reported features |
| --- | --- |
| Torn Punching Muscle | Clean; one incision. |
| Gem Cuts | Slight bleeding; two incisions. |
| Broken Heart | High rising fever, two shattered bones, frequent heart stops; two incisions. |
| Grumbleteeth | Fever, one shattered bone, low visibility; one incision. |
| Chicken Feet | Fever, two shattered bones, unsanitary; two incisions. |
| Chaos Infection | Fever, bleeding, broken bones; random temperature changes, sleep/waking and heart stops. Vicious makes random problems more frequent. |
| Lupus | Weak pulse, rising temperature and bleeding; spontaneous howling adds incisions and bleeding. Vicious increases howling; the wiki's description of bone counts is internally inconsistent. |
| Brainworms | Fever, bleeding, one shattered bone; Fix It can reverse and need repeating; vicious increases escape odds. |
| Moldy Guts | Fever, shattered bone, poor sanitation and visibility; sudden visibility loss can occur. Vicious makes temperature rise persistently and more severely. |
| Ecto-Bones | Six broken and two shattered bones; pins failures can create additional shattered bones. Vicious increases failure risk and guarantees the extra-bone consequence as described by the guide. |
| Fatty Liver | Rising fever and frequent heart stops while asleep; vicious increases heart-stop risk and antibiotic resistance. |

The guide describes vicious variants of the six vial maladies above, not distinct vicious mechanics for all eleven named maladies. Do not invent the missing variants. Vile Vials have a small chance to produce a vicious malady; UV Vaccine may make it easier. [Guide](https://growtopiawiki.com/w/Guide:Surgery).

## Other conditions and seasonal mechanics

The guide reports tough skin (two incisions to unlock certain actions), resistant infection (less antibiotic effect), filthy site (faster sanitation loss), hyperactivity (shorter anesthetic effect), and hemophilia (faster bleeding). Valentine's Love Struck requires the Love Mallet to avoid progressive unconsciousness. Other seasonal statuses, exact event timing, and whether these are exhaustively documented remain unverified. [Guide](https://growtopiawiki.com/w/Guide:Surgery).

## Implementation decisions and unresolved evidence

* Current live implementation is `Bot/Automation/ActivityRules` plus `LiveDialogTask`. The Automation panels use real dialogs, inventory and the existing bot transport; offline practice controls have been removed. Legacy simulator sources remain test helpers. The pure policy recognizes the listed diagnosis names and responds to current reported emergencies and offered tools. Recognition alone does not establish diagnosis-specific live completion coverage.
* [A public example script](https://www.scribd.com/document/680156086/AutoSurgPixelMorph-1) reports a `surgery` dialog and tool-button replies. This is third-party code rather than an authorized current capture; it does not verify current wire behavior, session correlation, or the complete dialog format. Do not treat it as a fixture.
* Treat the preceding as community-reported mechanics, not verified server behavior. A deterministic simulator implementing these rules would test its own assumptions, not demonstrate live correctness.
* The owner's local gtproxy recordings now provide one failed Surg-E session and one defeated Jimmy Snow session. They establish the surgery dialog/tool callback grammar and Crime battle coordinates/state/card callbacks. Neither recording proves a successful completion path. Tests combine these observed formats with explicitly synthetic states; synthetic numeric Fix It/seasonal callbacks are not asserted item IDs. Production callbacks always come from the current server dialog.
* Resolve inventory through the current local item database; the linked pages do not establish numeric item IDs. Distinguish absent inventory from unknown availability and do not infer that an empty tray identifies a particular cause.
* Never infer a diagnosis solely from a starting pattern: several overlap, conditions are stochastic, and the source contains ambiguities. Reevaluate after each confirmed update and pause on unsupported or unrecognized state.
* Tool counts, rewards and actual consumption require correlated inventory changes, not estimated decrements; equipment can affect consumption. Reserve inventory capacity for rewards where the game exposes sufficient information.
* A visible failure does not prove no progress. Compare before/after state and account for spontaneous effects. Duplicate or stale detection requires an observed correlation or ordering mechanism; identical dialog text alone can also be a legitimate new turn.
* Exact diagnosis completion semantics, transient alerts, malady variants, seasonal cases, simultaneous emergencies, Train-E rewards, cancellation/reconnection behavior, and simulator transition probabilities need authorized observations. The source gives contradictory hyperactive limits and inconsistent Lupus bones; preserve uncertainty.
* `Fix It` completion is conservatively inferred only from a fresh dialog with unchanged incision count, no reported skill failure and no remaining Fix It button. A returning button reverses the inference (Brainworms). This needs successful live captures before broad release qualification. The task never estimates stochastic transition probabilities.
* Current implementation does not meet the original all-diagnosis, patient-type, aggregate-statistics, automatic session-start or release-validation acceptance criteria. See `docs/LIVE_SURGERY_CRIME.md` for the precise current scope and remaining evidence.
