# Surgery and Crime dialog traces

Local proxy `record_log.txt`, 2026-12-01. Only protocol details relevant to
implementation are reproduced here; player and world names are omitted.

## Surgery

The recorded Surg-E dialog ends in `end_dialog|surgery|||`. Tool buttons use
`add_button_with_icon|tool<ID>|<label>|noflags|<ID>|<quantity>|`; unavailable
slots use `nulltool`. A client selection was sent as `action|dialog_return`,
`dialog_name|surgery`, `buttonClicked|tool1262`. Patient text included pulse,
consciousness, temperature, sanitation, incisions and bleeding. Two consecutive
anesthetic selections changed Awake to Unconscious, then produced a failure and
Malpractice. The trace does not establish success, all diagnoses, or rules for
other equipment.

## Crime

The recorded `crime_edit` dialog embeds `tilex`, `tiley` and `state`. With
`state|0`, five deck options appeared as
`add_checkicon|c<ID>|<label>||<ID>|<quantity>|0|`. The selection reply contained
the embedded fields, `buttonClicked|button_ok`, and `c<ID>|1` for each selected
card. With `state|1`, available cards appeared as `add_button_with_icon|c<ID>`;
disabled cards had an empty callback. Each observed turn sent a single
`buttonClicked|c<ID>`, followed by an updated dialog. The defeat dialog carried
`state|3` and a defeat message. No victory or other villain was captured.

These are observations from one failed surgery and one lost battle, not a
complete protocol specification. Check the current dialog's sequence and its
available controls before replying; stop on unrecognized or stale state.
