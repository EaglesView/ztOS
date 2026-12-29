# Clock

| File | What it is |
| --- | --- |
| `ztclock.c` | the app; `ztclock --ring` is the ringing screen (window `ztalarm`) |
| `ztos-alarmd.c` | the service that keeps alarms and timers and rings; also the command `ztos-alarm` |
| `alarms.h` | the alarms: when they are next due, the file, asking the service |
| `tones.h` | the five sounds, made from sines |
| `tests/` | `make check-clock`; nothing is heard |

The app may be closed or frozen at any time: only the service matters for ringing.
It keeps everything in `~/.local/share/ztos/clock/state` and answers one text line
per connection on `$XDG_RUNTIME_DIR/ztos-alarm.sock` (SOCK_SEQPACKET):

    ztos-alarm add 7:30 62 0 1 10 work    # days 62 (bit 0 is Sunday; 0 once), sound 0, vibrate, snooze 10 min
    ztos-alarm timer add 600 tea
    ztos-alarm snooze | dismiss | state

## How it behaves

- An alarm moves on to its next time only once answered. If the service or the phone
  goes down while it rings, it rings again after. Up to 10 minutes late it still
  rings; later than that, a notification says it was missed.
- Unanswered, it stops after "Ring for" (10 minutes), snoozes, and is given up as
  missed after the third time.
- A time that the clocks skip in spring rings an hour later by the clock; one that
  comes twice in autumn rings once.
- Timers count through sleep and go on by the clock after a restart.
- During a call it rings softly and leaves the screen alone. A call that comes while
  it rings puts it off for two minutes.
- The sound goes to the speaker directly, past the media volume and the ringer's,
  at the alarms' own level, which cannot go under 5 %. Peaks are kept at half of
  full scale. Headphones left plugged in do not take it away.

## Limits

- A phone that is switched off does not wake for an alarm.
- With `cap_wake_alarm` (`make install` sets it) the service wakes a sleeping phone.
- In the DotMatrix style the ringing window does not cover the lock; the side keys
  still snooze.
- Alarms follow the phone's time zone. The app says so while that is still UTC.

Trying it unheard: with `ZTOS_ALARM_SINK=NAME` it plays only there and does not vibrate.
