// What the tests in ink_dialogue_test.cpp read. Nobody plays it.
INCLUDE _shared.ink
EXTERNAL give(what, count)
EXTERNAL is_night()
VAR met = false
VAR new = 7
VAR trust = 1
VAR share = 0.5

VAR place = -> guard
LIST bag = (coin), key, lamp
-> DONE

=== guard ===
{guard > 1: Second time.|First time.}
{not met: Guard: line a. # id: a # voice: a_1|Guard: line b.}
~ met = true
- (top)
Changed, trust {trust}, ñandú ✓.
* [Ask # id: ask] You ask.
    Answer. # loud
    -> top
+ Take[], and go on.
    ~ give("key", 2)
    ~ trust = trust + 1
    ~ bag += key
    Taken: {bag}.
    -> aside ->
    -> top
+ {trust > 5} [Hidden] -> DONE
+ [Leave] -> DONE

=== fresh ===
Fresh {trust} {guard} {new}.
-> DONE

=== night ===
{is_night(): Dark|Light}{give("x", 1)}.
-> DONE

=== silent ===
~ trust = 9
-> DONE

=== broken ===
Before.
~ trust = 8
~ missing()
After.
-> DONE

=== loop ===
{&one|two|three}
-> DONE

EXTERNAL missing()
