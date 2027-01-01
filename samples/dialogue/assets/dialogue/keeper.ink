// What the keeper says, in Ink (docs/guides/dialogue.md). The text is a placeholder, marked [PH],
// until a person writes it. "id:" names a line for its translation, in assets/localization.

EXTERNAL light_lamp(on)
VAR lit = false
VAR coins = 3

-> DONE

=== keeper ===
{keeper == 1:
    Keeper: [PH] Who is there? I can't see a thing. # id: who
- else:
    Keeper: [PH] You again. # id: again
}
- (ask)
{lit:
    Keeper: [PH] That is better. You have {coins} coins left. # id: better
- else:
    Keeper: [PH] The lamp went out. Oil costs a coin. # id: dark
}
* [\[PH\] Who are you? # id: ask_who]
    Keeper: [PH] I keep the lamp. Nobody else would. # id: keeper
    -> ask
+ {not lit} [\[PH\] Here is a coin. # id: pay]
    ~ coins = coins - 1
    ~ lit = true
    ~ light_lamp(true)
    -> ask
+ {lit} [\[PH\] Put it out. # id: put_out]
    ~ lit = false
    ~ light_lamp(false)
    -> ask
+ [\[PH\] Goodbye. # id: bye]
    Keeper: [PH] Mind the step. # id: mind
    -> DONE

// Without a game to ask, as while the story is tried in Ink's own editor.
=== function light_lamp(on) ===
~ return on
