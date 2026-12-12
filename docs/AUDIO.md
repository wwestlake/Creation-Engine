# Game audio

The game's sound is played on each game client by the runtime mixer (`Source/Audio/RuntimeMixer.{h,cpp}`). The server plays
nothing. Sounds reach a client in three ways:

* **Audio Emitters**, a built-in placed in the scene. They play automatically, with or without client plugins.
* **Engine events**: Impact Response sounds (see [IMPACT_FEEDBACK.md](IMPACT_FEEDBACK.md)).
* **Client plugins**: `engine_client_audio_play/stop/move/set/bus/voices`.

**Audio Zones** give the listener's space its reverb, and muffle sounds heard through a zone's walls.

The mixer is separate from the editor's import-preview player. It owns no device: `RuntimeAudioOutput` plays it through the
default output, and opens that only once something plays.

## Clips

A clip is an audio asset of the game's project (`asset:<id>`, for example narration from Djehuti Movie or a sound from Djehuti
Station), or a file name in the game's `audio/` code folder. Any format JUCE reads is accepted (WAV, AIFF, FLAC, Ogg Vorbis).

* Clips of 20 seconds or less are decoded into memory the first time they play.
* Longer clips (music, long ambience) are **streamed**. They stay encoded in memory and are decoded as they play, about two
  seconds ahead, on the mixer's background thread.
* At most 4 streamed voices play at once. A 5th is refused.
* At most 64 voices play in total. Past that limit, the quietest voice is stolen.

## Voice settings

`engine_client_audio_set(voice, key, value)`. An Audio Emitter sets these from its own fields.

| Key | Range | Meaning |
|---|---|---|
| `gain` | 0..4 | Volume. |
| `pitch` | 0.25..4 | Playback speed (2 is an octave up). |
| `loop` | 0/1 | |
| `spatial` | 0/1 | 1: heard from its position (distance, pan, Doppler, zones). 0: heard the same everywhere (music, UI). |
| `min_distance`, `max_distance` | metres | Full volume inside `min_distance`; inverse rolloff, fading to silence at `max_distance`. |
| `bus` | 0..3 | 0 sfx, 1 music, 2 ambient, 3 ui. `engine_client_audio_bus(name, gain)` turns a bus (or `master`) up or down. |
| `lowpass` | 20..20000 Hz | Low-pass filter (12 dB/octave). 20000 is open. |
| `highpass` | 10..10000 Hz | High-pass filter (12 dB/octave). 10 is open. |
| `occlusion` | 0..1 | Something between the voice and the listener, as the game judges it. 1 is a quarter of the volume, muffled to 600 Hz. Glides. |
| `doppler` | 0..4 | Doppler strength. 1 is real; 0 is off. |
| `reverb` | 0..1 | Send to the listener's space. Default: 1 for spatial sfx and ambient voices, 0 for others. |
| `fade_in` | seconds | Starts silent and rises to its gain. |
| `fade_out` | seconds | Fades out, then the voice stops. |
| `fade_seconds`, `fade_to` | seconds, 0..1 | Moves the voice's fade level to `fade_to` over `fade_seconds` (default 1 s). Music crossfades are a `fade_out` on the old track and a `fade_in` on the new one. |

Gains, filter cutoffs, occlusion and Doppler change smoothly, so settings that change every frame do not click.

**Doppler** is measured from movement. The voice's velocity comes from its positions (`engine_client_audio_move`, or an
emitter entity moving), and the listener's from the camera. No velocity has to be supplied.

* A position that does not change for a quarter of a second counts as standing still.
* A jump faster than 250 m/s (a respawn, a new origin) counts as a jump, not as speed.
* The pitch change is limited to between half and double.

## Audio Emitter (built-in)

**Scene > Built-ins > Audio Emitter**, or `scene.entity.create {kind:"audioEmitter"}`. Fields of `AudioEmitter`:

| Field | Default | Meaning |
|---|---|---|
| `clip` | "" | Audio asset id, or a file in `audio/`. |
| `playing` | true | When false, the emitter fades out. Setting it true again starts the clip from the beginning. |
| `loop` | true | A one-shot emitter plays once per game. |
| `spatial` | true | False for background music. |
| `bus` | 2 | 0 sfx, 1 music, 2 ambient, 3 ui. |
| `volume`, `pitch` | 1 | Follow the component live. |
| `minDistance`, `maxDistance` | 1, 40 | |
| `lowpass`, `highpass` | 20000, 10 | Follow live. |
| `reverb` | -1 | -1 means the default send. |
| `doppler` | 1 | |
| `fadeIn` | 0 | Seconds. |

