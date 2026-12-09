# Crimefighting research and implementation

Research date: 2026-11-30. Evidence: community wiki descriptions, not an authorized server combat capture. This is an offline model, not a claim of server-equivalent combat.

## Sources

- [Villain guide](https://growtopiawiki.com/w/Guide:Villains)
- [In-game rules transcription](https://growtopiawiki.com/w/Crimefighting_Rules)
- [Crimefighting category](https://growtopiawiki.com/w/Category:Crimefighting)
- [Crime Wave](https://growtopiawiki.com/w/Crime_Wave)

## Rules and timing

A player selects five distinct cards; NPC hands may repeat cards. Both choices resolve together unless an elemental counter cancels one. The cycle is Ice > Fire > Muscle > Lightning > Ice. Other pairings do not cancel each other. Normal cooldown excludes the card on the following turn; Speed and Pulse exclude it on two following turns. Cosmic cards remain in the hand and cannot be selected.

Five cards are consumed when a battle ends, including escape. The simulator does not mutate inventory or assume a numeric Battle Boots saving probability. Base player HP is an explicit scenario input: the referenced rules do not establish a reliable current base HP.

## Card catalogue

34 definitions: 20 regular, 9 rare/event active cards, 5 Cosmic passives. Numeric item IDs are resolved by exact full name through the current ItemDatabase. A missing mapping remains unavailable, never item zero. Nebula Gas is documented on its own item page even though it was absent from the category excerpt.

| Card and source | Element | Damage | Healing | Cooldown | Model effect |
|---|---|---:|---:|---:|---|
| [Superpower - Heat Vision](https://growtopiawiki.com/w/Superpower_-_Heat_Vision) | Fire | 1 | 0 | 1 | Direct damage |
| [Superpower - Incinerate](https://growtopiawiki.com/w/Superpower_-_Incinerate) | Fire | 1 | 0 | 1 | 2 damage against Muscle |
| [Superpower - Flame On!](https://growtopiawiki.com/w/Superpower_-_Flame_On%21) | Fire | 0 | 1 | 1 | Retaliate for 1 on hits for next 3 turns |
| [Superpower - Liquify](https://growtopiawiki.com/w/Superpower_-_Liquify) | Fire | 1 | 0 | 1 | Disable opposing played card; replace previous melt |
| [Superpower - Overheat](https://growtopiawiki.com/w/Superpower_-_Overheat) | Fire | 0 | 0 | 1 | Next turn Fire +1 damage and immune to Ice counter |
| [Superpower - Ice Shards](https://growtopiawiki.com/w/Superpower_-_Ice_Shards) | Ice | 1 | 0 | 1 | Direct damage |
| [Superpower - Frost Breath](https://growtopiawiki.com/w/Superpower_-_Frost_Breath) | Ice | 0 | 0 | 1 | Only Fire may be played next turn |
| [Superpower - Ice Barrier](https://growtopiawiki.com/w/Superpower_-_Ice_Barrier) | Ice | 0 | 0 | 1 | Absorb next hit; Lightning bypasses |
| [Superpower - Puddle](https://growtopiawiki.com/w/Superpower_-_Puddle) | Ice | 0 | 0 | 1 | Punish Lightning for 1 for next 3 turns |
| [Superpower - Frozen Mirror](https://growtopiawiki.com/w/Superpower_-_Frozen_Mirror) | Ice | 1 | 0 | 1 | Reflect Fire card effects |
| [Superpower - Super Strength](https://growtopiawiki.com/w/Superpower_-_Super_Strength) | Muscle | 1 | 0 | 1 | Direct damage |
| [Superpower - Super Speed](https://growtopiawiki.com/w/Superpower_-_Super_Speed) | Muscle | 1 | 0 | 2 | Reveal opponent choice on next turn |
| [Superpower - Enrage](https://growtopiawiki.com/w/Superpower_-_Enrage) | Muscle | 0 | 0 | 1 | Block 1 this turn; next hit +1 |
| [Superpower - Crush](https://growtopiawiki.com/w/Superpower_-_Crush) | Muscle | 0 | 0 | 1 | 3 damage only against Lightning |
| [Superpower - Regeneration](https://growtopiawiki.com/w/Superpower_-_Regeneration) | Muscle | 0 | 1 | 1 | Heal 1 now and next turn |
| [Superpower - Shocking Fist](https://growtopiawiki.com/w/Superpower_-_Shocking_Fist) | Lightning | 1 | 0 | 1 | Direct damage |
| [Superpower - Thunderstorm](https://growtopiawiki.com/w/Superpower_-_Thunderstorm) | Lightning | 0 | 0 | 1 | 1 damage on next 2 turns; Muscle hit ends storm |
| [Superpower - Overcharge](https://growtopiawiki.com/w/Superpower_-_Overcharge) | Lightning | 0 | 0 | 1 | Lightning +1 until hit by Muscle |
| [Superpower - Megawatt Pulse](https://growtopiawiki.com/w/Superpower_-_Megawatt_Pulse) | Lightning | 2 | 0 | 1 | Direct damage |
| [Superpower - Resuscitate](https://growtopiawiki.com/w/Superpower_-_Resuscitate) | Lightning | 0 | 0 | 1 | Recover to 1 HP from lethal attack in next 3 turns |
| [Superpower - g-Virus](https://growtopiawiki.com/w/Superpower_-_g-Virus) | Muscle | 0 | 0 | 1 | Zombie attacks each turn and absorbs 1 incoming damage |
| [Superpower - Death Ray](https://growtopiawiki.com/w/Superpower_-_Death_Ray) | Fire | 3 | 0 | 1 | Direct damage |
| [Superpower - Duct Tape](https://growtopiawiki.com/w/Superpower_-_Duct_Tape) | Lightning | 0 | 0 | 1 | Disable opponent's played element for next 3 turns |
| [Superpower - Ban Hammer](https://growtopiawiki.com/w/Superpower_-_Ban_Hammer) | Ice | 0 | 0 | 1 | Third warning defeats opponent |
| [Superpower - Alien Egg](https://growtopiawiki.com/w/Superpower_-_Alien_Egg) | Ice | 0 | 0 | 1 | Repeated element in next 4 turns causes 5 damage |
| [Superpower - Lucky Shot](https://growtopiawiki.com/w/Superpower_-_Lucky_Shot) | Muscle | 0 | 0 | 1 | Random element and 0..4 damage |
| [Superpower - Egg Shield](https://growtopiawiki.com/w/Superpower_-_Egg_Shield) | Ice | 0 | 0 | 1 | Block 1-damage attacks for 4 turns; larger hit shatters |
| [Superpower - Atomic Backbreaker](https://growtopiawiki.com/w/Superpower_-_Atomic_Backbreaker) | Fire | 1 | 0 | 1 | Follow with random card from hand |
| [Superpower - Pineapple Spear](https://growtopiawiki.com/w/Superpower_-_Pineapple_Spear) | Lightning | 3 | 0 | 1 | Exhaust next turn except Lightning; 1 damage even if countered |
| [Cosmic Power - Star Burst](https://growtopiawiki.com/w/Cosmic_Power_-_Star_Burst) | Cosmic | 0 | 0 | 0 | Retaliate for 1 when hit for more than 1 |
| [Cosmic Power - Comet Strike](https://growtopiawiki.com/w/Cosmic_Power_-_Comet_Strike) | Cosmic | 0 | 0 | 0 | 25% chance +1 damage when countering |
| [Cosmic Power - Lunar Barrier](https://growtopiawiki.com/w/Cosmic_Power_-_Lunar_Barrier) | Cosmic | 0 | 0 | 0 | At <=25% HP, 25% chance to deflect damage |
| [Cosmic Power - Life Harvest](https://growtopiawiki.com/w/Cosmic_Power_-_Life_Harvest) | Cosmic | 0 | 0 | 0 | Heal 1 when dealing more than 1 damage |
| [Cosmic Power - Nebula Gas](https://growtopiawiki.com/w/Cosmic_Power_-_Nebula_Gas) | Cosmic | 0 | 0 | 0 | 25% chance a countered card still works |

## Villain presets

Every row is guide-verified and still needs server verification. Recommended filler cards are Zephyr choices where the guide says any three; the documented primary pair is retained. Ms. Terry has no invented hand: the UI requires an explicitly observed hand to simulate her.

| Villain | Category | Base HP | NPC hand (duplicates preserved) | Conditions |
|---|---|---:|---|---|
| The Firebug | Normal | 8 | Heat,Incinerate,Flame,Liquify,Overheat | Alternate Frozen Mirror and Ice Shards |
| Jimmy Snow | Normal | 8 | Shards,Frost,Barrier,Puddle,Mirror | Alternate Thunderstorm and Shocking Fist |
| Big Bertha | Normal | 8 | Strength,Speed,Enrage,Crush,Regeneration | Alternate Overheat and Incinerate |
| Shockinator | Normal | 8 | Fist,Storm,Charge,Pulse,Revive | Alternate Enrage and Crush |
| Generic Thug #17 | Mastermind | 10 | Strength,Strength,Enrage,Puddle,Mirror | Duplicate Super Strength; Fire pair with 3 Lightning |
| Professor Pummel | Mastermind | 10 | Incinerate,Liquify,Speed,Enrage,Regeneration | Alternate Incinerate and Flame On! |
| Dragon Hand | Mastermind | 10 | Incinerate,Incinerate,Charge,Pulse,Pulse | Duplicate Incinerate and Megawatt Pulse |
| Kat 5 | Mastermind | 10 | Shards,Frost,Barrier,Storm,Pulse | Open Overcharge; alternate Lightning attacks |
| Ms. Terry | Supervillain | 14 | Random; observed deck required | Random hand: simulation requires an observed deck |
| Z. Everett Koop | Supervillain | 12 | Shards,Barrier,Virus,Virus,Fist | Duplicate g-Virus |
| Dr. Destructo | Supervillain | 16 | Overheat,DeathRay,Mirror,Enrage,Pulse | Freeze and reflect; Overheat bypasses Ice counters |
| Almighty Seth | Supervillain | 18 | Incinerate,Flame,Frost,Storm,Tape | Duct Tape disables one element |
| Devil Ham | Supervillain | 18 | Incinerate,Mirror,Ban,Crush,Revive | Three Ban Hammer warnings end battle |
| H.R. Geiger | Supervillain | 15 | Liquify,Alien,Regeneration,Storm,Star | Alien Egg punishes repeated elements; Star Burst passive |
| Paddy O'Malice | Event | 15 | Liquify,Frost,Enrage,Lucky,Storm | Lucky Shot has random element and damage |
| Bunny Barko | Event | 15 | Frost,Mirror,EggShield,Crush,Speed | Egg Shield blocks single-point attacks |
| El Peligro | Event | 15 | Backbreaker,Mirror,Strength,Speed,Fist | Atomic Backbreaker follows with another card |
| Pine-Fresh | Event | 15 | Flame,Frost,Speed,Charge,Spear | Pineapple Spear retains 1 damage when countered |
| The Harvester | Event | 20 | Incinerate,Mirror,Crush,Pulse,Harvest | Life Harvest heals after attacks above 1 damage |

## Equipment

Only worn equipment, read from the local player clothing slots, contributes bonuses; owning an item is insufficient. The [guide equipment section](https://growtopiawiki.com/w/Guide:Villains#Relevant_Items) explicitly prevents stacking within health and strength groups.

| Equipment | Effect |
|---|---|
| Super Logo - Crown, Avocado Advocate, Healing Antennae, Petals of Purity, Royal Petals of Purity | One +2 player HP bonus in total |
| Macho Mustache, Prickly Pet | One -2 villain HP bonus in total |
| Battle Boots | Chance to preserve cards; undocumented rate is not simulated |
| Super-Dragon Mask | +200 victory XP; no damage or HP bonus |

## Strategy and performance

Preset uses the recommended primary rotation with healing fallback. Adaptive compares legal choices against a uniform distribution of legal opponent slots. Optimal is bounded depth-two expectimax, not a proof of mathematical optimality. It shares the same opponent model and has a maximum 4096-node request budget. NPC duplicate slots remain separate probabilities. Only a genuine Super Speed reveal permits conditioning on the next enemy choice; other supplied choices are ignored. Evaluation uses deterministic samples independent of the battle RNG.

Simulations are bounded to 128 turns, 1000 runs in the engine and 100 runs per UI request. Battle history is fixed-size. Comparisons and practice turns run on the existing task pool with owned shared completion state; no renderer or connection is captured by a worker. Definitions are immutable. Seeds determine results, not measured runtime.

## Model uncertainties and remaining integration

The sources establish individual card descriptions, but do not precisely establish ordering between simultaneous new shields, healing, damage over time, reflected non-damage effects and secondary Atomic Backbreaker draws. The current model applies new direct defenses during the turn, ticks existing delayed effects, starts new delayed effects on subsequent turns, and caps healing at maximum HP. Backbreaker draws one other active card excluding another Backbreaker, applies its effect against the current opposing element and does not recursively draw. These are explicit model conventions awaiting capture validation; do not present simulated win rates as live success probabilities.

No live dialog buttons, combat packet fields, NPC type-to-villain mapping, or NPC XML index schema have been established. The existing World.Npc records contain type/position but no verified villain name; Crime therefore does not invent a foreground-tile detector or issue game actions. World Viewer NPC recognition/selection and live automation remain outstanding. Auto Cook task and recipe code were not edited.
