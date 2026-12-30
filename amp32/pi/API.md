# AMP32 control interface, version 1

JSON over HTTP, served on the Pi by `amp32_api.py` (Python, standard library only). It is a separate program from `amp32d`, so a fault in it cannot disturb the audio.

- Address: `http://<pi>:8032/api/v1/...`
- mDNS: service type `_amp32._tcp`, TXT records `id=<serial>` and `api=1`
- Every request needs the header `Authorization: Bearer <token>`. The Pi creates the token at the first start, in `/etc/amp32/api.token`.
- The connection is not encrypted. Use it only on a home network that you trust, and do not open the port to the internet.
- Request bodies are JSON, at most 256 KB.
- Levels are in dB, frequencies in Hz, delays in ms. 0 dB is digital full scale.

Errors use the HTTP status and this body:

    {"error": {"code": "stale_revision", "message": "The configuration has changed. Read it again."}}

| Status | Codes |
|---|---|
| 400 | `bad_request` (not JSON, unknown or missing field, wrong type) |
| 401 | `unauthorized` |
| 404 | `not_found` |
| 409 | `stale_revision`, `token_expired`, `not_confirmed` |
| 422 | `refused` (the configuration breaks a rule; only from `apply`, because `check` answers 200 with `ok: false`) |
| 503 | `amp32d_offline`, `pico_offline`, `apply_failed` (the old configuration was put back), `config_invalid` (somebody broke the file by hand), `too_many` (event streams) |

New fields may appear in answers. Clients must ignore fields that they do not know. In requests, an unknown field is refused.

## GET /info

    {"api": 1, "id": "a1b2c3d4e5f6", "name": "AMP32", "version": "0.4",
     "channels": 32, "cards": 8, "rate": 96000,
     "limits": {"players": 16, "sources": 8, "sections": 24,
                "delay_ms": [0, 100], "gain_db": [-80, 24], "source_gain_db": [-80, 12],
                "limit_db": [-60, 0], "trim_db": [-60, 0],
                "freq_hz": [10, 43200], "q": [0.1, 20], "eq_gain_db": [-30, 30], "name_bytes": 31,
                "auto_off_min": [5, 1440]},
     "card_types": ["tpa3255", "as2", "tas6884"],
     "drivers": ["full", "woofer", "sub", "mid", "tweeter"],
     "crossovers": {"lr": [2, 4, 6, 8], "bw": [1, 2, 3, 4, 5, 6, 7, 8], "be": [2, 4, 6, 8]},
     "eq_types": ["peak", "lowshelf", "highshelf", "notch", "allpass"]}

`sections` counts second-order filters: a crossover of order n takes n/2 (rounded up), an LR crossover of order 2 or 6 takes 2 or 4, and an EQ band takes 1.

## GET /config

    {"revision": "9f86d081884c",
     "config": {
       "server": "192.168.1.10",
       "auto_on": true,
       "auto_off": 20,
       "cards": {"1": "tpa3255", "2": "tas6884"},
       "players": [{"id": "Living room", "name": "Living room"}],
       "outputs": [
         {"id": "1.2",
          "name": "Living room left tweeter",
          "room": "Living room",
          "speaker": "Left",
          "speaker_test": true,
          "driver": "tweeter",
          "protect": {"min_hz": 1800, "min_slope": 24, "max_limit": -10},
          "sources": [{"player": "Living room", "side": "left", "gain": 0}],
          "highpass": {"type": "lr", "order": 4, "freq": 2000},
          "lowpass": null,
          "eq": [{"type": "peak", "freq": 3000, "q": 1.4, "gain": -3}],
          "gain": -4, "invert": false, "delay": 0.1, "limit": -12}]}}

- `server` (`null` = the players look for Music Assistant on the network) is read-only.
- `auto_on`: the amplifier switches on when Music Assistant tells a player to play.
- `auto_off`: it switches off after this many minutes without sound, or `null` for never. 20 in a file that does not say it.
- `room` and `speaker` are texts for the screens, or `null`. They have no effect on the sound.
- `speaker_test`: `false` lets an output of a `tas6884` card play although the card's own test found no speaker there. A tweeter with a capacitor in series can need this. `check` refuses `false` on other cards. If a request leaves the field out, it counts as `true`. The card still checks for short circuits.
- `cards`: a card that is not listed counts as `tpa3255`.
- Output `id` is `<card 1-8>.<channel 1-4>`. An output that is not in the list is silent.
- `side` is `left`, `right` or `mono` (half of each).
- Player `id` never changes, so a player keeps its place in Music Assistant when it gets a new `name`. For a new player, leave `id` out. `sources` refer to the player's `id`; for a new player, to its `name`.
- `highpass`, `lowpass` and `protect` may be `null`. `eq` may be empty.
- `driver` may be `null` when you read a file that somebody wrote by hand, but not when you save.
- `delay` is rounded to one sample (0.0104 ms).

The `revision` does not cover `mute` and `trim`. They are quick controls and live in the state.

`GET /config/previous` has the same form and returns the configuration before the last `apply` (404 if there is none). To go back, send it through `check` and `apply`.

## Changing the configuration

Always two steps, and always the complete configuration.

**1. `POST /config/check`** with `{"base_revision": "...", "config": {...}}`. It changes nothing.

    {"ok": true, "errors": [], "warnings": [{"output": "1.1", "field": "lowpass", "message": "..."}],
     "confirm": [{"output": "1.2", "field": "limit", "message": "Limiter goes up from -12 dB to -10 dB."}],
     "restart": false, "token": "...", "expires_in": 300}

