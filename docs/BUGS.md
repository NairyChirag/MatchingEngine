# Bugs found by fuzzing and differential testing

None so far. The rule: every bug found this way gets an entry here (what broke, the minimal input, the cause, the fix) and a regression test.

The harness is known to notice bugs: `DifferentialHarness.CatchesAndShrinksAnInjectedBug` breaks the engine on purpose and checks that the difference is found and shrunk from 3,000 commands to 2.
