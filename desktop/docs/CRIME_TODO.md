# Crimefighting implementation status

- [x] Inspect current automation, inventory, item database, world model and scheduling.
- [x] Research the four requested pages and individual card/equipment descriptions.
- [x] Add 19 villain presets with category, HP, known/unknown hand, recommendations and conditions.
- [x] Add 34 item-name-resolved card definitions, including 5 Cosmic passives.
- [x] Implement deterministic offline combat, legal choices, cooldowns and status state.
- [x] Implement Preset, Adaptive and bounded Optimal strategies without hidden-choice access.
- [x] Offline comparison/practice implemented historically; removed from the live Crime tab.
- [x] Recognize worn equipment bonuses without stacking.
- [x] Add targeted simulator tests and headless Crime/Fishing navigation coverage.
- [x] Simplify Fishing into Fishing Settings, Catch Storage and World Settings with a narrow-window fallback.
- [x] Run Release x64 build and record measured offline benchmarks.
- [ ] Validate exceptional effect ordering against an authorized combat capture.
- [ ] Establish NPC type/name mapping and add independent World Viewer villain selection.
- [x] Connect the owner's captured dialog/card response grammar to a per-bot live task.
- [x] Select offered cards using actual HP, effects and established villain decks.
- [ ] Capture and verify victory semantics and successful live completion.

Live dialog assistance is implemented; deck selection, battle start and unknown
villains remain manual. Full live release qualification remains incomplete.
No user account was logged in or logged out for this task. See
[research and model conventions](research/CRIMEFIGHTING.md) and
[implementation report](CRIME_IMPLEMENTATION.md).
