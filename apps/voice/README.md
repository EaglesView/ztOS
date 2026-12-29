# Voice

The first piece of a voice assistant for ztOS (rules, not a language model): it shows
people what to say, one phrase at a time, and finds out how well the phone hears them.
Nothing is carried out yet. It is meant to become the onboarding.

- `phrases.py`: what to say, and what must be heard of it for the command to count.
- `ears.py`: the microphone (`pw-record`), when a phrase ends, and [Vosk](https://alphacephei.com/vosk/),
  which runs on the phone. Each phrase is recognised twice: with any words, and with only
  the words commands use, which is what the score counts.
- `main.py`: the pages.

It needs the `vosk-api` package and `vosk-model-small-en-us-0.15` (Apache 2.0, 68 MB unpacked) in
`~/.local/share/ztos/speech`; neither is installed by the app yet.

Everything stays on the phone, in `~/.local/share/ztos/data/ca.ztos.voice/voice-test`: `results.json`
has text and numbers, `recordings/` the sound, until "delete my recordings". The recordings are
there so other models can be tried without saying it all again.

`python3 -m unittest discover tests` needs no phone. `VOICE_MIC="command"` takes the sound (16 kHz,
mono, 16-bit) from a program instead of the microphone. Install with `../../sdk/bin/ztos-sdk install`.
