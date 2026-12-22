# Authenticated multiplayer acceptance (CE order 2026-12-22, section 2)

## Diagnostics

The dedicated server (`CreationEngineServer`, standard output) and the client (`game.log`) write `[net]` lines. No credential, proof or token is ever written; a failed login names only the claimed player.

Server: `connection N opened`, `authentication failed for claimed player 'X'`, `connection N rejected: <reason>`, `player X admitted: entity <id>, slot <slot>, K connected`, `initial|full world state sent to X: baseline B, scene <id>, N relevant entities`, `player X at (x, y, z)` (authoritative position, when it moved over a metre, at most once a second), `player X finished loading the scene`, `player X left the session`, `connection N closed (...)`, `[server] Server character root for <slot>`.

Client: `connecting to host:port as X`, `challenge received; proving identity as X`, `authenticated: server welcomed player X in world W`, `authoritative world state received: scene S, controlled entity E, N poses` (first state and every scene change), `rejected or protocol error: <reason>`, `connection closed`.

## Dedicated server characters

A dedicated server has no renderable assets, so it could not spawn the characters a Player Start asks for: admitted players had no entity and could not move. `Source/Character/ServerCharacters.cpp` adds bare character roots (transform, capsule, slot, definition id) for each Player Start slot, and `WorldSession::Policy::provisionSlot` adds a root for each further player, beside the first Player Start, so a scene with one Player Start admits players up to the server capacity. Slots are re-provisioned on every scene change. Clients build the body from the replicated definition.

## Silence limit across loads

A client restores a full world state on its message thread; a large scene takes seconds, during which it does not service the transport, and the 6 s ENet silence limit dropped it. After any scene change or full resynchronization the server now allows a client 90 s of silence until its next input arrives (`Transport::SetSilenceLimit`). The client-side restore itself still blocks the message thread (open item: move it off).

## Running the acceptance

`scripts/multiplayer_acceptance.py --package <export> --world <world> --work <dir> --report <json> --walk W:3000,D:4500` starts the exported Release server and clients, generates throw-away credentials outside the package, drives player one with keys (the walk ends in a portal), and checks: server readiness, valid and invalid authentication, entity assignment, world-state synchronisation, two simultaneous clients, authoritative movement, a scene transition that both clients receive, disconnection, reconnection, and normal shutdown (client windows closed, server stop file). The report lists each check with its evidence line.
Visual confirmation that one player sees the other's avatar is manual (the second client's window shows it; the log shows it stays synchronised).
