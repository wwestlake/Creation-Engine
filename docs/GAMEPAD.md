# Gamepads

Game clients, the Player and the editor's play mode read a gamepad through **XInput** (Xbox-layout controllers; most PC
gamepads offer this mode). The first connected controller (XInput slots 0-3) drives the game's input bindings. A missing
controller is looked for again every 2 seconds, so one plugged in during play is picked up.

Gamepad buttons, sticks and triggers are bound to actions in the **Input Bindings** window like keys: press **Rebind**, then
press the button, or push the stick or trigger past half way. They work whether or not the game window has the keyboard.

## Codes

`ControllerButton` codes:

| Code | Button | Code | Button |
|---|---|---|---|
| 0 | A | 7 | Start / Menu |
| 1 | B | 8 | Left stick press |
| 2 | X | 9 | Right stick press |
| 3 | Y | 10 | D-pad up |
| 4 | Left bumper | 11 | D-pad down |
| 5 | Right bumper | 12 | D-pad left |
| 6 | Back / View | 13 | D-pad right |

`ControllerAxis` codes are half-axes, each 0 to 1000 past the controller's dead zone:

| Code | Axis | Code | Axis |
|---|---|---|---|
| 0 | Left stick right | 5 | Right stick left |
| 1 | Left stick left | 6 | Right stick up |
| 2 | Left stick up | 7 | Right stick down |
| 3 | Left stick down | 8 | Left trigger |
| 4 | Right stick right | 9 | Right trigger |

A stick is two actions ("Move Left", "Move Right"), as with keys; a script subtracts them. An axis bound to a Digital action
is on past its dead zone; bound to an Analog action it gives its value.

`game.client.inspect` reports `gamepad`: connected, slot, and the buttons and axes held this tick.