- `errors`: the configuration is refused, and there is no token.
- `field` is the name of the field in the output, or `new` for a new output. There is one entry per output and field. `output` is `null` for `players`, `cards`, `auto_off`, and errors about the whole file.
- `confirm`: show these to the person and ask for a yes.
- `restart`: the players start again, so all music stops for a few seconds. This happens when a player is added, removed or renamed.
- The token fits exactly this configuration and this revision, works once, and ends after 300 s.

**2. `POST /config/apply`** with `{"token": "...", "confirmed": true}`. `confirmed` is needed if `confirm` was not empty.

    {"revision": "<new>"}

Only the changed outputs fade out (10 ms), change and fade in. The others play on. If the new configuration does not load, the old one is put back.

A changed `speaker_test` also restarts the card of that output, if the amplifier is on: all four outputs of the card are silent for a moment.

A new output starts **muted**. Unmute it with the quick control below.

### Rules that the Pi always enforces

These hold for every client, and also for a file that somebody edits by hand:

- A `tweeter` must have `protect`.
- With `protect`, the output must have a high-pass at or above `min_hz` with a slope of at least `min_slope` dB per octave (12 to 48), and `limit` must be at or below `max_limit`.
- With `protect`, all filters together must still hold back the low frequencies, so an EQ boost cannot undo the high-pass.
- All values must be inside the limits from `/info`.

### Changes that need confirmation

A new output, a changed card type, `driver` or `protect`, any change of the high-pass or the equaliser on an output with `protect`, a lower, less steep or removed high-pass on any other output, `speaker_test` from `true` to `false` (also on a new output), more gain (output, source or EQ), a higher limit, and a new or other source for an output with `protect`.

The Pi cannot know which speaker is connected. A wrong `driver` or `protect` value can still destroy a tweeter.

## Quick controls

These need no confirmation, because they can only make the amplifier quieter than the approved configuration, or return to it. They survive a restart.

- `POST /power` with `{"on": true}` or `{"on": false}`. The answer comes at once; follow `power` in the state. Switching on takes a few seconds.
- `POST /mute` with `{"mute": true}`: all outputs.
- `POST /outputs/1.2` with `{"mute": false}` and/or `{"trim": -6}`. `trim` is -60 to 0 dB, on top of the approved gain.
- `POST /faults/clear` with `{}`: cards that gave up after three tries get a new start. All cards are off for about 0.2 s.

Each returns `{"ok": true}`. `POST /power` returns 503 `pico_offline` if the Pico does not answer.

## GET /state

    {"power": "on", "mute": false, "uptime": 86400, "revision": "9f86d081884c",
     "link": {"ok": true, "crc_errors": 0, "underruns": 0},
     "cards": [{"slot": 1, "present": true, "type": "tpa3255", "wanted": true, "on": true, "fault": null}],
     "outputs": [{"id": "1.2", "mute": false, "trim": 0, "peak": -18.2, "limiting": 0.0, "speaker": null}],
     "players": [{"id": "Living room", "running": true, "playing": true, "underruns": 0}],
     "faults": [{"code": "card_fault", "card": 2, "output": null, "message": "Card 2 switched off after three faults."}]}

- `power`: `off`, `starting`, `on`, `stopping`, or `unknown` (no word from the Pico).
- `cards` has all eight slots. While the amplifier is off, `present`, `type` and `on` are `null`, because the cards cannot be read. `type` is what the card itself reports.
- A card's `fault`: `null`, `retrying`, `latched`, `wrong_type` or `missing`.
- `peak`: highest level after the limiter since the last update, `null` when silent. `limiting`: how much the limiter takes away now, in dB.
- `speaker`: `true` or `false` on TAS6884 cards that are on (the chip's own test), otherwise `null`. With `speaker_test` off it is `null`, or `false` if the output is off because of a problem.
- `playing`: the player gives sound. Digital silence for 3 s counts as not playing.
- Fault codes: `amp32d_offline`, `pico_offline`, `start_failed`, `crowbar`, `supply`, `temperature`, `clock`, `i2c`, `card_fault`, `card_retry`, `card_type`, `card_missing`, `no_speaker`, `speaker_short`, `output_off`, `config_invalid`, `auto_on_blocked`.

`speaker_short`: the card's test found a short circuit, and the output stays off, whatever `speaker_test` says. `output_off`: `speaker_test` is off, but the output does not start.

`auto_on_blocked`: the amplifier went off by itself, for example because a protection tripped, or it did not start. Music does not switch it on again until somebody uses `POST /faults/clear`, `POST /power` with `true`, or the front button.

`start_failed` means that the amplifier did not switch on after three tries. After a protection fault in the power supply, somebody must hold the front button for 4 s first.

## GET /events

Server-sent events. The first event has the full state, and later ones come when something changes, at most twice a second. `peak`, `limiting` and `uptime` do not trigger an event by themselves. With `/events?meters=1` an event comes every 0.5 s.

    event: state
    data: {...the same as /state...}

    event: config
    data: {"revision": "..."}

`config` means that the configuration has changed. A comment line comes every 15 s to keep the connection open. At most 8 clients at a time.

## When the amplifier switches on

- The front button, `POST /power`, or a play command from Music Assistant to a player that an output uses and that is not muted there (`auto_on`). A connection or a volume change does not count.
- After a play command the music waits until the cards are on, at most 15 s, so the start of the track is not lost.
- A restart of the Pi, the Pico, `amp32d` or this service never switches it on. `auto_on` ignores the first 30 s after a start.
- If somebody switches the amplifier off while music plays, it stays off. Only a play command after a pause or stop of at least a second, or after 10 s of silence, switches it on again. Skipping to the next track does not.
- `auto_off` counts from the last sound, or from switch-on. Every sound of a player counts, except from outputs that are muted.