Emitters follow their entity, including through parents. Emitters on hidden entities are silent.

A remote client restores the whole scene at each replication keyframe. Its emitters are matched by instance id, so they carry on
playing instead of restarting.

If a clip cannot be read, that emitter stays silent and is not tried again until the clip changes.

## Audio Zone (built-in)

**Scene > Built-ins > Audio Zone**, or `scene.entity.create {kind:"audioZone"}`. A zone is a box `size` metres across, centred on
the entity. It is axis-aligned: the entity's rotation and scale are ignored.

| Field | Default | Meaning |
|---|---|---|
| `size` | 10, 4, 10 | Metres. |
| `roomSize`, `damping`, `wet`, `width` | 0.5, 0.5, 0.3, 1 | The space's reverb (0..1 each). |
| `exteriorVolume` | 0.35 | Volume of a sound heard through the zone's walls. |
| `exteriorLowpass` | 1000 | Hz cutoff for those sounds. |
| `priority` | 0 | Where zones overlap, the higher priority wins, then the smaller zone. |

How zones apply:

* **Reverb.** While the listener is inside a zone, every voice's reverb send feeds that zone's reverb. Outside all zones there
  is no reverb. The reverb is one shared stereo reverb (JUCE's FreeVerb design, the same one Djehuti Station's Reverb effect
  uses). Its settings glide when the listener moves from one zone to another.
* **Distance and reverb.** The reverb hears a voice with a gentler distance rolloff than the dry sound (the square root of the
  distance gain), so distant sounds are wetter.
* **Walls.** A spatial voice on the other side of a zone's walls is turned down to `exteriorVolume` and low-passed to
  `exteriorLowpass`. This covers a listener inside and the voice outside, or the other way round. Between two different zones,
  both zones' walls apply.

Zones are room-based occlusion; walls (below) add the level's own geometry on top. A plugin can still add its own judgement
with the `occlusion` key.

## Walls (acoustic geometry)

Every game client builds a light acoustic model from the meshes it draws (`Source/Audio/AcousticGeometry`): each visible mesh
at least 0.5 m across is a box (its mesh bounds, placed by its world matrix). No collision is sent to clients. Each audio update
the straight line from every spatial voice to the listener is tested against the boxes. A box blocks when the line crosses it
and neither end is inside it, so the room around both, the emitter's own object and the floor do not count.

Each blocking box lets through its material's share (`ColliderComponent.material` on the mesh entity; none = `default`):
stone 0.08, brick 0.08, concrete 0.06, earth/dirt 0.1, metal 0.15, default 0.3, ice 0.3, wood 0.35, water 0.4, rubber 0.4,
glass 0.5, flesh 0.6, cloth/fabric 0.7, foliage 0.85. The shares multiply (never below 0.05). The voice's gain is the share
(never below 0.1) and its low-pass is 500 Hz + 19.5 kHz x share squared, combined with the zone's values.

Inspection: `presentation.audio.acousticBoxes`, `obstructedVoices`, and per voice `blockers`, `transmission`, `wallLowpass`.

## Diagnostics and evidence

`game.client.inspect` includes `presentation.audio`:

* `listenerZone`: the instance id of the zone the listener is in.
* `reverb`: [roomSize, damping, wet, width].
* `emitters`, `zonedVoices`, `peak`.
* `voices[]`: each voice's handle, clip, position, bus, level, gain, fade, occlusion, doppler, lowpass, highpass, reverbSend,
  spatial, loop and streamed.

`game.client.audio.capture {seconds}` (0.1 to 30) records what the newest client's device plays to
`logs/captures/client-N-audio-*.wav` beside the executable. The file appears once the recording is complete. It needs an open
sound device, which means something has played.

## Tests

`CreationEngineRuntimeAudioSmoke` covers:

* decoding, pan, distance, buses, loops and one-shots, pitch, and the voice limit;
* low-pass, occlusion, fade-out and fade-in;
* Doppler from measured movement, approaching and receding;
* the reverb tail;
* streaming of a 25-second clip;
* capture.
